#!/usr/bin/env python3
"""A minimal Win16 (NE) program, written byte by byte (0218: tools/win16-check.sh; no 16-bit toolchain needed): one code and one data segment (the automatic one,
its stack and heap after the strings), no imports. It creates OUT.TXT, writes "WIN16_OK" there with DOS's INT 21h
calls (Win16 programs may make them: the 16-bit kernel answers) and exits with INT 21h's 4Ch."""
import struct, sys

ALIGN = 4                                   # (segments at 16-byte units in the file)
data = b"OUT.TXT\0WIN16_OK"
fname, msg, mlen = 0, 8, 8
code = bytes([
    0xB4, 0x3C, 0x31, 0xC9, 0xBA]) + struct.pack('<H', fname) + bytes([0xCD, 0x21,   # mov ah,3Ch; xor cx,cx; mov dx,fname; int 21h
    0x72, 0x00,                                                                        # jc fail (below)
    0x89, 0xC3, 0xB4, 0x40, 0xB9]) + struct.pack('<H', mlen) + bytes([0xBA]) + struct.pack('<H', msg) + bytes([
    0xCD, 0x21,                                                                        # mov bx,ax; mov ah,40h; mov cx,len; mov dx,msg; int 21h
    0xB4, 0x3E, 0xCD, 0x21,                                                            # mov ah,3Eh; int 21h
    0xB8, 0x00, 0x4C, 0xCD, 0x21,                                                      # mov ax,4C00h; int 21h
    0xB8, 0x01, 0x4C, 0xCD, 0x21])                                                     # fail: mov ax,4C01h; int 21h
code = bytearray(code)
assert code[9] == 0x72
code[10] = len(code) - 5 - 11              # (fail: the last 5 bytes; from after the jc)
code = bytes(code)
mz = bytearray(0x40)
mz[0:2] = b'MZ'
struct.pack_into('<HHHHHHHHHH', mz, 2, 0x40 % 512, 1, 0, 4, 0, 0xFFFF, 0, 0xB8, 0, 0)   # (a DOS header only)
struct.pack_into('<H', mz, 0x18, 0x40)                                                 # e_lfarlc: a new header
struct.pack_into('<I', mz, 0x3C, 0x40)                                                 # e_lfanew
ne_at = 0x40
seg_tab = 0x40                              # (offsets from the NE header)
res_tab = seg_tab + 2 * 8
resname = bytes([7]) + b'DOSOK16' + struct.pack('<H', 0) + b'\0'
mod_tab = res_tab + len(resname)            # (no module references)
imp_tab = mod_tab
impnames = b'\0'
ent_tab = imp_tab + len(impnames)
entries = b'\0\0'
nonres_rel = ent_tab + len(entries)
nonres = bytes([5]) + b'win16' + struct.pack('<H', 0) + b'\0'
end = nonres_rel + len(nonres)
code_at = (ne_at + end + 15) // 16 * 16
data_at = (code_at + len(code) + 15) // 16 * 16
ne = bytearray(0x40)
struct.pack_into('<2sBBHHI', ne, 0, b'NE', 5, 1, ent_tab, len(entries), 0)
struct.pack_into('<HH', ne, 0x0C, 0x0302, 2)      # flags: one data segment per instance, a Windows program; autodata 2
struct.pack_into('<HH', ne, 0x10, 0x400, 0x1000)  # heap, stack
struct.pack_into('<HH', ne, 0x14, 0, 1)           # CS:IP: segment 1, 0
struct.pack_into('<HH', ne, 0x18, 0, 2)           # SS:SP: segment 2 (SP 0: at the stack's end, the loader's)
struct.pack_into('<HHH', ne, 0x1C, 2, 0, len(nonres))
struct.pack_into('<HHHHHI', ne, 0x22, seg_tab, res_tab, res_tab, mod_tab, imp_tab, ne_at + nonres_rel)
struct.pack_into('<HHHB', ne, 0x30, 0, ALIGN, 0, 2)  # no movable entries, alignment 2^4, no resources, Windows
struct.pack_into('<H', ne, 0x3E, 0x030A)          # Windows 3.10
segs = struct.pack('<HHHH', code_at >> ALIGN, len(code), 0x0040, len(code)) + \
       struct.pack('<HHHH', data_at >> ALIGN, len(data), 0x0041, len(data))   # (code preload; data preload)
out = bytearray(mz) + ne + segs + resname + impnames + entries + nonres
out += b'\0' * (code_at - len(out)) + code
out += b'\0' * (data_at - len(out)) + data
open(sys.argv[1], 'wb').write(out)
print(len(out), "bytes")
