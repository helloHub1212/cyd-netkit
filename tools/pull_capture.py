
import serial, serial.tools.list_ports as lp, time, sys, io, os

def find_port():
    for p in lp.comports():
        h = (p.hwid or "").upper()
        d = (p.description or "").lower()
        if "1A86" in h or "CH340" in h or "USB-SERIAL" in d or "CP210" in h:
            return p.device
    best = None
    for p in lp.comports():
        if "COM1" != p.device:
            best = p.device
    return best

def main():
    port = sys.argv[1] if len(sys.argv) > 1 else find_port()
    out = sys.argv[2] if len(sys.argv) > 2 else "capture.hc22000"
    if not port:
        print("no serial port found"); return
    ser = serial.Serial(port, 115200, timeout=0.2)
    ser.setDTR(False); ser.setRTS(True); time.sleep(0.2); ser.setRTS(False); time.sleep(0.6)
    ser.reset_input_buffer()
    buf = ""
    t0 = time.time()
    while time.time() - t0 < 12:
        buf += ser.read(4096).decode("utf-8", "ignore")
        if "ui ready" in buf: break
    lines = {}
    skip = 0
    while True:
        ser.write(("V %d\n" % skip).encode())
        time.sleep(1.2)
        chunk = ""
        t1 = time.time()
        while time.time() - t1 < 4:
            chunk += ser.read(16384).decode("utf-8", "ignore")
            if "dump from=" in chunk: break
        got = 0
        for ln in chunk.splitlines():
            if ln.startswith("[cap] L"):
                head, body = ln.split(" ", 2)[1], ln.split(" ", 2)[2]
                idx = int(head[1:])
                lines[idx] = body.strip()
                got += 1
        fresh = len([k for k in lines if k >= skip])
        print("page from=%d got=%d fresh=%d" % (skip, got, fresh))
        if got < 6 or fresh == 0:
            break
        skip += got
        if skip > 300:
            break
    ser.close()
    txt = "\n".join(lines[k] for k in sorted(lines)) + ("\n" if lines else "")
    io.open(out, "w", encoding="utf-8", newline="\n").write(txt)
    print("wrote %s (%d lines)" % (out, len(lines)))

main()
