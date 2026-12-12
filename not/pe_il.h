/* IL-only .NET images: an AnyCPU program or assembly is a PE32 file (an i386 stub, IL inside). 64-bit Windows maps
   such an image as PE32+ and starts it in mscoree; NOT does the same (ticket 0119), in peload (a program) and in
   its image sections (nt_file.c).
   pe_il64(hdr, n, fd, page): hdr (the file's first n bytes, n >= SizeOfHeaders) made PE32+ in place: the optional
   header widened by 16 bytes (the section table moved behind it), the machine x86-64, the i386 imports dropped.
   A program (not a DLL) gets one page more at the image's end, at *page_rva (page: its 4096 bytes to put there,
   read-only and executable): an import of mscoree.dll!_CorExeMain and its entry, a jmp through that import, so
   ReactOS's loader (which leaves .NET to the program's stub) loads mscoree and the program starts in it. A DLL's
   entry is dropped (its stub is i386 code; Mono loads assemblies itself).
   Returns 1: converted; 0: not an IL-only PE32 image (untouched); -1: one that cannot run as 64-bit (32BITREQUIRED,
   or no room in its headers). */
#ifndef PE_IL_H
#define PE_IL_H
#include <stdint.h>
#include <string.h>
#include <unistd.h>

static inline uint32_t il_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline void il_w32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void il_w64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

static inline int pe_il64x(uint8_t *h, size_t n, int fd, uint8_t *page, uint32_t *page_rva, const char *runtime);

static inline int pe_il64(uint8_t *h, size_t n, int fd, uint8_t *page, uint32_t *page_rva)
{
    return pe_il64x(h, n, fd, page, page_rva, 0);
}

/* runtime (a program's; 0: none): the Windows path of the runtime DLL mscoree will load (wine-mono's libmono),
   imported too, so it loads with the program: ReactOS's loader gives static TLS (libmono's .tls) only to the DLLs
   there at the start, not to one LoadLibrary loads later (Vista's does) */
static inline int pe_il64x(uint8_t *h, size_t n, int fd, uint8_t *page, uint32_t *page_rva, const char *runtime)
{
    if (n < 0x40 || h[0] != 'M' || h[1] != 'Z')
        return 0;
    uint32_t pe = il_u32(h + 0x3C);
    if ((uint64_t)pe + 24 + 96 > n || memcmp(h + pe, "PE\0\0", 4))
        return 0;
    uint8_t *fh = h + pe + 4, *oh = fh + 20;
    if ((fh[0] | fh[1] << 8) != 0x14C || (oh[0] | oh[1] << 8) != 0x10B)
        return 0;
    uint32_t nsec = fh[2] | fh[3] << 8, ohsize = fh[16] | fh[17] << 8, ndir = il_u32(oh + 92);
    if (ndir > 16 || ohsize < 96 + ndir * 8 || ndir <= 14 || !il_u32(oh + 96 + 14 * 8))
        return 0;                                       /* (no COR header: a native i386 program) */
    uint8_t *sec = oh + ohsize;
    uint32_t hsize = il_u32(oh + 60);
    if ((uint64_t)(sec - h) + 40 * nsec + 16 > (hsize < n ? hsize : n))
        return -1;
    /* the COR header's flags: in a section, so from the file */
    uint32_t cor = il_u32(oh + 96 + 14 * 8), flags = 0, found = 0;
    for (uint32_t i = 0; i < nsec; i++) {
        const uint8_t *s = sec + 40 * i;
        uint32_t va = il_u32(s + 12), vs = il_u32(s + 8), raw = il_u32(s + 20), rs = il_u32(s + 16);
        if (cor >= va && cor + 20 <= va + (vs > rs ? vs : rs)) {
            found = pread(fd, &flags, 4, raw + cor - va + 16) == 4;
            break;
        }
    }
    if (!found || !(flags & 1))                         /* COMIMAGE_FLAGS_ILONLY */
        return found ? -1 : 0;
    if ((flags & 2) && !(flags & 0x20000))              /* 32BITREQUIRED, not only 32BITPREFERRED */
        return -1;
    int dll = (fh[18] | fh[19] << 8) & 0x2000;
    /* the PE32+ optional header */
    uint8_t o[240] = { 0 };
    memcpy(o, oh, 24);
    o[0] = 0x0B, o[1] = 0x02;
    il_w64(o + 24, il_u32(oh + 28));                    /* ImageBase */
    memcpy(o + 32, oh + 32, 40);                        /* alignments .. DllCharacteristics */
    for (int i = 0; i < 4; i++)                         /* stack and heap reserve and commit */
        il_w64(o + 72 + 8 * i, il_u32(oh + 72 + 4 * i));
    il_w32(o + 104, il_u32(oh + 88));                   /* LoaderFlags */
    il_w32(o + 108, ndir);
    memcpy(o + 112, oh + 96, ndir * 8);
    uint8_t *d = o + 112;
    memset(d + 1 * 8, 0, 8);                            /* the imports: i386 thunks */
    memset(d + 11 * 8, 0, 8);
    memset(d + 12 * 8, 0, 8);
    if (ndir > 13)
        memset(d + 13 * 8, 0, 8);
    il_w32(o + 16, 0);                                  /* the entry: the i386 stub */
    if (!dll && page && page_rva) {
        uint32_t size = il_u32(oh + 56), rva = (size + 0xFFF) & ~0xFFFu;
        memset(page, 0, 4096);
        il_w32(page + 0x00, rva + 0x40);                /* the descriptor: its names, mscoree.dll, its IAT */
        il_w32(page + 0x0C, rva + 0x80);
        il_w32(page + 0x10, rva + 0x60);
        il_w64(page + 0x40, rva + 0x90);
        il_w64(page + 0x60, rva + 0x90);
        memcpy(page + 0x80, "mscoree.dll", 12);
        memcpy(page + 0x92, "_CorExeMain", 12);
        page[0xB0] = 0xFF, page[0xB1] = 0x25;           /* jmp [rip + IAT] */
        il_w32(page + 0xB2, (rva + 0x60) - (rva + 0xB6));
        if (runtime && strlen(runtime) < 0x400) {      /* the second descriptor: the runtime, by its path */
            il_w32(page + 0x14, rva + 0xC0);
            il_w32(page + 0x14 + 12, rva + 0x100);
            il_w32(page + 0x14 + 16, rva + 0xD0);
            il_w64(page + 0xC0, rva + 0xE0);
            il_w64(page + 0xD0, rva + 0xE0);
            memcpy(page + 0xE2, "mono_jit_init_version", 22);
            memcpy(page + 0x100, runtime, strlen(runtime) + 1);
        }
        il_w32(d + 1 * 8, rva), il_w32(d + 1 * 8 + 4, runtime ? 60 : 40);
        il_w32(d + 12 * 8, rva + 0x60), il_w32(d + 12 * 8 + 4, runtime ? 0x80 : 16);  /* (both IATs: 0x60, 0xD0) */
        il_w32(o + 16, rva + 0xB0);
        il_w32(o + 56, rva + 0x1000);                   /* SizeOfImage */
        *page_rva = rva;
    } else if (page_rva)
        *page_rva = 0;
    memmove(sec + 16, sec, 40 * nsec);
    memcpy(oh, o, 112 + ndir * 8);
    ohsize += 16;
    fh[16] = (uint8_t)ohsize, fh[17] = (uint8_t)(ohsize >> 8);
    fh[0] = 0x64, fh[1] = 0x86;                         /* x86-64 */
    uint16_t ch = (uint16_t)((fh[18] | fh[19] << 8) & ~0x100) | 0x20;   /* not 32BIT_MACHINE; large addresses */
    fh[18] = (uint8_t)ch, fh[19] = (uint8_t)(ch >> 8);
    return 1;
}
#endif
