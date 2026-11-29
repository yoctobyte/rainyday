"""Rainyday: tools/wcryptotest.sh's checker. Random cases for each call of
kernel/lib/wcrypto.c (through tests/lib/wcrypto_cli.c), each answer
compared with Python's own; prints the first difference, or "wcryptotest: ok"."""
import hashlib, hmac, os, random, subprocess, sys
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from cryptography.hazmat.primitives.ciphers.aead import AESCCM, AESGCM
from cryptography.hazmat.primitives.cmac import CMAC
from cryptography.hazmat.primitives.keywrap import aes_key_wrap

cli = subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
rounds = int(sys.argv[2])
bad = 0
rnd = random.Random(int.from_bytes(os.urandom(8), "little"))

def h(b): return b.hex() if b else "."
def ask(*a):
    cli.stdin.write(" ".join(str(x) for x in a) + "\n"); cli.stdin.flush()
    return cli.stdout.readline().strip()
def rb(n): return bytes(rnd.getrandbits(8) for _ in range(n))
def check(what, got, want, case):
    global bad
    if got != want and bad < 5:
        print(f"wcryptotest: FAIL {what}: {case}\n  got  {got}\n  want {want}")
    if got != want:
        bad += 1

def aes_ecb(key, b):
    e = Cipher(algorithms.AES(key), modes.ECB()).encryptor(); return e.update(b) + e.finalize()

# CCMP's AAD and nonce, from IEEE 802.11 12.5.3.3.3/4, written apart from the C
def ccmp_ref(hdr, pn):
    fc = int.from_bytes(hdr[0:2], "little")
    ftype, stype = (fc >> 2) & 3, (fc >> 4) & 15
    a4 = (fc & 0x0300) == 0x0300
    qos = ftype == 2 and bool(stype & 8)
    prio = 0
    m = fc
    if ftype == 2:
        m &= ~0x0070
        if qos:
            m &= ~0x8000
            prio = hdr[24 + (6 if a4 else 0)] & 0x0f
    m &= ~(0x0800 | 0x1000 | 0x2000)
    m |= 0x4000
    aad = m.to_bytes(2, "little") + hdr[4:22] + bytes([hdr[22] & 0x0f, 0])
    if a4: aad += hdr[24:30]
    if qos: aad += bytes([prio, 0])
    flags = prio | (0x10 if ftype == 0 else 0)
    nonce = bytes([flags]) + hdr[10:16] + pn  # pn: PN5 first (wpa_supplicant writes pn[5] as PN0)
    return aad, nonce

def frame_header():
    ftype = rnd.choice([0, 2, 2])
    stype = rnd.choice([0, 8]) if ftype == 2 else rnd.randrange(16)
    ds = rnd.randrange(4) if ftype == 2 else 0
    fc = (ftype << 2) | (stype << 4) | (ds << 8) | (rnd.getrandbits(1) << 11) | (rnd.getrandbits(1) << 12) \
        | (rnd.getrandbits(1) << 13) | (rnd.getrandbits(1) << 15 if ftype == 2 and stype & 8 else 0)
    hdr = fc.to_bytes(2, "little") + rb(22)
    if ds == 3: hdr += rb(6)
    if ftype == 2 and stype & 8: hdr += rb(2)
    return hdr

for i in range(rounds):
    d = rb(rnd.choice([0, 1, 55, 56, 63, 64, 65, 119, 120, rnd.randrange(300)]))
    check("sha1", ask("sha1", h(d)), hashlib.sha1(d).hexdigest(), h(d))
    check("sha256", ask("sha256", h(d)), hashlib.sha256(d).hexdigest(), h(d))
    k = rb(rnd.choice([0, 16, 32, 64, 65, 100]))
    check("hmac1", ask("hmac1", h(k), h(d)), hmac.new(k, d, "sha1").hexdigest(), h(k))
    check("hmac256", ask("hmac256", h(k), h(d)), hmac.new(k, d, "sha256").hexdigest(), h(k))
    if i % 20 == 0:
        pw = bytes(rnd.choice(b"abcdefghijklmnop 0123456789") for _ in range(rnd.randrange(8, 64)))
        ssid = rb(rnd.randrange(1, 33)); it = rnd.choice([1, 2, 4096 if i == 0 else 50]); n = rnd.choice([20, 32, 40])
        check("pbkdf2", ask("pbkdf2", h(pw), h(ssid), it, n), hashlib.pbkdf2_hmac("sha1", pw, ssid, it, n).hex(), pw)
    key, iv = rb(16), rb(16)
    blocks = rb(16 * rnd.randrange(0, 6))
    e = Cipher(algorithms.AES(key), modes.CBC(iv)).encryptor(); want = e.update(blocks) + e.finalize()
    check("cbc enc", ask("cbce", h(key), h(iv), h(blocks)), want.hex() if blocks else "", key.hex())
    check("cbc dec", ask("cbcd", h(key), h(iv), h(want)), blocks.hex(), key.hex())
    check("cbc odd length", ask("cbce", h(key), h(iv), h(rb(17))), "-", "")
    kw = rb(8 * rnd.randrange(2, 8)); wrapped = aes_key_wrap(key, kw)
    check("unwrap", ask("unwrap", h(key), h(wrapped)), kw.hex(), len(kw))
    bw = bytearray(wrapped); bw[rnd.randrange(len(bw))] ^= 1
    check("unwrap, a bit flipped", ask("unwrap", h(key), h(bytes(bw))), "-", len(kw))
    c = CMAC(algorithms.AES(key)); c.update(d); check("cmac", ask("cmac", h(key), h(d)), c.finalize().hex(), h(d))
    M = rnd.choice([4, 8, 16]); nonce = rb(13); aad = rb(rnd.choice([0, 1, 14, 22, 30, 40])); pl = rb(rnd.randrange(0, 200))
    want = AESCCM(key, tag_length=M).encrypt(nonce, pl, aad or None)
    check("ccm enc", ask("ccme", h(key), h(nonce), M, h(pl), h(aad)), want.hex(), (M, len(pl), len(aad)))
    ct, tag = want[:len(pl)], want[len(pl):]
    check("ccm dec", ask("ccmd", h(key), h(nonce), M, h(ct), h(aad), h(tag)), pl.hex(), M)
    t2 = bytearray(tag); t2[rnd.randrange(M)] ^= 1 << rnd.randrange(8)
    check("ccm bad tag", ask("ccmd", h(key), h(nonce), M, h(ct), h(aad), h(bytes(t2))), "-", M)
    giv = rb(rnd.choice([12, 12, 16, 8]))
    check("gmac", ask("gmac", h(key), h(giv), h(d)), AESGCM(key).encrypt(giv, b"", d or None).hex(), len(giv))
    # CCMP: a frame in, the protected frame out, and back
    hdr = frame_header(); pn = rb(6); keyid = rnd.randrange(4); body = rb(rnd.randrange(0, 300))
    aad, nn = ccmp_ref(bytearray(hdr[:1]) + bytes([hdr[1] | 0x40]) + hdr[2:], pn)
    sealed = AESCCM(key, tag_length=8).encrypt(nn, body, aad)
    h8 = bytes([pn[5], pn[4], 0, 0x20 | keyid << 6, pn[3], pn[2], pn[1], pn[0]])
    want = bytes([hdr[0], hdr[1] | 0x40]) + hdr[2:] + h8 + sealed
    got = ask("seal", h(key), h(hdr + bytes(8) + body), len(hdr), h(pn), keyid)
    check("ccmp seal", got, want.hex(), (hdr.hex(), len(body)))
    check("ccmp open", ask("open", h(key), h(want[:len(hdr)]), h(want[len(hdr):])), body.hex(), hdr.hex())
    broken = bytearray(want); broken[rnd.randrange(len(hdr) + 8, len(broken))] ^= 1
    check("ccmp open, a bit flipped", ask("open", h(key), h(bytes(broken[:len(hdr)])), h(bytes(broken[len(hdr):]))),
          "-", hdr.hex())

# the standards' own vectors, a few
check("sha1 abc", ask("sha1", b"abc".hex()), "a9993e364706816aba3e25717850c26c9cd0d89d", "")
check("aes fips197", ask("cbce", "000102030405060708090a0b0c0d0e0f", "00" * 16, "00112233445566778899aabbccddeeff"),
      "69c4e0d86a7b0430d8cdb78070b4c55a", "")
check("pbkdf2 802.11 vector", ask("pbkdf2", b"password".hex(), b"IEEE".hex(), 4096, 32),
      "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e", "")
cli.stdin.close(); cli.wait()
print("wcryptotest: ok" if not bad else f"wcryptotest: FAIL ({bad})")
sys.exit(1 if bad else 0)
