# Third-party notices

This project bundles the following third-party components. Their licenses apply
to the parts listed; everything else is MIT (see LICENSE).

## Build-time dependencies (pulled by PlatformIO, not vendored)

| Component | Version | License | Used for |
|---|---|---|---|
| [TFT_eSPI](https://github.com/Bodmer/TFT_eSPI) | 2.5.43 | FreeBSD | display driver |
| [Arduino-ESP32 core](https://github.com/espressif/arduino-esp32) | 2.0.17 | LGPL-2.1 | Arduino API |
| [ESP-IDF](https://github.com/espressif/esp-idf) prebuilt libraries | 4.4 | Apache-2.0 | WiFi/lwIP/etc. |

## Vendored source

`lib/XPT2046_Touchscreen` - Paul Stoffregen, MIT. The original header notice is
kept in the source files; the full MIT text is reproduced in LICENSE.

## Font data

`src/cjk_font.h` and `src/digit_font.h` are 1-bit bitmap renderings produced by
`tools/gen_cjk_font.py` and `tools/gen_digit_font.py` from
**Noto Sans CJK SC Regular** (Google / Adobe), licensed under the
SIL Open Font License 1.1. The license text is in `docs/OFL.txt`.
Regenerating the headers with a different font is supported:
`python tools/gen_cjk_font.py --font path/to/font.ttf`.

## Local modification of an Espressif binary (not redistributed)

`tools/patch_net80211.py` patches `libnet80211.a` inside the locally installed
`framework-arduinoespressif32` package (Apache-2.0) so that the driver stops
filtering 802.11 management frames. This repository ships **only the patch
script**, never the patched archive. If you redistribute a modified
`libnet80211.a`, keep the Espressif copyright notices and state that the file
was modified (Apache-2.0 section 4).
