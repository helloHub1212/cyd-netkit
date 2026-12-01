# CYD NetKit

[![build](https://github.com/helloHub1212/cyd-netkit/actions/workflows/build.yml/badge.svg)](https://github.com/helloHub1212/cyd-netkit/actions/workflows/build.yml)
[![license: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

简体中文: [README.zh-CN.md](README.zh-CN.md)

A pocket 2.4 GHz Wi-Fi assessment toolkit for the **ESP32-2432S028R** — the
cheap-yellow-display (CYD) board with a 2.8" touch screen.

Four tools, one touch UI, no laptop needed in the field:

| # | Mode | Wi-Fi password | Description |
|---|------|----------------|-------------|
| 1 | **Deauth kick** | not needed | Injects 802.11 deauth/disassoc frames at a chosen BSSID |
| 2 | **Gateway poisoning** | required | Joins the AP and poisons ARP so clients lose their uplink |
| 3 | **Handshake capture** | not needed | Passive EAPOL/PMKID capture, writes hashcat `.hc22000` to SD |
| 4 | **MITM portal** | required | Clone AP + DNS/HTTP hijack, request log, URL redirect |


---

## 1. Hardware

| Item | Note |
|---|---|
| ESP32-2432S028R v3 | ST7789 240x320, XPT2046 touch, 4 MB flash, no PSRAM |
| microSD card | FAT32, needed for capture files and the site preset list |
| USB cable | micro-USB or USB-C depending on the board revision |

Board revision matters: **v1/v2 use an ILI9341 panel, v3 uses ST7789 + a
second USB-C connector**. The shipped `src/Setup_ESP32_2432S028R_ST7789.h`
targets v3; for v1/v2 swap `ST7789_DRIVER` for `ILI9341_DRIVER` and drop
`TFT_RGB_ORDER` / `TFT_INVERSION_OFF`.

Pin map used by the firmware (fixed by the board, not configurable):

```
TFT   MISO 12  MOSI 13  SCLK 14  CS 15  DC 2  RST -1  BL 21
Touch IRQ  36  MOSI 32  MISO 39  CLK 25  CS 33
SD    MISO 19  MOSI 23  SCK  18  CS  5
```

## 2. Build and flash

### 2.1 Toolchain

```bash
pip install platformio
```

Arduino core **2.0.17 / ESP-IDF 4.4** is required (`platform = espressif32@6.9.0`).
The raw-frame path changed in newer cores and management-frame injection stops
working there.

### 2.2 Patch the WiFi driver (once per machine)

Espressif's prebuilt `libnet80211.a` filters deauth/disassoc frames before they
reach the radio. The patch flips two instructions in `ieee80211_output.o`; the
script keeps a `.orig` backup and is idempotent.

```bash
python tools/patch_net80211.py            # patch the installed library
python tools/patch_net80211.py --restore  # undo
pio run -e cyd -t clean                   # force a relink
```

### 2.3 Flash

```bash
pio run -e cyd -t upload                  # add --upload-port COMx if needed
pio device monitor -b 115200              # optional serial console
```

First boot shows a self-test screen, then the welcome page. Tap anywhere to
enter.

## 3. Using it

### 3.1 Boot password

Out of the box the board has no password: tapping `进入系统` on the welcome
screen goes straight to the menu. Tap it once and the firmware asks you to
**set** one (at least 4 characters, `A-Z a-z 0-9 -`). From then on that screen
requires the password, and the menu only appears after a correct entry.

- Nothing is stored in clear text. NVS keeps a random 16-byte salt and a 32-byte
  digest computed as `digest = SHA-256(salt ‖ digest ‖ password)` repeated 2048
  times, so a flash dump does not reveal the password.
- Change it later: on the menu tap `修改开机密码`, enter the current password,
  then the new one.
- Five wrong entries block the keypad for 15 seconds.
- Lost it? Over serial: `Z reset` wipes the stored digest and the board asks
  for a fresh password on the next unlock. `Z` prints the state,
  `Z set <pw>` stores one and `Z check <pw>` verifies without touching the UI.

### 3.2 Scan for a target

`Attacks -> pick a mode -> the board scans` and lists SSIDs with channel and
signal strength. The list is scanned once per visit; leave and re-enter to
refresh.

### 3.3 Deauth kick (no password)

1. `Attacks -> Deauth kick`
2. Tap the target AP. Transmission starts immediately.
3. The status page shows frames sent, clients seen, and the current channel.
4. `Stop` ends the attack; clients re-associate within seconds.

Use it against your own gear: the effect lasts only while frames are being
sent.

### 3.4 Gateway poisoning (needs the password)

1. `Attacks -> Gateway poisoning`
2. Tap the AP, type the Wi-Fi password on the on-screen keyboard (`Shift` for
   capitals and symbols, `-` and `_` are on the bottom row).
3. `Connect`. The board associates, learns the gateway, then answers ARP for the
   gateway address every ~180 ms.
4. Status page: `poison frames / failed / signal`.

Clients keep their Wi-Fi association but lose the default gateway, so LAN
traffic to the router still works while the internet path dies. The state is
reversible: stop the attack and ARP caches expire in about 90 seconds.

### 3.5 Handshake capture

1. Insert a FAT32 card.
2. `Attacks -> Capture`, tap the AP. The board locks to its channel and listens.
3. Ask a client to reconnect (toggle Wi-Fi on a phone) — a normal 4-way
   handshake is enough, no deauth required.
4. Status page counts EAPOL frames, complete handshakes and PMKIDs.
5. Pull the file:

```bash
python tools/pull_capture.py COM6 capture.hc22000   # port is auto-detected if omitted
```

or take the card out and copy `/cyd/capture.hc22000`.

### 3.6 MITM portal

1. Put your redirect targets in `/cyd/sites.jsonl`, one JSON object per line:

```json
{"name":"Example site","url":"http://example.com/"}
```

2. `Attacks -> MITM`, pick a preset, pick the AP, enter its password.
3. The board clones the SSID, hands out DHCP with itself as gateway and DNS.
4. Every DNS answer points at the board; every HTTP request either shows the
   recorded request list (redirect off) or a 302 to your chosen URL (redirect
   on, default).
5. Windows/Android/iOS captive-portal probes are answered with the redirect, so
   the browser opens the page by itself.

### 3.7 Cracking the capture on a PC

```bash
hashcat -m 22000 -a 0 capture.hc22000 wordlist.txt
hashcat -m 22000 -a 0 capture.hc22000 rockyou.txt -r rules/best64.rule
hashcat -m 22000 capture.hc22000 --show
```

No hashcat? `python tools/crack_hc22000.py capture.hc22000 wordlist.txt`
checks the file and brute-forces small dictionaries in pure Python.

Only WPA2-PSK handshakes are crackable offline. Pure WPA3-SAE keys are not
derived from a passphrase, so a captured SAE exchange is useless for offline
dictionary attacks.

### 3.8 Touch calibration

The first boot runs a four-corner calibration and stores the result in NVS.
If taps land off-target later, re-run it any of three ways:

- tap **触摸校准** on the home screen (also listed as *touch calibration*),
- send `B` over the serial console,
- or hold the **BOOT** button while powering on (clears the stored calibration).

Each corner is the average of every sample collected during the press (the
first 40 ms are ignored, at least three samples are required) and every read is
a median of five SPI frames, so one noisy sample cannot skew a corner. A tap
shorter than that is rejected and the same corner is asked again.

## 4. Files on the SD card

```
/cyd/sites.jsonl        MITM redirect presets (name + url)
/cyd/capture.hc22000    hashcat 22000 format, appended per session
```

`sites.jsonl` is parsed line by line, unknown keys are ignored, up to 12 entries
are shown.

## 5. Serial console

115200 baud. Handy when the touch screen is not calibrated or you want to script
a test. Full command table: [docs/serial-console.md](docs/serial-console.md).

Every screen, serial command and font glyph is checked by `python tools/audit.py`
(add `--port COM4` for the live layer on hardware). The claim-by-claim matrix,
including what each feature does *not* do, is in
[docs/feature-matrix.md](docs/feature-matrix.md).

```
i            info (heap, screen, wifi state)
s            scan APs
d <idx>      deauth attack on scanned AP #idx
y <idx> <pw> ARP gateway poisoning
h <idx>      handshake capture
V <skip>     dump capture file over serial
n <idx> <pw> MITM portal
z <url>      set redirect target
T            toggle redirect
x            stop everything
Z            boot lock: state (Z reset / Z set <pw> / Z check <pw>)
```

## 6. Troubleshooting

| Symptom | Cause / fix |
|---|---|
| `libnet80211.a` patch reports a missing pattern | different framework version — check `platform = espressif32@6.9.0`, `pio pkg update` then retry |
| Deauth sends frames but nothing drops | target enforces PMF (WPA3-SAE with MFPR), or the client is on 5 GHz / wired |
| Password page says the key is wrong | password typed with the on-screen keyboard; check the plaintext field before pressing Connect |
| Capture file empty | card missing or not FAT32; the status page shows `no sd` |
| MITM shows `0 clients` | that counter is clients joined to the board's own AP, not clients of the real AP |
| MITM page never appears | client uses HTTPS/HSTS or a non-80 port; the portal only speaks DNS + HTTP |

## 7. Limitations

* **2.4 GHz only.** The ESP32-WROOM-32 has no 5 GHz front end; 5 GHz-only
  clients cannot join the MITM AP. They can still be cut off by gateway
  poisoning if they share the same L2 segment.
* **No NAT.** lwIP in this Arduino core is built without `ip_napt`, so the MITM
  portal answers DNS/HTTP locally instead of routing traffic. Clients see the
  portal page, not working internet.
* **Deauth vs PMF.** 802.11w protected management frames make deauth useless by
  design; nothing on this hardware changes that.
* **Wired clients** are unaffected by deauth and reachable only through ARP
  poisoning.

## 8. Project layout

```
src/main.cpp                          firmware (UI + all four tools)
src/Setup_ESP32_2432S028R_ST7789.h    TFT_eSPI configuration
src/cjk_font.h, src/digit_font.h      generated 1-bit glyph tables (OFL font)
tools/                                host-side helpers (patch, capture, crack)
docs/                                 serial console, fonts, sample presets
```

## 9. Contributing

Issues and pull requests are welcome — see [CONTRIBUTING.md](CONTRIBUTING.md).
Please do not paste real SSIDs, BSSIDs or passwords into issues.

## 10. Security

See [SECURITY.md](SECURITY.md) for how to report a vulnerability and for the
threat model of a tool that is, by design, offensive.

## 11. License

MIT — see [LICENSE](LICENSE). Third-party components and the SIL OFL font data
are listed in [NOTICE.md](NOTICE.md).

## 12. Legal

Use this only on networks you own or have written permission to test.
Transmitting deauth frames, poisoning ARP or operating a rogue access point
against third-party networks is a criminal offence in most jurisdictions.
The authors take no responsibility for misuse.
