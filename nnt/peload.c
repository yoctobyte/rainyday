/* peload: the loader of NT programs (RULSW, ticket 0083; M1). The kernel
   runs it for a file starting with "MZ", as a script's interpreter
   (/usr/lib/nnt/peload FILE ARGS...). It maps the PE32+ image (at its
   image base, else elsewhere with its relocations applied), builds a
   TEB, a PEB and a stack, points gs at the TEB, enters NT mode
   (prctl PR_RULSW_ENTER: from then on every system call goes to NNT),
   and jumps to the entry with the PEB in rcx, as NT starts a process.
   If the entry returns, its eax is the exit status (NtTerminateProcess).

   M1: no imports yet (M2 maps ntdll and lets its loader do them). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <asm/prctl.h>
#include <sys/syscall.h>
#include <rainyday/rulsw.h>

#define STACK_SIZE (1u << 20)

static const char *me = "peload";

static int fail(const char *what)
{
    fprintf(stderr, "%s: %s\n", me, what);
    return 127;
}

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t u32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t u64(const uint8_t *p) { return u32(p) | (uint64_t)u32(p + 4) << 32; }

/* the entry's return lands here: eax is the exit status */
__asm__(".text\n.globl pe_returned\npe_returned:\n"
        "  mov %eax, %edx\n  mov $-1, %r10\n  mov $266, %eax\n"     /* NtTerminateProcess(-1, eax) */
        "  sub $0x28, %rsp\n  syscall\n1: jmp 1b\n");
/* pe_jump(entry, rsp, peb): no system call after the prctl until the program's own */
__asm__(".text\n.globl pe_jump\npe_jump:\n"
        "  mov %rsi, %rsp\n  mov %rdx, %rcx\n  lea pe_returned(%rip), %rax\n  mov %rax, (%rsp)\n"
        "  xor %ebp, %ebp\n  jmp *%rdi\n");
extern void pe_jump(uint64_t entry, uint64_t rsp, uint64_t peb) __attribute__((noreturn));

int main(int argc, char **argv)
{
    if (argc < 2)
        return fail("usage: peload FILE.exe [ARGS...]");
    me = argv[1];
    int fd = open(argv[1], O_RDONLY);
    if (fd < 0)
        return fail(strerror(errno));
    uint8_t hdr[4096];
    ssize_t n = pread(fd, hdr, sizeof hdr, 0);
    if (n < 0x40 || hdr[0] != 'M' || hdr[1] != 'Z')
        return fail("not an MZ file");
    uint32_t pe = u32(hdr + 0x3C);
    if (pe + 24 + 240 > (uint32_t)n || memcmp(hdr + pe, "PE\0\0", 4))
        return fail("not a PE file (a DOS program?)");
    const uint8_t *fh = hdr + pe + 4, *oh = fh + 20;
    if (u16(fh) != 0x8664)
        return fail("not x86-64 (32-bit PE: not yet)");
    if (u16(oh) != 0x20B)
        return fail("not PE32+");
    uint16_t nsec = u16(fh + 2), ohsize = u16(fh + 16);
    uint32_t entry = u32(oh + 16), size = u32(oh + 56), hsize = u32(oh + 60);
    uint64_t want = u64(oh + 24);
    uint32_t ndir = u32(oh + 108);
    const uint8_t *dir = oh + 112;
    const uint8_t *sec = oh + ohsize;
    if (sec + 40 * nsec > hdr + n || hsize > size)
        return fail("headers beyond the first 4 KiB");

    /* the image: at its base if free, else anywhere (then relocated) */
    uint8_t *base = getenv("PELOAD_RELOCATE") ? MAP_FAILED       /* (the tests: the relocations' path) */
        : mmap((void *)want, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (base == MAP_FAILED)
        base = mmap(0, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED)
        return fail("no room for the image");
    memcpy(base, hdr, hsize < (uint32_t)n ? hsize : (uint32_t)n);
    for (int i = 0; i < nsec; i++) {
        const uint8_t *s = sec + 40 * i;
        uint32_t va = u32(s + 12), rawsize = u32(s + 16), raw = u32(s + 20), vsize = u32(s + 8);
        uint32_t take = rawsize < vsize || !vsize ? rawsize : vsize;
        if ((uint64_t)va + take > size)
            return fail("a section beyond the image");
        if (take && pread(fd, base + va, take, raw) != (ssize_t)take)
            return fail("short read of a section");
    }
    close(fd);

    /* relocations (directory 5): the difference added where they say */
    int64_t delta = (int64_t)((uint64_t)base - want);
    if (delta && ndir > 5) {
        uint32_t rva = u32(dir + 40), rsz = u32(dir + 44);
        if (!rsz)
            return fail("not at its base and no relocations");
        for (uint32_t off = 0; off + 8 <= rsz;) {
            uint8_t *blk = base + rva + off;
            uint32_t page = u32(blk), bsz = u32(blk + 4);
            if (bsz < 8)
                break;
            for (uint32_t k = 8; k + 2 <= bsz; k += 2) {
                uint16_t e = u16(blk + k);
                if (e >> 12 == 10) {            /* IMAGE_REL_BASED_DIR64 */
                    uint64_t *p = (uint64_t *)(base + page + (e & 0xFFF));
                    *p += (uint64_t)delta;
                } else if (e >> 12 != 0) {
                    return fail("a relocation type not handled");
                }
            }
            off += bsz;
        }
    }

    /* imports (directory 1): M2's (ntdll's loader) */
    if (ndir > 1 && u32(dir + 12) && u32(base + u32(dir + 8) + 12))
        return fail("imports DLLs: not yet (RULSW M2)");

    /* sections' protections */
    for (int i = 0; i < nsec; i++) {
        const uint8_t *s = sec + 40 * i;
        uint32_t va = u32(s + 12), vsize = u32(s + 8), ch = u32(s + 36);
        int prot = (ch & 0x40000000 ? PROT_READ : 0) | (ch & 0x80000000 ? PROT_WRITE : 0) |
                   (ch & 0x20000000 ? PROT_EXEC : 0);
        uint64_t lo = va & ~0xFFFull, hi = ((uint64_t)va + vsize + 0xFFF) & ~0xFFFull;
        if (vsize && mprotect(base + lo, hi - lo, prot) < 0)
            return fail("mprotect of a section");
    }
    mprotect(base, 0x1000, PROT_READ);

    /* TEB, PEB, stack */
    uint8_t *teb = mmap(0, 0x2000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint8_t *peb = mmap(0, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint8_t *stk = mmap(0, STACK_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (teb == MAP_FAILED || peb == MAP_FAILED || stk == MAP_FAILED)
        return fail("no memory for TEB, PEB, stack");
    uint64_t top = (uint64_t)stk + STACK_SIZE;
    *(uint64_t *)(teb + 0x08) = top;                    /* NtTib.StackBase */
    *(uint64_t *)(teb + 0x10) = (uint64_t)stk;          /* NtTib.StackLimit */
    *(uint64_t *)(teb + 0x30) = (uint64_t)teb;          /* NtTib.Self */
    *(uint64_t *)(teb + 0x40) = (uint64_t)getpid();     /* ClientId.UniqueProcess */
    *(uint64_t *)(teb + 0x48) = (uint64_t)gettid();     /* ClientId.UniqueThread */
    *(uint64_t *)(teb + 0x60) = (uint64_t)peb;          /* ProcessEnvironmentBlock */
    *(uint64_t *)(peb + 0x10) = (uint64_t)base;         /* ImageBaseAddress */
    if (syscall(SYS_arch_prctl, ARCH_SET_GS, (unsigned long)teb) < 0)
        return fail("arch_prctl(ARCH_SET_GS)");
    fflush(0);
    if (prctl(PR_RULSW_ENTER, 0, 0, 0, 0) < 0)
        return fail(errno == ENXIO ? "no NNT running (/dev/rulsw)" : strerror(errno));
    /* (the entry sees what a call leaves: rsp+8 16-aligned, 32 bytes of home space above) */
    pe_jump((uint64_t)base + entry, top - 0x28, (uint64_t)peb);
}
