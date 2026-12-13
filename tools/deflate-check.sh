#!/usr/bin/env bash
# NOT's deflate encoder (not/nt_deflate.c, 0143) against zlib's inflate, on the host: empty input, one byte,
# random bytes, long runs, text, a printed-page-like image (white rows, a few dark ones), mixtures, each fed in
# pieces of varied sizes (tools/deflate-test.c). Each must inflate to the input exactly, its Adler-32 checked.
# Prints sizes against the input's and zlib's own (level 6), for the record.
#   tools/deflate-check.sh
set -u
here=$(cd "$(dirname "$0")" && pwd)
w=$(mktemp -d "${TMPDIR:-/tmp}/deflate-check.XXXXXX")
trap 'rm -rf "$w"' EXIT
gcc -O2 -Wall -o "$w/dt" "$here/deflate-test.c" "$here/../not/nt_deflate.c" || { echo "deflate-check: FAILED (build)"; exit 1; }
python3 -I - "$w" <<'EOF' || { echo "deflate-check: FAILED"; exit 1; }
import os, random, subprocess, sys, zlib
w = sys.argv[1]
r = random.Random(143)
page = bytearray()
for y in range(800):                    # (a page: 2400 pixels a row, RGB, white but some rows with text-like dark spans)
    row = bytearray(b'\xff' * 7200)
    if y % 40 < 12:
        for x in range(0, 7200, 3):
            if r.random() < 0.3:
                row[x:x + 3] = b'\x10\x10\x10'
    page += row
words = b' '.join(r.choice([b'the', b'printer', b'page', b'NOT', b'deflate', b'window', b'a', b'of']) for _ in range(200000))
cases = {
    'empty': b'', 'one': b'x', 'two': b'ab', 'three': b'aaa',
    'random-1M': bytes(r.getrandbits(8) for _ in range(1 << 20)),
    'zeros-5M': bytes(5 << 20),
    'abab': b'ab' * 300000,
    'text': words,
    'page': bytes(page),
    'mixed': bytes(r.getrandbits(8) for _ in range(70000)) + bytes(200000) + words[:300000] + bytes(page[:500000]),
    'period-32767': (bytes(r.getrandbits(8) for _ in range(32767))) * 5,
    'period-32769': (bytes(r.getrandbits(8) for _ in range(32769))) * 5,
}
bad = 0
for name, data in cases.items():
    for seed in (1, 2, 3):
        p = subprocess.run([w + '/dt', str(seed)], input=data, capture_output=True)
        try:
            ok = p.returncode == 0 and zlib.decompress(p.stdout) == data
        except zlib.error as e:
            ok = False
            print('deflate-check: %s seed %d: %s' % (name, seed, e))
        if not ok:
            bad += 1
            print('deflate-check: %s seed %d: wrong (status %d)' % (name, seed, p.returncode))
    print('deflate-check: %-13s %9d bytes -> %8d (zlib -6: %8d)' % (name, len(data), len(p.stdout), len(zlib.compress(data, 6))))
sys.exit(1 if bad else 0)
EOF
echo "deflate-check: PASS"
