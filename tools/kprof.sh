#!/usr/bin/env bash
# tools/kprof.sh REPORT [SECONDS [N]]   (KPROF_ELF=the kernel: the wakers of every poller named): /proc/kprof's report (kernel/kprof.c)
# as its N (default 30) costliest lines: process, syscall (named) or trap
# vector, waits for the big lock and who held it (lock held: ...), calls, total and per call; with SECONDS, a share of one CPU.
#   on the box: echo 1 > /proc/kprof; ...load...; echo 0 > /proc/kprof; cat /proc/kprof > r
set -euo pipefail
exec python3 - "$@" <<'PY'
import re, sys
rep, secs, n = sys.argv[1], float(sys.argv[2]) if len(sys.argv) > 2 else 0, int(sys.argv[3]) if len(sys.argv) > 3 else 30
names = {}
for l in open('/usr/include/x86_64-linux-gnu/asm/unistd_64.h'):
    m = re.match(r'#define __NR_(\w+) (\d+)', l)
    if m: names[m.group(2)] = m.group(1)
vec = {'14': 'page fault', '6': '#UD', '13': '#GP', '7': '#NM'}
import os, subprocess
elf = os.environ.get('KPROF_ELF')
def where(a):
    if not elf: return 'at ' + a
    hi = int(subprocess.run(['nm', elf], capture_output=True, text=True).stdout.split('\n')[0].split()[0], 16) & ~0x3FFFFFF
    o = subprocess.run(['addr2line', '-f', '-s', '-e', elf, hex(hi | int(a, 16))], capture_output=True, text=True).stdout.split()
    return '%s (%s)' % (o[0], o[1]) if len(o) > 1 else 'at ' + a
rows, lost = [], ''
for l in open(rep):
    f = l.split()
    if len(f) != 5: continue
    name, tgid, what, cnt, ns = f[0], f[1], f[2], int(f[3]), int(f[4])
    if what == 'lost':
        lost = 'kprof: the table was full: %d events, %.1f ms, not in the lines below\n' % (cnt, ns / 1e6)
        continue
    if what.startswith('wake'):
        w = 'woke every poller: ' + where(what[4:])
    elif what == 'sched':
        w = 'lock held: scheduler'
    elif what.startswith('hold'):
        w = 'lock held: ' + names.get(what[4:], what[4:])
    elif what.startswith('hvec'):
        v = what[4:]; w = 'lock held: ' + ('trap' if v == '255' else vec.get(v, 'irq %d' % (int(v) - 32) if 32 <= int(v) < 48 else 'vector ' + v))
    elif what.startswith('lock'):
        w = 'lock wait: ' + names.get(what[4:], what[4:])
    elif what.startswith('vec'):
        v = what[3:]; w = vec.get(v, 'irq %d' % (int(v) - 32) if 32 <= int(v) < 48 else 'vector ' + v)
    else:
        w = names.get(what, 'syscall ' + what)
    rows.append((ns, name, tgid, w, cnt))
wakes = sorted((r for r in rows if r[3].startswith('woke ')), key=lambda r: r[4], reverse=True)
rows = sorted((r for r in rows if not r[3].startswith('woke ')), reverse=True)
tot = sum(r[0] for r in rows if not r[3].startswith(('lock ', 'woke ')))   # (a lock wait or hold is in its syscall's time)
held = sum(r[0] for r in rows if r[3].startswith('lock held'))
print('kprof: %.3f s of kernel time in all%s' % (tot / 1e9, ' (%.1f%% of one CPU)' % (100 * tot / 1e9 / secs) if secs else ''))
print(lost, end='')
if held:
    print('kprof: the big lock held %.3f s%s' % (held / 1e9, ' (%.1f%% of the time)' % (100 * held / 1e9 / secs) if secs else ''))
for ns, name, tgid, w, cnt in rows[:n]:
    print('%9.1f ms %5.1f%%  %-16s %6s  %-20s %9d calls %8.2f us' % (ns / 1e6, 100 * ns / max(tot, 1), name, tgid, w, cnt, ns / 1e3 / cnt))
for ns, name, tgid, w, cnt in wakes[:10]:
    print('%9d    %s%s' % (cnt, w, '' if not secs else ' (%.0f/s)' % (cnt / secs)))
PY
