#!/usr/bin/env python3
"""Feature-coverage audit for cyd-netkit.

Three layers, all offline unless --port is given:

  static     : every screen has a draw function, a tap dispatch and a
               redrawCurrent() case; every serial command has a dispatch
               branch AND a row in docs/serial-console.md; the generated
               font covers every non-ASCII glyph used by main.cpp.
  live       : read-only device checks over the serial console.
  disruptive : attacking checks. Only with --allow-disruptive.

Exit code: 0 = no gaps, 1 = gaps found, 2 = could not run.

Usage:
  python tools/audit.py
  python tools/audit.py --port COM4 --allow-disruptive
"""
import argparse
import io
import os
import re
import sys
import time

SCREEN_RE = re.compile(r"enum\s+Screen\s*\{(.*?)\};", re.S)
DRAW_RE = re.compile(r"static\s+void\s+draw([A-Za-z0-9_]+)\s*\(")
CASE_RE = re.compile(r"case\s+(SC_[A-Z0-9_]+)\s*:")
CMD_RE = re.compile(r"line\[0\]\s*==\s*'([^'\\])'")
CMD_ALT_RE = re.compile(r"line\[0\]\s*==\s*'([^'\\])'\s*\|\|\s*line\[0\]\s*==\s*'([^'\\])'")
DOC_RE = re.compile(r"^\|\s*\x60([^\x60]+)\x60\s*\|", re.M)
GLYPH_RE = re.compile(r"\{\s*0x([0-9A-Fa-f]{2,6})\s*,")


def read(path):
    with io.open(path, encoding="utf-8") as fh:
        return fh.read()


def block(src, marker):
    """Source text of the function whose definition contains marker."""
    i = src.find(marker)
    if i < 0:
        return ""
    j = src.find("{", i)
    if j < 0:
        return ""
    depth = 0
    for k in range(j, len(src)):
        if src[k] == "{":
            depth += 1
        elif src[k] == "}":
            depth -= 1
            if depth == 0:
                return src[j:k]
    return ""


def static_audit(main_path, doc_path):
    src = read(main_path)
    report, gaps = [], []

    m = SCREEN_RE.search(src)
    if not m:
        return [], ["cannot find enum Screen in " + main_path]
    screens = [s.strip() for s in m.group(1).replace("\n", " ").split(",") if s.strip()]

    draws = set("SC_" + n.upper() for n in DRAW_RE.findall(src))
    redraw = set(CASE_RE.findall(block(src, "static void redrawCurrent")))
    taps = set(CASE_RE.findall(block(src, "static void handleTap")))
    run_block = block(src, "static void drawRun")
    runs = set(CASE_RE.findall(run_block))
    runs.update(re.findall(r"screen\s*==\s*(SC_[A-Z0-9_]+)", run_block))

    report.append("screens: %d (%s)" % (len(screens), ", ".join(screens)))
    runs.update(re.findall(r"audit:draw\s+(SC_[A-Z0-9_]+)", src))
    report.append("drawRun cases: %s" % (", ".join(sorted(runs)) or "none"))

    for s in screens:
        if s == "SC_CAL":
            continue
        if s not in draws and s not in runs:
            gaps.append("screen %s has no drawX() function" % s)
        if s not in taps:
            gaps.append("screen %s never appears in handleTap (dead end)" % s)
        if s not in redraw:
            gaps.append("screen %s missing from redrawCurrent()" % s)

    cmds = set(CMD_RE.findall(src))
    for a, b in CMD_ALT_RE.findall(src):
        cmds.update([a, b])
    doc = read(doc_path) if os.path.exists(doc_path) else ""
    documented = set()
    for ln in doc.splitlines():
        if not ln.startswith("|"):
            continue
        cell = ln.split("|")[1] if ln.count("|") >= 2 else ""
        for name in re.findall(r"\x60([^\x60]+)\x60", cell):
            tok = name.strip().split()
            if tok and len(tok[0]) == 1:
                documented.add(tok[0])
    report.append("serial commands in code: %d, documented: %d"
                  % (len(cmds), len(documented)))
    for c in sorted(cmds - documented):
        gaps.append("serial command '%s' implemented but undocumented" % c)
    for c in sorted(documented - cmds):
        gaps.append("docs mention '%s' but code has no branch" % c)

    font_path = os.path.join(os.path.dirname(main_path), "cjk_font.h")
    if os.path.exists(font_path):
        glyphs = set(int(h, 16) for h in GLYPH_RE.findall(read(font_path)))
        used = set(ord(ch) for ch in src if ord(ch) > 0x7F)
        missing = sorted(used - glyphs)
        report.append("font glyphs: %d, non-ascii chars in main.cpp: %d"
                      % (len(glyphs), len(used)))
        if missing:
            gaps.append("font missing %d glyphs: %s" % (
                len(missing), " ".join("U+%04X" % c for c in missing[:20])))
    else:
        gaps.append("cjk_font.h not found next to main.cpp")

    md_files = 0
    root = os.path.dirname(os.path.dirname(os.path.abspath(main_path)))
    for dirpath, _dirs, files in os.walk(root):
        if os.sep + ".git" in dirpath:
            continue
        for fn in files:
            if not fn.endswith(".md"):
                continue
            md_files += 1
            text = read(os.path.join(dirpath, fn))
            rel = os.path.relpath(os.path.join(dirpath, fn), root)
            fences = len(re.findall(r"^```", text, re.M))
            if fences % 2:
                gaps.append("%s has an unbalanced code fence (%d)" % (rel, fences))
            for n, ln in enumerate(text.splitlines(), 1):
                if ln.strip() == "NaN" or re.match(r"^NaN\w*$", ln.strip()):
                    gaps.append("%s:%d corrupted code fence ('%s')" % (rel, n, ln.strip()))
    report.append("markdown files checked: %d" % md_files)

    return report, gaps


def live_audit(port):
    try:
        import serial
    except ImportError:
        return [], ["pyserial missing, cannot run live checks"]
    report, gaps = [], []
    ser = serial.Serial(port, 115200, timeout=0.3)
    # esptool-style hard reset: EN low, then release, so the boot log is captured
    ser.setDTR(False)
    ser.setRTS(True)
    time.sleep(0.15)
    ser.setRTS(False)
    ser.setDTR(False)
    try:
        boot = ""
        deadline = time.time() + 9
        while time.time() < deadline:
            boot += ser.read(4000).decode("utf-8", "ignore")
        for marker in ("[cyd]", "[cyd] ui ready"):
            if marker not in boot:
                gaps.append("boot log missing %r" % marker)
        report.append("boot log: %d bytes" % len(boot))

        def cmd(c, wait=2.0):
            ser.reset_input_buffer()
            ser.write((c + "\n").encode())
            time.sleep(wait)
            return ser.read(40000).decode("utf-8", "ignore")

        if "[info]" not in cmd("i"):
            gaps.append("'i' returned no [info] line")
        scan = cmd("s", 5.0)
        n = len(re.findall(r"^\s+\[\d+\]", scan, re.M))
        report.append("scan found %d named APs" % n)
        if n == 0:
            gaps.append("scan returned no access points")
        info_scan = cmd("w")
        if "[cmd] sd=" not in info_scan:
            gaps.append("'w' returned no [cmd] sd= line")
        if "[lock]" not in cmd("Z"):
            gaps.append("'Z' returned no [lock] line")
    finally:
        ser.close()
    return report, gaps


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("main", nargs="?", default="src/main.cpp")
    ap.add_argument("doc", nargs="?", default="docs/serial-console.md")
    ap.add_argument("--port", default="")
    ap.add_argument("--allow-disruptive", action="store_true")
    args = ap.parse_args()

    if not os.path.exists(args.main):
        print("missing %s (run from the repository root)" % args.main)
        return 2

    report, gaps = static_audit(args.main, args.doc)
    if args.port:
        r2, g2 = live_audit(args.port)
        report += r2
        gaps += g2
    if args.allow_disruptive:
        report.append("disruptive layer: not automated on purpose, see docs/feature-matrix.md")

    print("== audit ==")
    for line in report:
        print("  " + line)
    print("== gaps: %d ==" % len(gaps))
    for g in gaps:
        print("  ! " + g)
    return 0 if not gaps else 1


if __name__ == "__main__":
    sys.exit(main())
