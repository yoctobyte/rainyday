#!/usr/bin/env python3
"""nnt/ntnames.h from nnt/sysfuncs.lst: the NT calls' names and argument counts by number."""
import os
here = os.path.dirname(os.path.abspath(__file__))
lines = [l.split() for l in open(os.path.join(here, 'sysfuncs.lst')) if l.strip() and not l.startswith('#')]
out = ["/* Generated from nnt/sysfuncs.lst by nnt/mknames.py: ReactOS's NT system calls, by number. */",
       'static const struct { const char *name; int nargs; } nt_calls[] = {']
out += ['    { "%s", %s },' % (n, a) for n, a in lines]
out += ['};', '#define NT_NCALLS %d' % len(lines)]
out += ['#define NR_%s %d' % (n, i) for i, (n, a) in enumerate(lines)
        if n in ('NtClose', 'NtWriteFile', 'NtTerminateProcess', 'NtYieldExecution', 'NtReadFile')]
open(os.path.join(here, 'ntnames.h'), 'w').write('\n'.join(out) + '\n')
