# Serial console

115200 baud, 8N1. One command per line (single letters, arguments separated
by a space). The console exposes the same entry points the UI calls, so the
device can be driven without the touch screen.

## Everyday commands

| Command | Action |
|---|---|
| `i` | print info: heap, screen, wifi state, SD state |
| `s` | scan for access points and print index / SSID / channel / RSSI / flags |
| `d <idx>` | start the deauth attack on the scanned AP with that index |
| `y <idx> <pass>` | start ARP gateway poisoning on that AP |
| `h <idx>` | start handshake capture on that AP |
| `V <skip>` | dump the captured .hc22000 lines over serial, 6 lines per page |
| `n <idx> <pass>` | start the MITM portal on that AP |
| `z <url>` | set the redirect target |
| `T` | toggle redirection on/off during MITM |
| `q` | print MITM counters (DNS hits, HTTP hits, clients) and the request log |
| `x` | stop every attack (deauth, ARP, capture, MITM) |
| `B` | clear the stored touch calibration and jump to the four-corner calibration screen |
| `Z` | boot-lock state (`Z reset` clears it, `Z set <pw>` stores one, `Z check <pw>` verifies) |

## Capture helpers

| Command | Action |
|---|---|
| `H` | stop the handshake capture |
| `W` | lab capture: target our own CYDTEST soft AP instead of a foreign one |

## MITM / twin helpers

| Command | Action |
|---|---|
| `C <idx> <pass> <ssid>` | start the twin with a different SSID (debugging, avoids the same-name clash) |
| `P` | toggle upstream LAN ARP poisoning (helper, off by default) |
| `U` | toggle roam kicking (clients are kicked off the real AP onto the twin, on by default) |
| `Y` | reset the AP interface MAC to our own (clears a persisted clone) |
| `u` | toggle promiscuous sniffing |
| `G <url>` | fetch a URL through the reverse proxy and print status / bytes / rewritten links |

## Join / raw-TX probes

| Command | Action |
|---|---|
| `J <idx> <pass>` | join that AP as a station, print ip / gateway / channel |
| `R` | print every scanned AP with wpa2 / wpa3 / transition / MFPC / MFPR flags and the raw RSN IE |
| `b <idx>` | sample the beacon rate of that AP for 3 s (baseline for jam tests) |
| `v <idx>` | start the NAV duration jam on that AP |
| `f <idx> <pass>` | start the UDP flood towards the gateway |
| `m` | raw TX subtype matrix probe (which 802.11 types the driver accepts) |
| `M <idx>` | overwrite the STA MAC with that AP BSSID |
| `N <idx>` | send beacons spoofing that AP BSSID |
| `O <idx>` | send a broadcast deauth spoofing that AP BSSID |
| `Q <idx>` | send beacons from our own MAC (control case) |
| `D` | send one spoofed deauth to ourselves and report the link status |
| `I <ip>` | inject a forged ARP reply towards a soft-AP client (AP-side raw TX proof) |
| `A` | start the CYDTEST soft AP (WPA2, channel 11) and count station events |
| `K` | deauth every station currently joined to our soft AP |
| `L` | 400-round deauth burst against the soft-AP clients |
| `E` | print the soft-AP disconnect counter |

## Housekeeping

| Command | Action |
|---|---|
| `c` | redraw the current screen |
| `r` | re-initialise the SD card |
| `w` | print the SD state |
| `2` `3` `4` `5` `6` `7` | historical raw-TX experiments (BSSID clone, soft-AP MAC, beacon spoof). Kept for reference, each prints its own `[n]` diagnostics |

Anything not listed prints the short help line. The UI drives the same functions;
the console exists for debugging without the touch screen.
