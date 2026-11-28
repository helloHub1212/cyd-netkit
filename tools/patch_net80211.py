#!/usr/bin/env python3
"""Patch Espressif's prebuilt libnet80211.a so the driver stops filtering
802.11 management frames (deauth / disassoc / auth / assoc).

Two instructions are rewritten inside ieee80211_output.o:

  P1  0x11a  beq  a15, 0xD0, 0x129   ->  j 0x129
      management frames that are not probe/beacon now take the accept path
  P2  0x1a2  beqz a7, 0x1ee          ->  j 0x1ee
      skips the source-MAC check, so frames may carry a spoofed AP address

Nothing else is touched. A backup named libnet80211.a.orig is created the
first time and is used to restore a clean copy on every run, so the script is
idempotent. Requires xtensa-esp32-elf-ar (ships with the PlatformIO toolchain).

usage:
  python tools/patch_net80211.py            # patch (or re-patch) the installed lib
  python tools/patch_net80211.py --restore  # put the original archive back
"""
import argparse
import glob
import os
import shutil
import subprocess
import sys
import tempfile

PATCHES = [
    # (display-order hex of the instruction, replacement bytes in disk order, comment)
    ("0b1f77", bytes([0xC6, 0x02, 0x00]), "P1 accept non-probe management frames"),
    ("048716", bytes([0x06, 0x12, 0x00]), "P2 skip source MAC check"),
]


def core_dir():
    env = os.environ.get("PLATFORMIO_CORE_DIR")
    if env:
        return env
    return os.path.join(os.path.expanduser("~"), ".platformio")


def find_lib():
    pat = os.path.join(core_dir(), "packages", "framework-arduinoespressif32*",
                       "tools", "sdk", "esp32", "lib", "libnet80211.a")
    hits = sorted(glob.glob(pat))
    if not hits:
        sys.exit("libnet80211.a not found under %s\n"
                 "install the framework first (pio run) or set PLATFORMIO_CORE_DIR" % core_dir())
    return hits[0]


def find_ar():
    pat = os.path.join(core_dir(), "packages", "toolchain-*xtensa*", "bin",
                       "xtensa-esp32-elf-ar*")
    hits = sorted(glob.glob(pat))
    if not hits:
        sys.exit("xtensa-esp32-elf-ar not found - install toolchain-xtensa-esp32")
    return hits[0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--restore", action="store_true", help="restore the pristine archive")
    ap.add_argument("--lib", help="explicit path to libnet80211.a")
    args = ap.parse_args()

    lib = args.lib or find_lib()
    ar = find_ar()
    orig = lib + ".orig"
    print("lib :", lib)
    print("ar  :", ar)

    if args.restore:
        if not os.path.exists(orig):
            sys.exit("no backup at " + orig)
        shutil.copy2(orig, lib)
        print("restored from", orig)
        return

    if not os.path.exists(orig):
        shutil.copy2(lib, orig)
        print("backup ->", orig)
    shutil.copy2(orig, lib)          # always start from the pristine archive

    work = tempfile.mkdtemp(prefix="n11_")
    obj = os.path.join(work, "ieee80211_output.o")
    subprocess.run([ar, "x", lib, "ieee80211_output.o"], cwd=work, check=True)
    data = bytearray(open(obj, "rb").read())

    ok = True
    for display_hex, repl, note in PATCHES:
        raw = bytes.fromhex(display_hex)[::-1]      # xtensa stores instructions reversed
        idx = data.find(raw)
        print("%-60s find=%d" % (note, idx))
        if idx < 0:
            ok = False
            continue
        data[idx:idx + 3] = repl
        print("%-60s wrote %s" % ("", " ".join("%02x" % b for b in repl)))

    if not ok:
        sys.exit("one or more patterns missing - wrong framework version?")

    open(obj, "wb").write(bytes(data))
    subprocess.run([ar, "r", lib, "ieee80211_output.o"], cwd=work, check=True)
    print("archive updated. run: pio run -e cyd -t clean && pio run -e cyd -t upload")


if __name__ == "__main__":
    main()
