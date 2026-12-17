# pyhello (0161): CPython 3.12 for Windows on NOT, a scripting runtime's everyday parts, one line each, then
# "pyhello: ok" when all passed: files and directories, json, hashlib (OpenSSL's libcrypto), zlib and lzma,
# sqlite3, threads, a subprocess (python itself, its output through a pipe), a TCP socket on 127.0.0.1, time;
# the same lines in pyhello.out beside the script.
import hashlib, json, lzma, os, socket, sqlite3, subprocess, sys, tempfile, threading, time, zlib

failed = []
log = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "pyhello.out"), "w", encoding="utf-8")
_print = print

def print(*a, **k):                     # (each line also to pyhello.out beside the script: a console's output
    _print(*a, **k)                     #  may be a window's, not the caller's)
    _print(*a, file=log, flush=True)

def step(name, fn):
    try:
        r = fn()
        print("pyhello: %s: %s" % (name, r), flush=True)
    except Exception as e:      # (each step on its own: one failing leaves the rest to run)
        failed.append(name)
        print("pyhello: %s: FAILED %r" % (name, e), flush=True)

def files():
    d = tempfile.mkdtemp(prefix="pyhello")
    p = os.path.join(d, "a.txt")
    with open(p, "wb") as f:            # (bytes: text mode's newline is two on Windows)
        f.write(b"hallo wereld\n" * 100)
    os.rename(p, os.path.join(d, "b.txt"))
    n = os.path.getsize(os.path.join(d, "b.txt"))
    names = os.listdir(d)
    os.remove(os.path.join(d, "b.txt"))
    os.rmdir(d)
    assert n == 1300 and names == ["b.txt"], (n, names)
    return "%d bytes, %s" % (n, names)

def data():
    j = json.loads(json.dumps({"a": [1, 2, 3], "b": "é"}))
    h = hashlib.sha256(b"rainyday").hexdigest()
    assert h == "3756b5fab42243e42c7b73e1948df6716eb2463fabe958667a0174b13d5ee77b", h
    z = zlib.decompress(zlib.compress(b"x" * 10000))
    x = lzma.decompress(lzma.compress(b"y" * 10000))
    assert j["b"] == "é" and len(z) == 10000 and len(x) == 10000
    return "json, sha256 %s, zlib, lzma" % h[:16]

def sql():
    c = sqlite3.connect(":memory:")
    c.execute("create table t (k integer, v text)")
    c.executemany("insert into t values (?, ?)", [(i, str(i)) for i in range(1000)])
    (n, s), = c.execute("select count(*), sum(k) from t")
    assert (n, s) == (1000, 499500), (n, s)
    return "%d rows, sum %d" % (n, s)

def threads():
    total = []
    lock = threading.Lock()
    def work(k):
        for _ in range(1000):
            with lock:
                total.append(k)
    ts = [threading.Thread(target=work, args=(k,)) for k in range(4)]
    for t in ts:
        t.start()
    for t in ts:
        t.join()
    assert len(total) == 4000
    return "4 threads, %d" % len(total)

def child():
    r = subprocess.run([sys.executable, "-c", "import sys; print('child', sys.version_info[:2])"],
                       capture_output=True, text=True, timeout=60)
    assert r.returncode == 0 and r.stdout.startswith("child %s" % (sys.version_info[:2],)), (r.returncode, r.stdout, r.stderr)
    return r.stdout.strip()

def tcp():
    srv = socket.socket()
    srv.bind(("127.0.0.1", 0))
    srv.listen(1)
    port = srv.getsockname()[1]
    def serve():
        c, _ = srv.accept()
        c.sendall(c.recv(100).upper())
        c.close()
    t = threading.Thread(target=serve)
    t.start()
    s = socket.create_connection(("127.0.0.1", port), timeout=20)
    s.sendall(b"hello over tcp")
    got = s.recv(100)
    s.close()
    t.join()
    srv.close()
    assert got == b"HELLO OVER TCP", got
    return "port %d, %r" % (port, got)

def clock():
    a = time.monotonic()
    time.sleep(0.2)
    d = time.monotonic() - a
    assert 0.15 < d < 2, d
    return "slept %.2f s" % d

print("pyhello: Python %s on %s" % (sys.version.split()[0], sys.platform), flush=True)
for name, fn in [("files", files), ("data", data), ("sqlite3", sql), ("threads", threads),
                 ("subprocess", child), ("tcp", tcp), ("time", clock)]:
    step(name, fn)
print("pyhello: ok" if not failed else "pyhello: failed: " + " ".join(failed), flush=True)
sys.exit(1 if failed else 0)
