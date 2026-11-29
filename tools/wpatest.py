"""Rainyday: kernel/lib/wpa.c's handshakes against an authenticator written
here from IEEE 802.11-2020 12.7 (tools/wcryptotest.sh runs it): the 4-way
handshake and the group key handshake with random addresses, nonces and
keys, every reply's bits, MIC and keys checked; then frames that must be
refused (a bad MIC, a replay, the ANonce changed, a TKIP downgrade, a
broken key wrap). Prints "wpatest: ok"."""
import hashlib, hmac, os, random, struct, subprocess, sys
from cryptography.hazmat.primitives.keywrap import aes_key_wrap, aes_key_unwrap

cli = subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
rounds = int(sys.argv[2])
rnd = random.Random(int.from_bytes(os.urandom(8), "little"))
bad = 0

def h(b): return b.hex() if b else "."
def ask(*a):
    cli.stdin.write(" ".join(a) + "\n"); cli.stdin.flush()
    return cli.stdout.readline().split()
def rb(n): return bytes(rnd.getrandbits(8) for _ in range(n))
def check(what, ok, info=""):
    global bad
    if not ok:
        bad += 1
        if bad <= 6: print(f"wpatest: FAIL {what} {info}")

PAIRWISE, INSTALL, ACK, MIC, SECURE, ENC = 1 << 3, 1 << 6, 1 << 7, 1 << 8, 1 << 9, 1 << 12
RSN_CCMP = bytes([0x30, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 0, 0])
RSN_TKIP = bytes([0x30, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 1, 0, 0, 0x0f, 0xac, 2, 0, 0])

def prf384(pmk, aa, spa, an, sn):
    data = min(aa, spa) + max(aa, spa) + min(an, sn) + max(an, sn)
    out = b"".join(hmac.new(pmk, b"Pairwise key expansion\0" + data + bytes([i]), "sha1").digest() for i in range(3))
    return out[:16], out[16:32], out[32:48]

def eapol(info, replay, nonce, rsc, data, kck=None, keylen=16, ver=2):
    body = struct.pack(">BHH", 2, info | 2, keylen) + struct.pack(">Q", replay) + nonce + bytes(16) + rsc + bytes(8) \
        + bytes(16) + struct.pack(">H", len(data)) + data
    f = struct.pack(">BBH", ver, 3, len(body)) + body
    if kck:
        m = hmac.new(kck, f, "sha1").digest()[:16]
        f = f[:81] + m + f[97:]
    return f

def parse(f):
    info, = struct.unpack(">H", f[5:7]); replay, = struct.unpack(">Q", f[9:17])
    dl, = struct.unpack(">H", f[97:99])
    return info, replay, f[17:49], f[81:97], f[99:99 + dl]

def mic_ok(kck, f):
    z = f[:81] + bytes(16) + f[97:]
    return hmac.compare_digest(hmac.new(kck, z, "sha1").digest()[:16], f[81:97])

def wrap(kek, data):
    if len(data) % 8 or len(data) < 16:
        data += b"\xdd" + bytes((8 - (len(data) + 1) % 8) % 8)
        if len(data) < 16: data += bytes(16 - len(data))
    return aes_key_wrap(kek, data)

def gtk_kde(idx, tx, gtk): return bytes([0xdd, 6 + len(gtk), 0, 0x0f, 0xac, 1, idx | (tx << 2), 0]) + gtk

for r in range(rounds):
    ssid = rb(rnd.randrange(1, 33)); pw = "".join(rnd.choice("abcdefgh 12345XYZ!") for _ in range(rnd.randrange(8, 20)))
    if r % 25 == 0:
        want = hashlib.pbkdf2_hmac("sha1", pw.encode(), ssid, 4096, 32)
        check("psk", ask("psk", pw.encode().hex(), h(ssid)) == [want.hex()], pw)
        pmk = want
    else:
        pmk = rb(32)
    aa, spa = rb(6), rb(6)
    check("start", ask("start", h(pmk), h(aa), h(spa)) == ["ok"])
    replay = rnd.randrange(1 << 40)
    anonce, snonce = rb(32), rb(32)
    # message 1
    a = ask("rx", h(eapol(PAIRWISE | ACK, replay, anonce, bytes(8), b"")), h(snonce))
    check("msg1 answered", a and a[0] == "1", a)
    if not a or a[0] != "1": continue
    m2 = bytes.fromhex(a[1]); kck, kek, tk = prf384(pmk, aa, spa, anonce, snonce)
    info, rep, nonce, _, data = parse(m2)
    check("msg2 bits", info == (2 | PAIRWISE | MIC), hex(info))
    check("msg2 replay echoed", rep == replay)
    check("msg2 SNonce", nonce == snonce)
    check("msg2 MIC", mic_ok(kck, m2))
    check("msg2 RSN element", data == RSN_CCMP)
    # a message 1 again, the same ANonce: the same SNonce (the PTK kept)
    a = ask("rx", h(eapol(PAIRWISE | ACK, replay, anonce, bytes(8), b"")), h(rb(32)))
    check("msg1 again: the same SNonce", a and a[0] == "1" and parse(bytes.fromhex(a[1]))[2] == snonce)
    gtk, gidx, gtx, rsc = rb(16), rnd.choice([1, 2, 3]), rnd.randrange(2), rb(6) + bytes(2)
    kd = wrap(kek, RSN_CCMP + gtk_kde(gidx, gtx, gtk))
    m3info = PAIRWISE | INSTALL | ACK | MIC | SECURE | ENC
    # refused first: a bad MIC, the ANonce changed, TKIP, a broken wrap
    f = bytearray(eapol(m3info, replay + 1, anonce, rsc, kd, kck)); f[90] ^= 1
    check("msg3 bad MIC refused", ask("rx", h(bytes(f)), h(rb(32))) == ["-1"])
    check("msg3 other ANonce refused", ask("rx", h(eapol(m3info, replay + 1, rb(32), rsc, kd, kck)), h(rb(32))) == ["-1"])
    check("msg3 TKIP refused", ask("rx", h(eapol(m3info, replay + 1, anonce, rsc, wrap(kek, RSN_TKIP + gtk_kde(gidx, gtx, gtk)), kck)), h(rb(32))) == ["-1"])
    kb = bytearray(kd); kb[3] ^= 1
    check("msg3 broken wrap refused", ask("rx", h(eapol(m3info, replay + 1, anonce, rsc, bytes(kb), kck)), h(rb(32))) == ["-1"])
    check("msg3 wrong key refused", ask("rx", h(eapol(m3info, replay + 1, anonce, rsc, wrap(rb(16), RSN_CCMP + gtk_kde(gidx, gtx, gtk)), kck)), h(rb(32))) == ["-1"])
    # message 3
    a = ask("rx", h(eapol(m3info, replay + 1, anonce, rsc, kd, kck)), h(rb(32)))
    check("msg3 taken", a and a[0] == str(1 | 2 | 4 | 8), a)
    if not a or a[0] != "15": continue
    m4 = bytes.fromhex(a[1]); info, rep, nonce, _, data = parse(m4)
    check("msg4 bits", info == (2 | PAIRWISE | MIC | SECURE), hex(info))
    check("msg4 replay echoed", rep == replay + 1)
    check("msg4 MIC", mic_ok(kck, m4))
    check("msg4 no data, no nonce", data == b"" and nonce == bytes(32))
    check("TK", a[2] == tk.hex())
    check("GTK", a[3] == gtk.hex() and a[4] == str(gidx) and a[5] == str(gtx) and a[6] == rsc[:6].hex(), a[3:])
    # a replay of message 3 refused
    check("msg3 replay refused", ask("rx", h(eapol(m3info, replay + 1, anonce, rsc, kd, kck)), h(rb(32))) == ["-1"])
    # the group key handshake, twice
    for k in range(2):
        gtk2, gidx2, rsc2 = rb(16), rnd.choice([1, 2]), rb(6) + bytes(2)
        g = eapol(ACK | MIC | SECURE | ENC, replay + 2 + k, bytes(32), rsc2, wrap(kek, gtk_kde(gidx2, 0, gtk2)), kck)
        gb = bytearray(g); gb[85] ^= 4
        check("group bad MIC refused", ask("rx", h(bytes(gb)), h(rb(32))) == ["-1"])
        a = ask("rx", h(g), h(rb(32)))
        check("group taken", a and a[0] == str(1 | 4), a)
        if not a or a[0] != "5": continue
        gr = bytes.fromhex(a[1]); info, rep, _, _, data = parse(gr)
        check("group reply", info == (2 | MIC | SECURE) and rep == replay + 2 + k and mic_ok(kck, gr) and data == b"", hex(info))
        check("new GTK", a[3] == gtk2.hex() and a[4] == str(gidx2) and a[6] == rsc2[:6].hex())
        check("group replay refused", ask("rx", h(g), h(rb(32))) == ["-1"])

# RSN elements as the libraries ask them told
check("parse ours", ask("parse", RSN_CCMP.hex()) == ["2", "8", "8", "2", "0", "0"], ask("parse", RSN_CCMP.hex()))
mixed = bytes([0x30, 24, 1, 0, 0, 0x0f, 0xac, 2, 2, 0, 0, 0x0f, 0xac, 4, 0, 0x0f, 0xac, 2, 1, 0, 0, 0x0f, 0xac, 2, 0x0c, 0])
check("parse mixed", ask("parse", mixed.hex()) == ["2", str(8 | 2), "2", "2", "12", "0"], ask("parse", mixed.hex()))
sae = bytes([0x30, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 8, 0xc0, 0])
check("parse SAE with MFP", ask("parse", sae.hex()) == ["2", "8", "8", str(1 << 10), str(0xc0), str(1 << 5)], ask("parse", sae.hex()))
check("parse short (defaults)", ask("parse", "30020100") == ["2", "8", "8", "1", "0", "0"], ask("parse", "30020100"))
check("parse truncated", ask("parse", "3008010000") == ["-"])
check("parse bad count", ask("parse", "300a01000000ac0405000000") == ["-"])
for _ in range(2000):                   # random garbage: no crash (ASan watches)
    ask("parse", (bytes([0x30, rnd.randrange(40)]) + rb(rnd.randrange(40))).hex())
check("passphrase too short", ask("psk", b"short".hex(), "61") == ["-"])
check("64 hex digits", ask("psk", ("ab" * 32).encode().hex(), "61") == ["ab" * 32])
cli.stdin.close(); cli.wait()
print("wpatest: ok" if not bad else f"wpatest: FAIL ({bad})")
sys.exit(1 if bad else 0)
