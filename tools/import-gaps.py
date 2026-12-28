#!/usr/bin/env python3
"""import-gaps: the functions Windows programs import that nothing under NOT provides, sorted by how many
programs need them (poke, 12-28: implement from the top down).

  tools/import-gaps.py APPS_X SYS64 SYS32 EXTRA64 EXTRA32 NOTEXT_DEF

APPS_X: apps-fetch's x/ (a folder a program); SYS64/SYS32: ReactOS's system32 (amd64) and its i386 one (syswow64's);
EXTRA64/EXTRA32: folders of DLLs NOT adds (Wine's PE DLLs, a WOW32 set); NOTEXT_DEF: not/drv/notext.def.
An import is resolved by a DLL in the program's own folder tree, else as NOT's loader and impfix do it: the DLL (or
its _vista sibling), notext.dll, for an API set kernel32 and impfix's hosts, the Universal CRT's sets ucrtbase.
Ordinal imports are left out. objdump (x86_64-w64-mingw32-objdump, which reads PE32 too) lists the tables."""
import collections, os, re, subprocess, sys

OBJDUMP = os.environ.get('OBJDUMP', 'x86_64-w64-mingw32-objdump')
HOSTS = ['advapi32.dll', 'advapi32_vista.dll', 'ntdll.dll', 'user32.dll', 'gdi32.dll', 'shcore.dll', 'shell32.dll',
         'shlwapi.dll', 'version.dll', 'ole32.dll', 'oleaut32.dll', 'ucrtbase.dll', 'ws2_32.dll', 'bcrypt.dll',
         'crypt32.dll', 'secur32.dll', 'cfgmgr32.dll', 'setupapi.dll', 'psapi.dll', 'userenv.dll', 'rpcrt4.dll',
         'powrprof.dll', 'uxtheme.dll', 'dwmapi.dll', 'imm32.dll', 'winmm.dll', 'wtsapi32.dll', 'dbghelp.dll',
         'combase.dll', 'wintypes.dll']   # (as not/impfix.h's imf_hosts)
# not-winrt.sh's own DLLs (made at each run): what they export
NOTWRT = {'cryptbase.dll': {'SystemFunction036'}, 'ktmw32.dll': {'CreateTransaction', 'CommitTransaction',
          'RollbackTransaction'}, 'dbgcore.dll': {'MiniDumpWriteDump', 'MiniDumpReadDumpStream'},
          'bcryptprimitives.dll': {'ProcessPrng'}}
NOTWRT_ALL = {'api-ms-win-core-path-l1-1-0.dll', 'api-ms-win-core-synch-l1-2-0.dll'}   # (Wine's path.c, kernel32's: taken as whole)


def pe(path):
    """(machine 32/64, {dll: [names]}, [exports]) or None"""
    try:
        out = subprocess.run([OBJDUMP, '-p', path], capture_output=True, text=True, errors='replace').stdout
    except OSError:
        return None
    if 'Magic' not in out:
        return None
    bits = 32 if re.search(r'^Magic\s+010b', out, re.M) else 64
    imps, dll, exps, inexp = collections.defaultdict(list), None, [], False
    for ln in out.splitlines():
        m = re.match(r'\s*DLL Name: (\S+)', ln)
        if m:
            dll = m.group(1).lower()
            continue
        m = re.match(r'\t[0-9a-f]+\s+<none>\s+[0-9a-f]+\s+([A-Za-z_?@$][\w?@$]*)', ln)
        if m and dll:
            imps[dll].append(m.group(1))
            continue
        if ln.startswith('[Ordinal/Name Pointer] Table'):
            inexp = True
            continue
        if inexp:
            m = re.match(r'\s*\[\s*\d+\]\s+(?:\+base\[\s*\d+\]\s+[0-9a-f]+\s+)?(\S+)', ln)
            if m:
                exps.append(m.group(1))
            elif ln.strip() == '':
                inexp = False
    return bits, imps, exps


cache = {}


def exports(folder, name):
    key = (folder, name)
    if key not in cache:
        s = None
        try:
            for f in os.listdir(folder):
                if f.lower() == name:
                    r = pe(os.path.join(folder, f))
                    s = set(r[2]) if r else set()
                    break
        except OSError:
            pass
        cache[key] = s
    return cache[key]


def main():
    apps, sys64, sys32, extra64, extra32, ndef = sys.argv[1:7]
    notext = set()
    for ln in open(ndef):
        m = re.match(r'\s*(\w+)\s*=', ln)
        if m:
            notext.add(m.group(1))
    need = collections.defaultdict(set)              # (dll, fn, bits) -> programs
    for app in sorted(os.listdir(apps)):
        root = os.path.join(apps, app)
        own = {}
        for d, _, fs in os.walk(root):
            for f in fs:
                if f.lower().endswith(('.dll', '.exe')):
                    own.setdefault(f.lower(), os.path.join(d, f))
        for f, path in own.items():
            r = pe(path)
            if not r:
                continue
            bits, imps, _ = r
            sysd, extra = (sys64, extra64) if bits == 64 else (sys32, extra32)
            for dll, fns in imps.items():
                if dll in own:
                    continue
                if dll in NOTWRT_ALL:
                    continue
                if dll in NOTWRT:
                    have = set(NOTWRT[dll])
                elif dll.startswith('api-ms-win-crt-'):
                    have = exports(sysd, 'ucrtbase.dll') or set()
                else:
                    have = (exports(extra, dll) or exports(sysd, dll) or set()) | \
                           (exports(sysd, dll[:-4] + '_vista.dll') or set())
                    if dll.startswith(('api-ms-', 'ext-ms-')):
                        for h in ['kernel32.dll', 'kernel32_vista.dll'] + HOSTS:
                            have |= exports(sysd, h) or set()
                for fn in fns:
                    if fn not in have and fn not in notext:
                        need[(dll, fn, bits)].add(app)
    rows = sorted(need.items(), key=lambda kv: (-len(kv[1]), kv[0]))
    for (dll, fn, bits), progs in rows:
        print(f'{len(progs):3d} {bits} {dll} {fn}: {" ".join(sorted(progs))}')


if __name__ == '__main__':
    main()
