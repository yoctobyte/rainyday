#!/usr/bin/env python3
# A terminal's screen from what a program wrote to it (VT sequences: cursor moves, erases, colours left out): the
# screen as text, WIDTHxHEIGHT (default 80x25, ptyrun's). For checks of full-screen console programs (0225).
#   tools/vt-render.py RAW [WIDTH HEIGHT]
import re, sys

raw = open(sys.argv[1], 'rb').read().decode('utf-8', 'replace')
W = int(sys.argv[2]) if len(sys.argv) > 2 else 80
H = int(sys.argv[3]) if len(sys.argv) > 3 else 25
scr = [[' '] * W for _ in range(H)]
x = y = 0
sx = sy = 0
i = 0
tok = re.compile(r'\x1b\[([?0-9;]*)([@-~])|\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)|\x1b[()][0-9A-Za-z]|\x1b[78=>]|\x1b.|.', re.S)


def scroll():
    del scr[0]
    scr.append([' '] * W)


for m in tok.finditer(raw):
    t = m.group(0)
    if m.group(2):
        ps = [int(p) if p.isdigit() else 0 for p in m.group(1).lstrip('?').split(';')] if m.group(1) else []
        p1 = ps[0] if ps else 0
        f = m.group(2)
        if f in 'Hf':
            y = max(1, p1) - 1 if ps else 0
            x = max(1, ps[1]) - 1 if len(ps) > 1 else 0
        elif f == 'A': y -= max(1, p1)
        elif f == 'B': y += max(1, p1)
        elif f == 'C': x += max(1, p1)
        elif f == 'D': x -= max(1, p1)
        elif f == 'G': x = max(1, p1) - 1
        elif f == 'd': y = max(1, p1) - 1
        elif f == 'K':
            a, b = {0: (x, W), 1: (0, x + 1), 2: (0, W)}.get(p1, (x, W))
            for j in range(a, min(b, W)):
                scr[y][j] = ' '
        elif f == 'J':
            rows = {0: range(y + 1, H), 1: range(0, y), 2: range(H)}.get(p1, range(H))
            for r in rows:
                scr[r] = [' '] * W
            if p1 == 0:
                for j in range(x, W): scr[y][j] = ' '
            elif p1 == 1:
                for j in range(0, min(x + 1, W)): scr[y][j] = ' '
        elif f == 'X':
            for j in range(x, min(x + max(1, p1), W)): scr[y][j] = ' '
        elif f == 's': sx, sy = x, y
        elif f == 'u': x, y = sx, sy
        x, y = min(max(x, 0), W - 1), min(max(y, 0), H - 1)
        continue
    if t.startswith('\x1b'):
        if t == '\x1b7': sx, sy = x, y
        elif t == '\x1b8': x, y = sx, sy
        continue
    if t == '\r': x = 0
    elif t == '\n':
        y += 1
        if y >= H:
            scroll(); y = H - 1
    elif t == '\b': x = max(0, x - 1)
    elif t == '\t': x = min(W - 1, (x // 8 + 1) * 8)
    elif t >= ' ':
        if x >= W:
            x = 0; y += 1
            if y >= H:
                scroll(); y = H - 1
        scr[y][x] = t
        x += 1
for r in scr:
    print(''.join(r).rstrip())
