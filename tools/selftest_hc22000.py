
import hmac, hashlib, os, sys, subprocess

def prf512(key, data):
    out = b""; i = 0
    while len(out) < 64:
        out += hmac.new(key, b"Pairwise key expansion\x00" + data + bytes([i]), hashlib.sha1).digest(); i += 1
    return out[:64]

def make_vec(pw, ssid, ap, sta, anonce, snonce):
    pmk = hashlib.pbkdf2_hmac("sha1", pw, ssid, 4096, 32)
    p = min(ap, sta) + max(ap, sta) + min(anonce, snonce) + max(anonce, snonce)
    kck = prf512(pmk, p)[:16]
    eapol = bytearray(121)
    eapol[0] = 2; eapol[1] = 3; eapol[2] = 0; eapol[3] = 117
    eapol[4] = 2                       # RSN descriptor
    eapol[5] = 0x01; eapol[6] = 0x0A   # MIC + pairwise + AES
    eapol[17:49] = snonce
    eapol[97:99] = bytes([0, 22])      # key data length = 22
    eapol[99:121] = bytes.fromhex("dd16000fac040100000fac040100000fac028000")
    mic = hmac.new(kck, bytes(eapol), hashlib.sha1).digest()[:16]
    eapol[81:97] = mic
    line = "WPA*02*%s*%s*%s*%s*%s*%s*00" % (mic.hex(), ap.hex(), sta.hex(), ssid.hex(),
                                            anonce.hex(), bytes(eapol).hex())
    return line

ssid = b"TSTNET"; ap = bytes.fromhex("001122334455"); sta = bytes.fromhex("66778899aabb")
anonce = os.urandom(32); snonce = os.urandom(32)
open("logs/selftest.hc22000", "w").write(make_vec(b"hunter2024", ssid, ap, sta, anonce, snonce) + "\n")
open("logs/selftest_wl.txt", "w").write("wrongpass\nhunter2024\n")
print("vector written")

# structural check of a real device line
ln = sys.stdin.read().strip()
if ln:
    f = ln.split("*")
    print("fields=%d type=%s" % (len(f), f[1]))
    e = bytes.fromhex(f[7])
    ki = (e[5] << 8) | e[6]
    print("eapol_len=%d keyinfo=0x%04X mic_bit=%d pairwise=%d ver=%d" % (len(e), ki, (ki >> 8) & 1, (ki >> 3) & 1, ki & 7))
    print("anonce_len=%d anonce_nonzero=%d snonce_nonzero=%d mic_nonzero=%d" % (
        len(bytes.fromhex(f[6])), any(bytes.fromhex(f[6])), any(e[17:49]), any(bytes.fromhex(f[2]))))
