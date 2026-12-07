#!/usr/bin/env python3
"""nnt/ntnames.h from nnt/sysfuncs.lst and nnt/w32ksvc.lst: the NT calls' names and argument counts by number."""
import os
here = os.path.dirname(os.path.abspath(__file__))
lines = [l.split() for l in open(os.path.join(here, 'sysfuncs.lst')) if l.strip() and not l.startswith('#')]
out = ["/* Generated from nnt/sysfuncs.lst by nnt/mknames.py: ReactOS's NT system calls, by number. */",
       'static const struct { const char *name; int nargs; } nt_calls[] = {']
out += ['    { "%s", %s },' % (n, a) for n, a in lines]
out += ['};', '#define NT_NCALLS %d' % len(lines)]
out += ['#define NR_%s %d' % (n, i) for i, (n, a) in enumerate(lines)
        if n in ('NtClose', 'NtWriteFile', 'NtTerminateProcess', 'NtYieldExecution', 'NtReadFile')]
w = [l.split() for l in open(os.path.join(here, 'w32ksvc.lst')) if l.strip() and not l.startswith('#')]
out += ['', "/* and win32k's, from nnt/w32ksvc.lst: numbered from 0x1000 */",
        'static const struct { const char *name; int nargs; } w32k_calls[] = {']
out += ['    { "%s", %s },' % (n, a) for n, a in w]
out += ['};', '#define W32K_NCALLS %d' % len(w)]
open(os.path.join(here, 'ntnames.h'), 'w').write('\n'.join(out) + '\n')
