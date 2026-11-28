# Serial console

115200 baud, 8N1. Send one command per line (single letters, arguments separated
by a space).

| Command | Action |
|---|---|
| `i` | print info: heap, screen, wifi state |
| `s` | scan for access points and print index / SSID / channel / RSSI / flags |
| `d <idx>` | start the deauth attack on the scanned AP with that index |
| `y <idx> <pass>` | start ARP gateway poisoning on that AP |
| `h <idx>` | start handshake capture on that AP |
| `V <skip>` | dump the captured .hc22000 lines over serial, 6 lines per page |
| `n <idx> <pass>` | start the MITM portal on that AP |
| `z <url>` | set the redirect target |
| `T` | toggle redirection on/off during MITM |
| `q` | print MITM counters (DNS hits, HTTP hits, clients) |
| `x` | stop everything |
| `Z` | boot-lock state (`Z reset` clears it, `Z set <pw>` stores one, `Z check <pw>` verifies) |

The UI drives the same functions; the console exists for debugging without the
touch screen.
