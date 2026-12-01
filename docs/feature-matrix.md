# Feature matrix

Every feature this firmware claims is listed here with **how it is verified** and
**what it does not do**. Regenerate the automated part at any time:

```bash
python tools/audit.py                 # static only, no hardware
python tools/audit.py --port COM4     # adds the read-only live layer
```

Exit code is `0` when every screen, serial command and glyph is accounted for.
The last run on hardware: **11 screens, 45 serial commands (45 documented),
7470 font glyphs covering all 175 non-ASCII characters of `src/main.cpp`,
0 gaps**.

Layers: `static` (source-only), `live` (serial reads, resets the board once),
`disruptive` (transmits frames — never automated, see the last section).

---

## 1. Screen / UI layer

| Screen | Purpose | Draw | Tap-in | `redrawCurrent` | Verified by |
|---|---|---|---|---|---|
| `SC_CAL` | touch calibration: forced on first boot, re-enterable from `SC_HOME` → 触摸校准 and from serial `B`; each corner is the average of every sample in the press (first 40 ms ignored, ≥3 samples required), and the back chip cancels when a calibration already exists | `drawCal` | 4 corner taps | `drawCal` | static audit, manual boot |
| `SC_WELCOME` | boot splash, entry gate | `drawWelcome` | `SC_LOCK` / `SC_HOME` | yes | static audit |
| `SC_LOCK` | boot password (set / unlock / change) | `drawLock` | keyboard + confirm | yes | static audit, `Z` serial test |
| `SC_HOME` | hero + scan / attack / settings | `drawHome` | 4 cards + password row | yes | static audit |
| `SC_ATTACK` | four attack cards | `drawAttack` | 4 cards | yes | static audit |
| `SC_APLIST` | AP list with RSSI / channel / lock flag | `drawApList` | per-AP dispatch | yes | static audit, live scan |
| `SC_PASS` | on-screen keyboard for the AP password | `drawPass` | keys + confirm | yes | static audit |
| `SC_SITES` | JSONL presets (`/cyd/sites.jsonl`) | `drawSites` | select preset | yes | static audit |
| `SC_RUN1` | deauth / gateway-poison running page | `drawRun` | stop | yes | static audit |
| `SC_RUN2` | handshake capture running page | `drawRun` | stop | yes | static audit |
| `SC_RUN3` | MITM running page | `drawRun` | stop, toggle redirect | yes | static audit |

Tap dead-ends, missing draws and missing redraw cases are hard audit failures, so
a newly added screen cannot ship half-wired.

## 2. Attack modes

| Mode | Card | Needs AP password | Mechanism | Verified by |
|---|---|---|---|---|
| `atkMode 0` | 2.4G断网 | no | raw unicast/broadcast deauth + disassoc via `esp_wifi_80211_tx` | hardware: PC dropped in 8.5 s (unicast) / 10.3 s (400-frame burst) |
| `atkMode 3` | 网关毒化 | yes | ARP poisoning of the gateway + broadcast deauth, breaks the whole LAN | hardware: 4G/5G/wired all lost connectivity |
| `atkMode 1` | 抓包破解 | no | promiscuous EAPOL sniff → `/cyd/capture.hc22000` | hardware: 18 EAPOL frames, 1 valid hashcat 22000 line, cracked on PC |
| `atkMode 2` | 中间人接管 | yes | softAP twin (same or custom SSID) + DHCP + DNS hijack + HTTP portal + `/s/` reverse proxy | hardware: PC migrated to the twin in 3 s, DNS hijacked, target page rendered |

Deauth frames are standard 802.11 management frames, so the mode is independent
of SSID, vendor, channel and password. It silently does nothing against PMF
mandatory networks (pure WPA3-SAE, MFPR=1) and 5 GHz-only BSSIDs; wired clients
are unaffected by deauth and need mode 3.

## 3. Middlman (mode 2) sub-features

| Feature | Behaviour | Verified by |
|---|---|---|
| twin AP | `n <idx> <pass>` reuses the target SSID, `C <idx> <pass> <ssid>` uses a custom one | hardware: `[mit] ap=1 ssid=CYDMITM2 ip=192.168.4.1` |
| AP MAC hygiene | AP MAC reset to own MAC + locally-administered bit on every start | hardware: `[mit] apmac reset ...` |
| client kick | roam deauth moves clients off the real AP; guarded by `esp_wifi_ap_get_sta_list()` so already-joined clients are never kicked | hardware: PC joined the twin 3 s after the kick |
| DHCP | hand-built DHCP OFFER/ACK over `esp_wifi_internal_tx`, honours option 50 | hardware: PC got 192.168.4.2 from the board |
| DNS | every A query answered with the board IP, AAAA answered NOERROR/0 to force the A path | `nslookup neverssl.com 192.168.4.1` → 192.168.4.1 |
| captive portal | probe URLs (`connecttest.txt`, `generate_204`, `hotspot-detect.html`, …) 302 to `/__cyd` | `curl -H "Host: www.msftconnecttest.com" http://192.168.4.1/connecttest.txt` → 302 |
| target page | navigation requests get the preset site body, fetched over TLS with `setInsecure()` | hardware: `<title>《原神》官方网站…</title>`, 3521 B |
| `/s/` reverse proxy | `https://` inside HTML is rewritten to `http://192.168.4.1/s/`, so CSS/JS/images load with no client-side NAT | hardware: `[G] rewritten /s/ links=72`, `status=200 sent=20479` |
| passthrough | non-navigation requests are proxied to the same host+path (TCP first, TLS fallback) | hardware: sub-resources returned |
| observation mode | redirect off → dark portal page listing the last 10 requested domains | hardware: list of 10 domains rendered |
| `P` LAN poison | gratuitous ARP claiming the gateway; for wired neighbours on the same L2 | implemented, **ineffective on Windows hosts** (ARP cache retained) → default off |

Known limits: the client has **no real internet egress** (no NAPT in this
Arduino core), so HTTPS requests other than the rewritten sub-resources, POST
bodies and non-80 ports fail; HSTS domains never show the portal; 5 GHz-only
clients cannot join the 2.4 GHz twin.

## 4. Handshake capture

| Feature | Behaviour | Verified by |
|---|---|---|
| capture engine | `capStart`/`capTick`/`capStop`, 8 concurrent sessions, M1–M4 + PMKID | hardware: `eapol=18 hs=1 pmkid=0 lines=1` |
| hashcat format | `WPA*01`/`WPA*02` lines, MIC inside EAPOL zeroed (hashcat requirement) | `tools/selftest_hc22000.py` + `hashcat -m 22000` recovers the password |
| file handling | `/cyd/capture.hc22000` truncated at every start | `tools/pull_capture.py COM4 out.hc22000` |
| host cracker | `tools/crack_hc22000.py` (pure Python) and `tools/crack.bat` (hashcat if present) | `PASSWORD FOUND: hunter2` on the synthetic vector |

WPA3-SAE targets are captured but not crackable on a PC (SAE PMK is not
PBKDF2), so pick a WPA2-PSK network for a real recovery test.

## 5. Boot password

| Feature | Behaviour | Verified by |
|---|---|---|
| storage | salted SHA-256, 2048 rounds, salt+digest in NVS | `[lock] set=1` survives reboot |
| policy | letters, digits and `-` only, 4 characters minimum | serial `Z check 'Test-Ab1'` → 1, `'test-ab1'` → 0 |
| flows | first boot forces setup, later boots unlock, `SC_HOME` row re-keys after verifying the old password | `Z reset` / `Z set` / `Z check` |
| lockout | 5 wrong tries → 15 s cooldown | manual |

## 6. Serial console

45 commands, all documented in [serial-console.md](serial-console.md) and all
covered by the static audit (any command without a doc row, or any doc row
without a code branch, fails the build gate).

## 7. Build / release

| Item | State |
|---|---|
| `pio run -e cyd` | green, CI on every push |
| `python -m py_compile tools/*.py` | green |
| `python tools/audit.py` | green (static); `--port` green on hardware |
| font licence | Noto Sans CJK SC, SIL OFL 1.1, see [OFL.txt](OFL.txt) |
| libnet80211 patch | runtime script only, no patched binary is distributed |

## 8. Manual acceptance for the disruptive layer

Automating these would knock the operator's own network offline, so they stay
manual. Board on `COM4`, one phone or laptop as the client.

1. `s` → note the target AP index and channel.
2. **Deauth**: client associated to the AP, then `d <idx>`. Expect
   `[atk1] ch=… clients=… sent=…` climbing and the client dropped within ~10 s.
   Stop with `x`; the client must reconnect on its own.
3. **Capture**: `h <idx>`, bounce the client off and on 3 times, wait for
   `hs=1`; `H` stops, `V 0` pages the hash out, then
   `python tools/crack_hc22000.py capture.hc22000 wifi.txt`.
4. **MITM**: `n <idx> <password>`. Expect `[mit] ap=1`, the client migrating
   to the twin, `[mit] dhcp tx …`, `[mit] dns … hijack`. Open any http site —
   the preset page must render with styling and images.
5. **Observation**: `T` turns redirect off; reload → the board lists the
   domains it saw.
6. `x` stops everything; `q` prints counters for the report.
