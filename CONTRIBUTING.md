# Contributing

Thanks for taking a look. This is a small firmware project; keep patches focused.

## Before you open a PR

1. `pio run -e cyd` builds cleanly (CI runs the same command).
2. If you changed UI strings, regenerate the glyph tables and commit the result:

   `bash
   python tools/gen_cjk_font.py   --font path/to/NotoSansCJKsc-Regular.otf
   python tools/gen_digit_font.py --font path/to/NotoSansCJKsc-Regular.otf
   `

   Only commit tables generated from a font whose license allows redistribution.
3. No real SSIDs, BSSIDs, passwords or captured handshakes in code, fixtures,
   logs or commit messages.
4. Keep the serial console command table in `docs/serial-console.md` in sync with
   `runCommand()` in `src/main.cpp`.

## Style

* C++ for `src/`, 2-space indent, no tabs, `static` for file-local symbols.
* Keep functions that touch the radio small and non-blocking; the UI runs in
  `loop()` and a long `delay()` freezes the touch screen (and can trip the task
  watchdog).
* Python tools: standard library only where possible, `argparse` for CLIs, no
  hard-coded absolute paths or COM ports.

## Commit messages

Imperative mood, one line under 72 characters, body explains *why*:

```
deauth: patch out the driver sanity check

The prebuilt libnet80211.a drops deauth frames before they reach the radio,
so the firmware could only report rc=0 without transmitting anything.
```

## Reporting bugs

Use the issue template. Include board revision (v1/v2/v3), the serial log from
boot to the failure, and which of the four modes was running.
