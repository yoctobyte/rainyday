#!/usr/bin/env python3
# ros-imports-check.py PATCHED_DIR SYSTEM32: every import of each patched DLL and program must resolve in the
# mix the tests run (PATCHED_DIR's files over SYSTEM32's): a DLL built from another ReactOS commit than the
# system32 may want an export the system32's DLLs do not have (0129's follow-up). Exits 1 naming each one.
import os,re,subprocess,sys
pd,s32=sys.argv[1],sys.argv[2]
def where(dll):
    for d in (pd,s32):
        for f in os.listdir(d):
            if f.lower()==dll.lower(): return os.path.join(d,f)
    return None
def dump(f):
    return subprocess.run(['x86_64-w64-mingw32-objdump','-p',f],capture_output=True,text=True).stdout
cache={}
def exports(f):
    if f not in cache:
        names=set(); ords=set(); base=0; on=False
        for l in dump(f).split('\n'):
            m=re.match(r'\[Ordinal/Name Pointer\] Table -- Ordinal Base (\d+)',l)
            if m: on=True; base=int(m.group(1)); continue
            if on:
                m=re.match(r'\s*\[\s*\d+\] \+base\[\s*(\d+)\]\s+[0-9a-f]+ (\S+)',l)
                if m: names.add(m.group(2)); ords.add(int(m.group(1))); continue
                if l.strip() and not l.strip().startswith('Ordinal'): on=False
        # (exports by ordinal only: the export address table's own lines)
        for l in dump(f).split('\n'):
            m=re.match(r'\s*\[\s*(\d+)\] \+base\[\s*(\d+)\]',l)
            if m: ords.add(int(m.group(2)))
        cache[f]=(names,ords)
    return cache[f]
bad=0
for f in sorted(os.listdir(pd)):
    if not f.lower().endswith(('.dll','.exe')): continue
    cur=None
    for l in dump(os.path.join(pd,f)).split('\n'):
        m=re.match(r'\s*DLL Name: (\S+)',l)
        if m:
            cur=m.group(1); t=where(cur)
            if not t and not cur.lower().startswith(('api-ms-','ext-ms-')): print(f'{f}: {cur} missing'); bad+=1
            tgt=t; continue
        if cur is None: continue
        m=re.match(r'\s*[0-9a-f]{8,}\s+(<none>|\d+)\s+[0-9a-f]{4}\s+(\S+)',l)
        if m and tgt:
            names,ords=exports(tgt)
            if m.group(2) not in names: print(f'{f}: {cur}!{m.group(2)} missing'); bad+=1
            continue
        m=re.match(r'\s*[0-9a-f]{8,}\s+(\d+)\s*$',l)
        if m and tgt and int(m.group(1)) not in exports(tgt)[1]:
            print(f'{f}: {cur}!#{m.group(1)} missing'); bad+=1
        if not l.strip(): cur=None
print('ros-imports-check:', 'PASS' if not bad else f'{bad} missing')
sys.exit(1 if bad else 0)
