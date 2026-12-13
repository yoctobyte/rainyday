#!/usr/bin/env python3
# seh-scopes.py DLL: __C_specific_handler's real scope tables (.pdata -> UNWIND_INFO -> Count, {Begin, End, Handler,
# Target}): functions, scopes, and empty or inverted ones. For any compiler's DLL (ticket 0139: clang-cl, MSVC, gcc).
import struct,sys,subprocess,re
d=open(sys.argv[1],'rb').read()
u16=lambda o:struct.unpack_from('<H',d,o)[0]; u32=lambda o:struct.unpack_from('<I',d,o)[0]
pe=u32(0x3C); nsec,opt=u16(pe+6),u16(pe+20); oh=pe+24
base=struct.unpack_from('<Q',d,oh+24)[0]
secs=[(u32(s+12),max(u32(s+8),u32(s+16)),u32(s+20)) for s in (oh+opt+40*i for i in range(nsec))]
def off(r):
    for va,sz,raw in secs:
        if va<=r<va+sz: return raw+r-va
prva,psz=u32(oh+112+3*8),u32(oh+112+3*8+4)
erva=u32(oh+112); eo=off(erva)
nn,fa,na,oa=u32(eo+24),u32(eo+28),u32(eo+32),u32(eo+36)
csh=None
for k in range(nn):
    no=off(u32(off(na)+4*k)); nm=d[no:d.index(b'\0',no)]
    if nm==b'__C_specific_handler': csh=u32(off(fa)+4*u16(off(oa)+2*k))
esz=u32(oh+112+4)
if csh is not None and erva<=csh<erva+esz: csh=None   # (a forwarder, kernel32's and msvcrt's to ntdll: imported)
if csh is None:   # (imported: the handler is a local thunk, jmp [IAT slot]; the slot is __C_specific_handler's)
    slots=set(); irva=u32(oh+112+8)
    io=off(irva) if irva else None
    while io is not None and u32(io+12):
        t=u32(io) or u32(io+16); ia=u32(io+16); j=0
        while True:
            v=struct.unpack_from('<Q',d,off(t)+8*j)[0]
            if not v: break
            if not v>>63:
                no=off((v&0x7fffffff)+2)
                if d[no:d.index(b'\0',no)]==b'__C_specific_handler': slots.add(ia+8*j)
            j+=1
        io+=20
    seen0=set()
    for i in range(psz//12):
        b,e,ui=struct.unpack_from('<III',d,off(prva)+12*i)
        if ui in seen0: continue
        seen0.add(ui); o=off(ui); fl=d[o]>>3; nc=d[o+2]
        if not fl&3 or fl&4: continue
        hr=u32(o+4+2*((nc+1)&~1)); ho=off(hr)
        if ho is not None and d[ho:ho+2]==b'\xff\x25' and hr+6+struct.unpack_from('<i',d,ho+2)[0] in slots:
            csh=hr; break
fn=sc=bad=0; seen=set()
for i in range(psz//12):
    b,e,ui=struct.unpack_from('<III',d,off(prva)+12*i)
    if ui in seen: continue
    seen.add(ui)
    o=off(ui); fl=d[o]>>3; nc=d[o+2]
    if not fl&3 or fl&4: continue
    h=o+4+2*((nc+1)&~1); hr=u32(h)
    if hr!=csh: continue
    fn+=1; n=u32(h+4)
    for k in range(n):
        sb,se,sh,st=struct.unpack_from('<IIII',d,h+8+16*k)
        sc+=1
        if se-sb<=1: bad+=1
print(sys.argv[1].split('/')[-1],'__C_specific_handler',hex(csh) if csh else None,'functions',fn,'scopes',sc,'empty/inverted',bad)
