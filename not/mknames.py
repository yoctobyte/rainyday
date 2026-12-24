#!/usr/bin/env python3
"""not/ntnames.h from not/sysfuncs.lst and not/w32ksvc.lst: the NT calls' names and argument counts by number."""
import os
here = os.path.dirname(os.path.abspath(__file__))
lines = [l.split() for l in open(os.path.join(here, 'sysfuncs.lst')) if l.strip() and not l.startswith('#')]
out = ["/* Generated from not/sysfuncs.lst by not/mknames.py: ReactOS's NT system calls, by number. */",
       'static const struct { const char *name; int nargs; } nt_calls[] = {']
out += ['    { "%s", %s },' % (n, a) for n, a in lines]
out += ['};', '#define NT_NCALLS %d' % len(lines)]
out += ['#define NR_%s %d' % (n, i) for i, (n, a) in enumerate(lines)
        if n in ('NtClose', 'NtWriteFile', 'NtTerminateProcess', 'NtAddBootEntry', 'NtReadFile')]
w = [l.split() for l in open(os.path.join(here, 'w32ksvc.lst')) if l.strip() and not l.startswith('#')]
out += ['', "/* and win32k's, from not/w32ksvc.lst: numbered from 0x1000 */",
        'static const struct { const char *name; int nargs; } w32k_calls[] = {']
out += ['    { "%s", %s },' % (n, a) for n, a in w]
out += ['};', '#define W32K_NCALLS %d' % len(w)]
w32 = [l.split() for l in open(os.path.join(here, 'w32ksvc32.lst')) if l.strip() and not l.startswith('#')]
idx = {n: i for i, (n, a) in enumerate(w)}
out += ['', "/* i386's win32k calls (not/w32ksvc32.lst, a WoW64 program's: 0200): their x64 number - 0x1000 (-1: none), argument count */",
        'static const struct { short nr; unsigned char nargs; } w32k32_calls[] = {']
out += ['    { %d, %s }, /* %s */' % (idx.get(n, -1), a, n) for n, a in w32]
out += ['};', '#define W32K32_NCALLS %d' % len(w32)]
open(os.path.join(here, 'ntnames.h'), 'w').write('\n'.join(out) + '\n')
