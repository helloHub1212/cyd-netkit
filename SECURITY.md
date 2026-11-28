# Security policy

## What this project is

CYD NetKit is an **offensive** Wi-Fi tool: it injects management frames, spoofs ARP
replies and runs a rogue access point. That behaviour is the feature, not a
vulnerability, and reports about it will be closed.

## What counts as a vulnerability

* Remote code execution or memory corruption triggered by received 802.11 frames,
  a malicious `sites.jsonl`, or a malicious DHCP/DNS client.
* Crash or watchdog loop reachable without physical access (a frame or a web
  request that bricks the UI until power cycle).
* Credentials leaking where they should not: Wi-Fi passwords written to the SD
  card, the serial console, or the MITM request log.
* Anything that makes the device attack a network the operator did not select.

## Reporting

Open a private security advisory on GitHub (Security -> Advisories -> Report a
vulnerability) instead of a public issue. Include firmware commit, board
revision, and a reproduction. Expect a first reply within a week.

## Threat model / non-goals

| Item | Status |
|---|---|
| Stored Wi-Fi passwords | only kept in NVS after a successful join, to prefill the keyboard next time; `pio run -t erase` wipes them |
| Capture file | written to the SD card in hashcat format; it is a credential-adjacent artifact, treat the card as sensitive |
| HTTPS traffic | never decrypted; the portal speaks DNS and plain HTTP only |
| Secure boot / flash encryption | not enabled - anyone with USB access can reflash the board |
| Physical attacker | out of scope |

## Hardening tips for users

* Keep `sites.jsonl` and `capture.hc22000` off shared or synced folders.
* Run `esptool.py erase_flash` (or `pio run -t erase`) before selling or giving
  the board away.
* Use a dedicated GitHub SSH key for pushing, not one shared with other services
  (`~/.ssh/config` with `IdentitiesOnly yes` is the pattern used here).
