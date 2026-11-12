# Make a pxx static ET_EXEC loadable by musl's ld.so: append one page holding a
# new program header table plus a minimal dynamic section (DT_HASH with one
# bucket, a null symbol, an empty string table). Original segments untouched.
import struct, sys
src, dst = sys.argv[1], sys.argv[2]
PAGE = 0x1000
b = bytearray(open(src, 'rb').read())
phoff, = struct.unpack_from('<Q', b, 32); phnum, = struct.unpack_from('<H', b, 56)
phs = [struct.unpack_from('<IIQQQQQQ', b, phoff + 56*i) for i in range(phnum)]
loads = [p for p in phs if p[0] == 1]
top = max(p[3] + p[6] for p in loads)
off = (len(b) + PAGE - 1) & ~(PAGE - 1)
va = (top + 0x10*PAGE) & ~(PAGE - 1)          # well above bss
b += bytes(off - len(b))
nph = len(loads) + 3                           # + LOAD(page) + DYNAMIC + GNU_STACK
p_ph = 0; p_dyn = 56*nph; p_hash = p_dyn + 16*4; p_sym = p_hash + 16; p_str = p_sym + 24
page = bytearray(PAGE)
dyn = [(4, va + p_hash), (6, va + p_sym), (5, va + p_str), (0, 0)]   # HASH SYMTAB STRTAB NULL
for i, (t, v) in enumerate(dyn): struct.pack_into('<qQ', page, p_dyn + 16*i, t, v)
struct.pack_into('<IIII', page, p_hash, 1, 1, 0, 0)                  # nbucket nchain bucket chain
new = list(loads) + [
    (1, 4, off, va, va, PAGE, PAGE, PAGE),
    (2, 6, off + p_dyn, va + p_dyn, va + p_dyn, 64, 64, 8),
    (0x6474e551, 6, 0, 0, 0, 0, 0, 16)]
for i, p in enumerate(new): struct.pack_into('<IIQQQQQQ', page, p_ph + 56*i, *p)
b += page
struct.pack_into('<Q', b, 32, off); struct.pack_into('<H', b, 56, nph)
open(dst, 'wb').write(b)
