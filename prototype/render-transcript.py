#!/usr/bin/env python3
"""Render a Ginux console transcript (with ANSI colours) as a terminal-style PNG.

usage: render-transcript.py LOG OUT.png [--from TEXT] [--to TEXT] [--title T] [--drop REGEX]...
The slice starts at the first line containing --from and ends before the first
line after it containing --to. Lines matching any --drop regex are left out.
"""
import argparse, re
from PIL import Image, ImageDraw, ImageFont

ap = argparse.ArgumentParser()
ap.add_argument('log'); ap.add_argument('out')
ap.add_argument('--from', dest='frm'); ap.add_argument('--to')
ap.add_argument('--title', default='Gibix')
ap.add_argument('--drop', action='append', default=[])
ap.add_argument('--cols', type=int, default=100)
a = ap.parse_args()

raw = open(a.log, 'rb').read().decode('utf-8', 'replace').replace('\r', '')
raw = re.sub(r'\x1b\[6n', '', raw)
raw = re.sub(r'\x1b\[[0-9;]*[HJK]', '', raw)       # cursor/clear: drop
raw = re.sub(r'\x1b\[\?[0-9;]*[a-zA-Z]', '', raw)
lines = raw.split('\n')
if a.frm:
    i = next(i for i, l in enumerate(lines) if a.frm in l)
    lines = lines[i:]
if a.to:
    j = next((j for j, l in enumerate(lines) if j and a.to in l), len(lines))
    lines = lines[:j]
# ash's line editor wraps the echoed command at 80 columns: join it back
joined = []
for l in lines:
    vis = re.sub(r'\x1b\[[0-9;]*m', '', l)
    if joined and joined[-1].startswith('gibix# ') and \
            len(re.sub(r'\x1b\[[0-9;]*m', '', joined[-1])) == 80:
        joined[-1] += l
    else:
        joined.append(l)
lines = joined
drops = [re.compile(d) for d in a.drop]
lines = [l for l in lines if not any(d.search(l) for d in drops)]
while lines and not lines[-1].strip():
    lines.pop()

BG = (24, 26, 33); FG = (220, 223, 228); BAR = (44, 47, 56)
PAL = {30: (60, 63, 70), 31: (235, 100, 100), 32: (130, 205, 120), 33: (230, 200, 110),
       34: (110, 160, 240), 35: (200, 130, 220), 36: (100, 200, 210), 37: FG}
PROMPT = (130, 205, 120)
font = ImageFont.truetype('/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf', 17)
bold = ImageFont.truetype('/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf', 17)
cw = font.getlength('M'); ch = 22
pad = 22; bar = 34

def spans(line):
    """yield (text, colour, bold) from an ANSI line"""
    col, b = FG, False
    pos = 0
    for m in re.finditer(r'\x1b\[([0-9;]*)m', line):
        if m.start() > pos:
            yield line[pos:m.start()], col, b
        for c in (m.group(1) or '0').split(';'):
            c = int(c or 0)
            if c == 0: col, b = FG, False
            elif c == 1: b = True
            elif c in PAL: col = PAL[c]
        pos = m.end()
    if pos < len(line):
        yield line[pos:], col, b

# wrap long lines at --cols (visible chars)
rows = []
for l in lines:
    vis = re.sub(r'\x1b\[[0-9;]*m', '', l)
    if len(vis) <= a.cols:
        rows.append(l); continue
    cur, n = '', 0
    for t, c, b in spans(l):
        for chx in t:
            if n == a.cols:
                rows.append(cur); cur, n = '', 0
            cur += chx; n += 1
    rows.append(cur)

W = int(pad * 2 + cw * a.cols)
H = bar + pad * 2 + ch * len(rows)
img = Image.new('RGB', (W, H), BG)
d = ImageDraw.Draw(img)
d.rectangle([0, 0, W, bar], fill=BAR)
for k, c in enumerate([(237, 106, 94), (245, 191, 79), (98, 197, 84)]):
    d.ellipse([14 + k * 22, 11, 26 + k * 22, 23], fill=c)
tw = d.textlength(a.title, font=font)
d.text(((W - tw) / 2, 7), a.title, font=font, fill=(170, 175, 185))
y = bar + pad
for r in rows:
    x = pad
    if r.startswith('gibix# '):
        d.text((x, y), 'gibix# ', font=bold, fill=PROMPT); x += cw * 7; r = r[7:]
    for t, c, b in spans(r):
        d.text((x, y), t, font=bold if b else font, fill=c); x += cw * len(t)
    y += ch
img.save(a.out)
print(a.out, img.size, len(rows), 'rows')
