/* peload: the loader of NT programs (RULSW, ticket 0083). The kernel runs
   it for a file starting with "MZ", as a script's interpreter
   (/usr/lib/not/peload FILE ARGS...).

   It does what NT's kernel does when it creates a process: maps the
   PE32+ image (at its base, else elsewhere, relocated), and for a
   program that imports DLLs also ReactOS's ntdll, the shared user data
   page (0x7FFE0000), the code page tables (NLS), the PEB with the
   process parameters (Windows paths, command line, environment, the
   standard handles), the TEB and a stack; gs points at the TEB. Then it
   enters NT mode (prctl PR_RULSW_ENTER: from then on every system call
   goes to NOT) and starts the program as NT does: ntdll's
   LdrInitializeThunk (its loader: the imports, the heap, DLL init), then
   the entry. A program without imports (M1's test) gets its entry
   directly, the PEB in rcx. The entry's return: NtTerminateProcess.

   Files: NOT_ROOT (default /usr/lib/not); drive C: is NOT_ROOT/c, with
   ReactOS's DLLs in c/ReactOS/system32; drive Z: is /.

   Offsets: ReactOS's sdk/include/ndk (peb_teb.h, ketypes.h, rtltypes.h):
   the x64 layouts of Windows Server 2003, which ReactOS keeps. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include "pe_il.h"
#include "impfix.h"
#include <asm/prctl.h>
#include <rainyday/rulsw.h>

extern char **environ;
static const char *me = "peload";
static const char *root = "/usr/lib/not";

static void die(const char *what, const char *detail)
{
    fprintf(stderr, "%s: %s%s%s\n", me, what, detail ? ": " : "", detail ? detail : "");
    exit(127);
}

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t u32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t u64(const uint8_t *p) { return u32(p) | (uint64_t)u32(p + 4) << 32; }
#define W8(b, off, v)  (*(uint8_t *)((uint8_t *)(b) + (off)) = (uint8_t)(v))
#define W16(b, off, v) (*(uint16_t *)((uint8_t *)(b) + (off)) = (uint16_t)(v))
#define W32(b, off, v) (*(uint32_t *)((uint8_t *)(b) + (off)) = (uint32_t)(v))
#define W64(b, off, v) (*(uint64_t *)((uint8_t *)(b) + (off)) = (uint64_t)(v))

/* ---- images ---- */

static int wow;                         /* a 32-bit program (WoW64, 0200): what peload maps is below 4 GiB */

/* mmap, below 4 GiB for a WoW64 process (lo: always): MAP_32BIT first, else the first free place from 256 MiB up
   (MAP_FIXED_NOREPLACE; a file's mapping may not take MAP_32BIT) */
static void *map_low(size_t size, int prot, int flags, int fd, int lo)
{
    if (!wow && !lo)
        return mmap(0, size, prot, flags, fd, 0);
    void *p = mmap(0, size, prot, flags | MAP_32BIT, fd, 0);
    if (p != MAP_FAILED && (uint64_t)p + size <= 0x7FFE0000)   /* (below SharedUserData: 32-bit Windows' top) */
        return p;
    if (p != MAP_FAILED)
        munmap(p, size);
    static uint64_t at = 0x10000000;
    for (; at + size <= 0x7FFE0000; at += 0x100000) {
        p = mmap((void *)at, size, prot, flags | MAP_FIXED_NOREPLACE, fd, 0);
        if (p == (void *)at) {
            at = (at + size + 0xFFFFF) & ~0xFFFFFull;
            return p;
        }
        if (p != MAP_FAILED)
            munmap(p, size);
    }
    return MAP_FAILED;
}

struct image {
    uint8_t *base;
    int is32;                           /* PE32 (i386) */
    uint32_t size, entry, ndir;
    uint16_t subsystem, submajor, subminor;
    uint64_t stack_reserve;
    const uint8_t *dir;                 /* the data directories, in the mapped headers */
};

static void map_image(const char *path, struct image *im, int relocate_anyway)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        die(path, strerror(errno));
    uint8_t hdr[4096], ilpage[4096];
    ssize_t n = pread(fd, hdr, sizeof hdr, 0);
    if (n < 0x40 || hdr[0] != 'M' || hdr[1] != 'Z')
        die(path, "not an MZ file");
    uint32_t ilrva = 0;
    char mono[PATH_MAX];                /* (wine-mono where ReactOS's mscoree looks first: its libmono loaded with it) */
    snprintf(mono, sizeof mono, "%s/c/ReactOS/mono/mono-2.0/bin/libmono-2.0-x86_64.dll", root);
    int il = pe_il64x(hdr, (size_t)n, fd, ilpage, &ilrva,      /* (a .NET program: as PE32+, started in mscoree) */
                      access(mono, R_OK) ? 0 : "C:\\ReactOS\\mono\\mono-2.0\\bin\\libmono-2.0-x86_64.dll");
    if (il < 0)
        die(path, "a 32-bit-only .NET program");
    static struct impfix fix;           /* (imports ReactOS's DLL lacks: from its _vista sibling or notext.dll) */
    int fixed = 0;
    uint32_t pe0 = u32(hdr + 0x3C);
    int is32 = pe0 + 26 <= (uint32_t)n && u16(hdr + pe0 + 4) == 0x14C;
    if (!il) {
        char sys32[PATH_MAX];
        snprintf(sys32, sizeof sys32, "%s/c/ReactOS/%s", root, is32 ? "syswow64" : "system32");
        fixed = imp_fix(fd, hdr, (size_t)n, sys32, &fix);
    }
    uint32_t pe = u32(hdr + 0x3C);
    if (pe + 24 + 240 > (uint32_t)n || memcmp(hdr + pe, "PE\0\0", 4))
        die(path, "not a PE file (a DOS program?)");
    const uint8_t *fh = hdr + pe + 4, *oh = fh + 20;
    if (u16(fh) != 0x8664 && !is32)
        die(path, "neither x86-64 nor i386");
    if (u16(oh) != (is32 ? 0x10B : 0x20B))
        die(path, is32 ? "not PE32" : "not PE32+");
    uint16_t nsec = u16(fh + 2), ohsize = u16(fh + 16);
    uint32_t size = u32(oh + 56), hsize = u32(oh + 60);
    uint64_t want = is32 ? u32(oh + 28) : u64(oh + 24);
    const uint8_t *sec = oh + ohsize;
    if (sec + 40 * nsec > hdr + n || hsize > size)
        die(path, "headers beyond the first 4 KiB");
    uint8_t *base = relocate_anyway ? MAP_FAILED
        : mmap((void *)want, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (base == MAP_FAILED)
        base = map_low(size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, is32);
    if (base == MAP_FAILED)
        die(path, "no room for the image");
    memcpy(base, hdr, hsize < (uint32_t)n ? hsize : (uint32_t)n);
    for (int i = 0; i < nsec; i++) {
        const uint8_t *s = sec + 40 * i;
        uint32_t va = u32(s + 12), rawsize = u32(s + 16), raw = u32(s + 20), vsize = u32(s + 8);
        uint32_t take = rawsize < vsize || !vsize ? rawsize : vsize;
        if ((uint64_t)va + take > size)
            die(path, "a section beyond the image");
        if (take && pread(fd, base + va, take, raw) != (ssize_t)take)
            die(path, "short read of a section");
    }
    close(fd);
    if (il > 0 && ilrva)
        memcpy(base + ilrva, ilpage, sizeof ilpage);
    if (fixed) {
        memcpy(base + fix.rva, fix.page, sizeof fix.page);
        for (int i = 0; i < fix.n; i++)
            memcpy(base + fix.patch[i].rva, &fix.patch[i].v, (size_t)fix.w);
    }
    const uint8_t *moh = base + (oh - hdr);
    im->base = base;
    im->is32 = is32;
    im->size = size;
    im->entry = u32(moh + 16);
    im->subsystem = u16(moh + 68);
    im->submajor = u16(moh + 48);
    im->subminor = u16(moh + 50);
    im->stack_reserve = is32 ? u32(moh + 72) : u64(moh + 72);      /* (PE32: the four sizes are 32-bit) */
    im->ndir = u32(moh + (is32 ? 92 : 108));
    im->dir = moh + (is32 ? 96 : 112);
    /* relocations (directory 5): the difference added where they say */
    int64_t delta = (int64_t)((uint64_t)base - want);
    if (delta && im->ndir > 5) {
        uint32_t rva = u32(im->dir + 40), rsz = u32(im->dir + 44);
        if (!rsz)
            die(path, "not at its base and no relocations");
        for (uint32_t off = 0; off + 8 <= rsz;) {
            uint8_t *blk = base + rva + off;
            uint32_t page = u32(blk), bsz = u32(blk + 4);
            if (bsz < 8)
                break;
            for (uint32_t k = 8; k + 2 <= bsz; k += 2) {
                uint16_t e = u16(blk + k);
                if (e >> 12 == 10)          /* IMAGE_REL_BASED_DIR64 */
                    *(uint64_t *)(base + page + (e & 0xFFF)) += (uint64_t)delta;
                else if (e >> 12 == 3 && is32)     /* IMAGE_REL_BASED_HIGHLOW */
                    *(uint32_t *)(base + page + (e & 0xFFF)) += (uint32_t)delta;
                else if (e >> 12 == 3 && il > 0)   /* HIGHLOW: a .NET program's i386 stub (not run) */
                    continue;
                else if (e >> 12 != 0)
                    die(path, "a relocation type not handled");
            }
            off += bsz;
        }
        if (is32)
            W32(base, (oh - hdr) + 28, (uint64_t)base);
        else
            W64(base, (oh - hdr) + 24, (uint64_t)base);     /* (the headers say where it is now) */
    }
    /* sections' protections */
    for (int i = 0; i < nsec; i++) {
        const uint8_t *s = sec + 40 * i;
        uint32_t va = u32(s + 12), vsize = u32(s + 8), ch = u32(s + 36);
        int prot = (ch & 0x40000000 ? PROT_READ : 0) | (ch & 0x80000000 ? PROT_WRITE : 0) |
                   (ch & 0x20000000 ? PROT_EXEC : 0);
        uint64_t lo = va & ~0xFFFull, hi = ((uint64_t)va + vsize + 0xFFF) & ~0xFFFull;
        if (vsize && mprotect(base + lo, hi - lo, prot) < 0)
            die(path, "mprotect of a section");
    }
    if (fixed && mprotect(base + fix.rva, IMF_PAGE, PROT_READ) < 0)
        die(path, "mprotect of the imports' page");
    if (il > 0 && ilrva && mprotect(base + ilrva, 0x1000, PROT_READ | PROT_EXEC) < 0)
        die(path, "mprotect of the .NET start");
    mprotect(base, 0x1000, PROT_READ);
}

static int has_imports(const struct image *im)
{
    return im->ndir > 1 && u32(im->dir + 12) && u32(im->base + u32(im->dir + 8) + 12);
}

static uint64_t export(const struct image *im, const char *name)
{
    if (im->ndir < 1 || !u32(im->dir + 4))
        return 0;
    const uint8_t *ed = im->base + u32(im->dir);
    uint32_t nn = u32(ed + 24), funcs = u32(ed + 28), names = u32(ed + 32), ords = u32(ed + 36);
    for (uint32_t i = 0; i < nn; i++)
        if (!strcmp((const char *)im->base + u32(im->base + names + 4 * i), name))
            return (uint64_t)im->base + u32(im->base + funcs + 4 * u16(im->base + ords + 2 * i));
    return 0;
}

/* ---- Windows strings and paths ---- */

static uint8_t *pool, *pool_at, *pool_end;      /* the process parameters' block */

static uint16_t *wstr_at(const char *s, uint32_t *bytes, int align)  /* UTF-8 -> UTF-16 in the pool, 0-ended */
{
    uint16_t *w = (uint16_t *)pool_at, *o = w;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        uint32_t c = *p++;
        if (c >= 0xC0 && (*p & 0xC0) == 0x80) {
            int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
            c &= 0x3F >> more;
            while (more-- && (*p & 0xC0) == 0x80)
                c = c << 6 | (*p++ & 0x3F);
        }
        if ((uint8_t *)(o + 3) > pool_end)
            die("process parameters", "too big");
        if (c >= 0x10000) {
            c -= 0x10000;
            *o++ = (uint16_t)(0xD800 | c >> 10);
            *o++ = (uint16_t)(0xDC00 | (c & 0x3FF));
        } else {
            *o++ = (uint16_t)c;
        }
    }
    *o++ = 0;
    if (bytes)
        *bytes = (uint32_t)((uint8_t *)(o - 1) - (uint8_t *)w);
    pool_at = align ? (uint8_t *)(((uint64_t)o + 7) & ~7ull) : (uint8_t *)o;
    return w;
}

static uint16_t *wstr(const char *s, uint32_t *bytes)
{
    return wstr_at(s, bytes, 1);
}

/* a UNICODE_STRING (Length, MaximumLength, Buffer) at off of p */
static void ustr(uint8_t *p, uint32_t off, const char *s)
{
    uint32_t n;
    uint16_t *w = wstr(s, &n);
    W16(p, off, n);
    W16(p, off + 2, n + 2);
    W64(p, off + 8, (uint64_t)w);
}

/* a Linux path as Windows sees it: C: is NOT_ROOT/c, Z: is / */
static void win_path(const char *lin, char *out, size_t n, int dir)
{
    char c[PATH_MAX];
    snprintf(c, sizeof c, "%s/c", root);
    size_t cl = strlen(c);
    const char *rest = lin;
    char drive = 'Z';
    if (!strncmp(lin, c, cl) && (lin[cl] == '/' || !lin[cl])) {
        drive = 'C';
        rest = lin + cl;
    }
    snprintf(out, n, "%c:%s%s", drive, *rest ? rest : "\\", dir && *rest ? "\\" : "");
    for (char *q = out; *q; q++)
        if (*q == '/')
            *q = '\\';
}

/* ---- start ---- */

/* The way into PE code and back, each stub on its own (pxx: asm names only
   its own labels and C globals; a call over the code that the entry
   returns into gives that code's address). pe_jump(entry, rsp, peb) (M1);
   pe_start(thunk, rsp, context, entry, ntdll) (M2): LdrInitializeThunk(0,
   ntdll's base, 0, context), as NT's thread start queues it (the base is
   SystemArgument1), returns into the code after its call, which calls the
   entry. The entry's return: NtTerminateProcess(-1, eax), eax the exit
   status. No system call after the prctl but the program's own. */
uint64_t pe_entry;
__asm__(".text\n"
        ".globl pe_jump\npe_jump:\n"
        "  call 2f\n"
        "  mov %eax, %edx\n  mov $-1, %r10\n  mov $266, %eax\n  sub $0x28, %rsp\n  syscall\n1: jmp 1b\n"
        "2:\n  pop %rax\n  mov %rsi, %rsp\n  mov %rdx, %rcx\n  mov %rax, (%rsp)\n"
        "  xor %ebp, %ebp\n  jmp *%rdi\n"
        ".globl pe_start\npe_start:\n"
        "  mov %rcx, pe_entry(%rip)\n"
        "  call 2f\n"
        "  jmp 3f\n"                   /* (pxx sizes a %rip-relative operand a byte short: none between a label and its use) */
        "2:\n  pop %rax\n  mov %rsi, %rsp\n  mov %rdx, %r9\n  mov %r8, %rdx\n"
        "  xor %ecx, %ecx\n  xor %r8d, %r8d\n  mov %rax, (%rsp)\n  xor %ebp, %ebp\n  jmp *%rdi\n"
        "3:\n  sub $0x20, %rsp\n  mov pe_entry(%rip), %rax\n  call *%rax\n  add $0x20, %rsp\n"
        "  mov %eax, %edx\n  mov $-1, %r10\n  mov $266, %eax\n  sub $0x28, %rsp\n  syscall\n1: jmp 1b\n");
extern void pe_jump(uint64_t entry, uint64_t rsp, uint64_t peb) __attribute__((noreturn));
extern void pe_start(uint64_t thunk, uint64_t rsp, uint64_t ctx, uint64_t entry, uint64_t ntdll) __attribute__((noreturn));

static void *page(uint64_t size)
{
    void *p = map_low(size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED)
        die("no memory", 0);
    return p;
}

static void *map_file(const char *path)
{
    int fd = open(path, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) < 0)
        die(path, strerror(errno));
    void *p = map_low((size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED)
        die(path, "mmap");
    return p;
}

#define KUSD 0x7FFE0000ull
#include "kusd.h"

/* NOT_WINVER=manifest: a program whose manifest says it supports Windows 10 (its compatibility GUID) is told Windows 10,
   as Windows tells it (Notepad3 7 refuses less, ERROR_OLD_WIN_VERSION); one without, Windows 7 SP1 (kusd.h). Not the
   default yet (0229): told Windows 10, Far takes its VT console path and Notepad++ fails its WM_CREATE */
static int says_windows10(const char *path)
{
    static const char g[] = "8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a";
    int fd = open(path, O_RDONLY), r = 0;
    struct stat st;
    if (fd < 0)
        return 0;
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
        void *p = mmap(0, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (p != MAP_FAILED) {
            r = memmem(p, (size_t)st.st_size, g, sizeof g - 1) != 0;
            munmap(p, (size_t)st.st_size);
        }
    }
    close(fd);
    return r;
}

/* NOT's shared page (kept current by it), read-only; else a private copy */
static void shared_user_data(void)
{
    static int mapped;                  /* (a WoW64 process's: early, before its low mappings fill 1..2 GiB) */
    if (mapped++)
        return;
    const char *path = getenv("NOT_KUSER") ? getenv("NOT_KUSER") : KUSD_PATH;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        void *k = mmap((void *)KUSD, 0x1000, PROT_READ, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0);
        close(fd);
        if (k == (void *)KUSD)
            return;
        if (k != MAP_FAILED)
            munmap(k, 0x1000);
    }
    uint8_t *k = mmap((void *)KUSD, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (k != (uint8_t *)KUSD)
        die("the shared user data page (0x7FFE0000)", "taken");
    kusd_fill(k);
    mprotect(k, 0x1000, PROT_READ);
}

/* ---- WoW64 (0200): a 32-bit program, run as Windows runs one ----
   Windows' own design, with Wine's wow64.dll and wow64cpu.dll: the process is a 64-bit one (its ntdll, PEB, TEB
   and loader as ever), whose 64-bit loader (ReactOS patch 0047) sees the i386 image and hands over to
   Wow64LdrpInitialize. That one runs the 32-bit side on CS 0x23 and turns its system calls into the 64-bit ones.
   Made here, as Windows' kernel makes them: the i386 ntdll (C:\ReactOS\syswow64) mapped, and its entry points
   in the 64-bit ntdll's LdrSystemDllInitBlock (Wine's layout); a PEB32 with WOW64INFO after it, a TEB32 (0x4000
   after the TEB, its WowTebOffset), a 32-bit stack, process parameters in the 32-bit layout (over the same
   strings), the CPU area (TEB TlsSlots[1]: the first I386_CONTEXT, at the program's entry), fs's selector for
   the TEB32 (set_thread_area), and the page SharedUserData's SystemCall names (a 32-bit ntdll's way in:
   jmp fs:[0xC0], TEB32's WOW32Reserved, wow64cpu's way out). All of it below 4 GiB. Returns fs's selector */
#include <asm/ldt.h>

static uint32_t lo32_at(const void *p, int line)
{
    if ((uint64_t)p >> 32) {
        char m[96];
        snprintf(m, sizeof m, "a mapping above 4 GiB: %p (peload.c:%d)", p, line);
        die("WoW64", m);
    }
    return (uint32_t)(uint64_t)p;
}
#define lo32(p) lo32_at((p), __LINE__)

static void ustr32(uint8_t *to, const uint8_t *from)   /* UNICODE_STRING -> UNICODE_STRING32 */
{
    W16(to, 0, u16(from));
    W16(to, 2, u16(from + 2));
    W32(to, 4, lo32((const void *)u64(from + 8)));
}

static uint16_t wow64_setup(const struct image *exe, const struct image *ntdll, uint8_t *teb, uint8_t *peb, uint64_t ssize)
{
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/c/ReactOS/syswow64/ntdll.dll", root);
    struct image n32;
    map_image(path, &n32, 0);
    if (!n32.is32)
        die(path, "not i386");
    uint64_t *blk = (uint64_t *)export(ntdll, "LdrSystemDllInitBlock");
    if (!blk)
        die("WoW64", "the 64-bit ntdll has no LdrSystemDllInitBlock (ReactOS patch 0047)");
    static const char *const eps[] = { "LdrInitializeThunk", "KiUserExceptionDispatcher", "KiUserApcDispatcher",
                                       "KiUserCallbackDispatcher", "RtlUserThreadStart" };
    for (int i = 0; i < 5; i++) {   /* pLdrInitializeThunk at 24 .. pRtlUserThreadStart at 56 */
        blk[3 + i] = export(&n32, eps[i]);
        if (!blk[3 + i] && i < 4)
            die(path, eps[i]);
    }
    blk[9] = (uint64_t)n32.base;                /* ntdll_handle */

    uint8_t *stk = page(ssize), *t32 = teb + 0x4000, *p32 = page(0x1000), *cpu = page(0x1000);
    uint32_t top = lo32(stk) + (uint32_t)ssize, pid = (uint32_t)getpid() << 2, tid = (uint32_t)syscall(SYS_gettid) << 2;
    /* TEB32 (Wine's TEB32: Windows' x86 TEB) */
    W32(t32, 0x000, ~0u);                       /* NtTib.ExceptionList: none */
    W32(t32, 0x004, top);                       /* NtTib.StackBase */
    W32(t32, 0x008, lo32(stk));                 /* NtTib.StackLimit */
    W32(t32, 0x018, lo32(t32));                 /* NtTib.Self */
    W32(t32, 0x020, pid);                       /* ClientId */
    W32(t32, 0x024, tid);
    W32(t32, 0x030, lo32(p32));                 /* Peb */
    W32(t32, 0x0C4, 0x409);                     /* CurrentLocale */
    W32(t32, 0x6B4, pid);                       /* RealClientId */
    W32(t32, 0x6B8, tid);
    W16(t32, 0xBF8, 0);                         /* StaticUnicodeString over StaticUnicodeBuffer */
    W16(t32, 0xBFA, 261 * 2);
    W32(t32, 0xBFC, lo32(t32 + 0xC00));
    W32(t32, 0xE0C, lo32(stk));                 /* DeallocationStack */
    W32(t32, 0xF70, lo32(teb));                 /* GdiBatchCount: the 64-bit TEB, as Windows' WoW64 (otvdm reads it,
                                                   0218; ReactOS patch 0067's gdi32 counts in the 64-bit TEB's) */
    W32(t32, 0xFDC, (uint32_t)-0x4000);         /* WowTebOffset: back to it */
    W32(teb, 0x180C, 0x4000);                   /* the 64-bit TEB's WowTebOffset */
    W32(peb, 0x80, (1u << 20) - 1);             /* TlsBitmapBits: WoW64's TLS slots, 0..19 (WOW64_TLS_*), taken, as
                                                   Windows: else a 64-bit DLL's TlsAlloc gets the CPU area's slot 1 */

    /* PEB32 (x86 Windows' layout), from the PEB */
    W32(p32, 0x08, lo32(exe->base));            /* ImageBaseAddress */
    W32(p32, 0x58, lo32((void *)u64(peb + 0xA0)));  /* AnsiCodePageData, OemCodePageData, UnicodeCaseTableData */
    W32(p32, 0x5C, lo32((void *)u64(peb + 0xA8)));
    W32(p32, 0x60, lo32((void *)u64(peb + 0xB0)));
    W32(p32, 0x64, u32(peb + 0xB8));            /* NumberOfProcessors */
    W32(p32, 0x68, u32(peb + 0xBC));            /* NtGlobalFlag (NOT_GFLAG32: a test's, the heap's checks) */
    if (getenv("NOT_GFLAG32"))
        W32(p32, 0x68, (uint32_t)strtoul(getenv("NOT_GFLAG32"), 0, 0));
    W64(p32, 0x70, u64(peb + 0xC0));            /* CriticalSectionTimeout */
    W32(p32, 0x78, u64(peb + 0xC8));            /* HeapSegmentReserve, HeapSegmentCommit, the decommit thresholds */
    W32(p32, 0x7C, u64(peb + 0xD0));
    W32(p32, 0x80, u64(peb + 0xD8));
    W32(p32, 0x84, u64(peb + 0xE0));
    W32(p32, 0x8C, (0x1000 - 0x600) / 4);       /* MaximumNumberOfHeaps */
    W32(p32, 0x90, lo32(p32 + 0x600));          /* ProcessHeaps (WOW64INFO is at 0x480: Wine's sizeof (PEB32)) */
    W32(p32, 0xA4, u32(peb + 0x118));           /* OSMajorVersion .. OSPlatformId */
    W32(p32, 0xA8, u32(peb + 0x11C));
    W16(p32, 0xAC, u16(peb + 0x120));
    W16(p32, 0xAE, u16(peb + 0x122));
    W32(p32, 0xB0, u32(peb + 0x124));
    W32(p32, 0xB4, u32(peb + 0x128));           /* ImageSubsystem, its versions */
    W32(p32, 0xB8, u32(peb + 0x12C));
    W32(p32, 0xBC, u32(peb + 0x130));
    W32(p32, 0xC0, (uint32_t)u64(peb + 0x138)); /* ImageProcessAffinityMask */
    /* the process parameters, 32-bit, over the 64-bit ones' strings (normalized, below 4 GiB) */
    const uint8_t *pp = (const uint8_t *)u64(peb + 0x20);
    uint8_t *pp32 = page(0x1000);
    W32(pp32, 0x00, 0x1000);                    /* MaximumLength, Length */
    W32(pp32, 0x04, 0x290);
    W32(pp32, 0x08, u32(pp + 0x08));            /* Flags, DebugFlags */
    W32(pp32, 0x0C, u32(pp + 0x0C));
    W32(pp32, 0x10, (uint32_t)u64(pp + 0x10));  /* ConsoleHandle, ConsoleFlags, StandardInput, Output, Error */
    W32(pp32, 0x14, u32(pp + 0x18));
    W32(pp32, 0x18, (uint32_t)u64(pp + 0x20));
    W32(pp32, 0x1C, (uint32_t)u64(pp + 0x28));
    W32(pp32, 0x20, (uint32_t)u64(pp + 0x30));
    ustr32(pp32 + 0x24, pp + 0x38);             /* CurrentDirectory: DosPath, Handle */
    W32(pp32, 0x2C, (uint32_t)u64(pp + 0x48));
    ustr32(pp32 + 0x30, pp + 0x50);             /* DllPath (its system32: wow64 redirects it) */
    /* and the 64-bit side's: system32 only. Its DLLs (wow64's, notext's imports) are never the program's: a 32-bit
       program in syswow64 had its 64-bit loader take syswow64's 32-bit kernel32 */
    ustr((uint8_t *)pp, 0x50, "C:\\ReactOS\\system32;C:\\ReactOS\\system;C:\\ReactOS");
    ustr32(pp32 + 0x38, pp + 0x60);             /* ImagePathName */
    ustr32(pp32 + 0x40, pp + 0x70);             /* CommandLine */
    W32(pp32, 0x48, lo32((void *)u64(pp + 0x80)));  /* Environment */
    for (int i = 0; i < 9; i++)                 /* StartingX .. WindowFlags, ShowWindowFlags */
        W32(pp32, 0x4C + 4 * i, u32(pp + 0x88 + 4 * i));
    ustr32(pp32 + 0x70, pp + 0xB0);             /* WindowTitle, DesktopInfo, ShellInfo, RuntimeData */
    ustr32(pp32 + 0x78, pp + 0xC0);
    ustr32(pp32 + 0x80, pp + 0xD0);
    ustr32(pp32 + 0x88, pp + 0xE0);
    W32(p32, 0x10, lo32(pp32));                 /* ProcessParameters */

    /* fs: the TEB32 */
    struct user_desc ud = { .entry_number = ~0u, .base_addr = lo32(t32), .limit = 0xFFF, .seg_32bit = 1, .useable = 1 };
    if (syscall(SYS_set_thread_area, &ud) < 0)
        die("WoW64: set_thread_area", strerror(errno));
    uint16_t fs = (uint16_t)(ud.entry_number << 3 | 3);

    /* the CPU area: WOW64_CPURESERVED (Flags, Machine), then the I386_CONTEXT the program starts with */
    W16(cpu, 2, 0x14C);
    uint8_t *c = cpu + 4;
    W32(c, 0x00, 0x10027);                      /* ContextFlags: i386 control, integer, segments, extended */
    W16(c, 0x1C, 0x27F);                        /* FloatSave.ControlWord */
    W32(c, 0x8C, 0x2B); W32(c, 0x90, fs); W32(c, 0x94, 0x2B); W32(c, 0x98, 0x2B);   /* SegGs, SegFs, SegEs, SegDs */
    W32(c, 0xA4, lo32(p32));                    /* Ebx: the PEB32 */
    W32(c, 0xB0, lo32(exe->base) + exe->entry); /* Eax, Eip: the entry (it gets nothing more; its return: none) */
    W32(c, 0xB8, lo32(exe->base) + exe->entry);
    W32(c, 0xBC, 0x23);                         /* SegCs */
    W32(c, 0xC0, 0x202);                        /* EFlags */
    W32(c, 0xC4, top - 16);                     /* Esp */
    W32(c, 0xC8, 0x2B);                         /* SegSs */
    W16(c, 0xCC, 0x27F);                        /* ExtendedRegisters (FXSAVE): FCW, MXCSR */
    W32(c, 0xCC + 24, 0x1F80);
    W64(teb, 0x1488, cpu);                      /* TlsSlots[WOW64_TLS_CPURESERVED] */

    return fs;
}

/* SharedUserData's SystemCall (kusd.h): jmp dword ptr fs:[0xC0] */
static void wow64_syscall_page(void)
{
    uint8_t *sc = mmap((void *)(uint64_t)KUSD_WOW64_SYSCALL, 0x1000, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (sc != (uint8_t *)(uint64_t)KUSD_WOW64_SYSCALL)
        die("WoW64: the system call page", "taken");
    static const uint8_t jmp[] = { 0x64, 0xFF, 0x25, 0xC0, 0x00, 0x00, 0x00 };
    memcpy(sc, jmp, sizeof jmp);
    mprotect(sc, 0x1000, PROT_READ | PROT_EXEC);
}

/* what the process was given while it waited (0237, PELOAD_MEM: nt_spawn.c's mem_file): a sandbox's regions, at their
   addresses, before anything else is mapped (0); its writes over the image and ntdll, once both are mapped, the
   pages' own protection kept (1). A write into a DLL not mapped yet is dropped (told) */
static int linux_prot(uint32_t w)
{
    switch (w & 0xFF) {
    case 0x01: return PROT_NONE;
    case 0x02: return PROT_READ;
    case 0x10: return PROT_EXEC;
    case 0x20: return PROT_READ | PROT_EXEC;
    case 0x40: case 0x80: return PROT_READ | PROT_WRITE | PROT_EXEC;
    default: return PROT_READ | PROT_WRITE;
    }
}

static int prot_at(uint64_t a)          /* (its page's, from /proc/self/maps; -1 not mapped) */
{
    FILE *f = fopen("/proc/self/maps", "re");
    char l[512];
    int prot = -1;
    while (f && prot < 0 && fgets(l, sizeof l, f)) {
        unsigned long lo, hi;
        char pr[8];
        if (sscanf(l, "%lx-%lx %7s", &lo, &hi, pr) == 3 && a >= lo && a < hi)
            prot = (pr[0] == 'r' ? PROT_READ : 0) | (pr[1] == 'w' ? PROT_WRITE : 0) | (pr[2] == 'x' ? PROT_EXEC : 0);
    }
    if (f)
        fclose(f);
    return prot;
}

static void carry_mem(int patches)
{
    static uint8_t *m;
    static off_t len;
    const char *path = getenv("PELOAD_MEM");
    if (!m) {
        if (!path || !*path)
            return;
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) < 0 || st.st_size < 8 || !(m = malloc((size_t)st.st_size)) ||
            read(fd, m, (size_t)st.st_size) != st.st_size || memcmp(m, "NOTMEM1", 8))
            die(path, "its memory: unreadable");
        close(fd);
        len = st.st_size;
    }
    for (off_t at = 8; at + 24 <= len;) {
        uint64_t base = u64(m + at), size = u64(m + at + 8);
        uint32_t prot = u32(m + at + 16), kind = u32(m + at + 20);
        const uint8_t *d = m + at + 24;
        if (size > (uint64_t)(len - at - 24))
            die(path, "its memory: short");
        at += 24 + (off_t)size;
        if (!patches && kind == 1) {
            uint64_t lo = base & ~0xFFFull, hi = (base + size + 0xFFF) & ~0xFFFull;
            void *r = mmap((void *)lo, hi - lo, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (r != (void *)lo) {
                fprintf(stderr, "peload: a region given at %#llx: no room, dropped\n", (unsigned long long)base);
                if (r != MAP_FAILED)
                    munmap(r, hi - lo);
                continue;
            }
            memcpy((void *)base, d, size);
            mprotect((void *)lo, hi - lo, linux_prot(prot));
        } else if (patches && kind == 2) {
            uint64_t lo = base & ~0xFFFull, hi = (base + size + 0xFFF) & ~0xFFFull;
            int was = prot_at(base), last = prot_at(base + size - 1);
            if (was < 0 || last < 0) {
                fprintf(stderr, "peload: a write at %#llx before its DLL is mapped: dropped\n", (unsigned long long)base);
                continue;
            }
            if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE) < 0)
                die("its memory: a patch's pages", strerror(errno));
            memcpy((void *)base, d, size);
            mprotect((void *)lo, hi - lo, was);  /* (a patch over two sections: the first one's protection) */
        }
    }
    if (patches) {
        unlink(path);
        unsetenv("PELOAD_MEM");
        free(m);
        m = 0;
    }
}

int main(int argc, char **argv)
{
    {                                   /* (the names before 2026-12-08, NNT_*: as NOT_*, unless those are set) */
        extern char **environ;
        char *old[32];
        int n = 0;
        for (char **e = environ; *e && n < 32; e++)
            if (!strncmp(*e, "NNT_", 4) && strchr(*e, '='))
                old[n++] = strdup(*e);
        for (int i = 0; i < n; i++) {
            if (!old[i])
                continue;
            char *eq = strchr(old[i], '=');
            *eq = 0;
            char name[128];
            snprintf(name, sizeof name, "NOT_%s", old[i] + 4);
            setenv(name, eq + 1, 0);
            free(old[i]);
        }
    }
    if (argc < 2)
        die("usage: peload FILE.exe [ARGS...]", 0);
    /* a terminal's hangup is the console's: NOT tells the process (CTRL_CLOSE_EVENT) and ends it if it stays, as
       conhost; Linux's SIGHUP would end it untold. Ignored, not handled: a handler on an NT thread (GS its TEB)
       crashed it. (What it starts NOT spawns, signals reset: nt_spawn.c) */
    signal(SIGHUP, SIG_IGN);
    me = argv[1];
    if (getenv("NOT_ROOT"))
        root = getenv("NOT_ROOT");
    struct image exe;
    map_image(argv[1], &exe, getenv("PELOAD_RELOCATE") != 0);   /* (the tests: the relocations' path) */
    wow = exe.is32;
    if (wow) {                          /* (its fixed pages first: MAP_32BIT fills 1..2 GiB from the top) */
        shared_user_data(), wow64_syscall_page();
        /* and nothing above 32-bit Windows' highest user address, 0x7FFEFFFF: its loader's RtlImageNtHeader refuses
           an image there (the exe had landed at 0x7FFFC000) */
        void *top = mmap((void *)0x7FFF0000, 0x10000, PROT_NONE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
        if (top != (void *)0x7FFF0000)
            die("WoW64: 0x7FFF0000..0x80000000", "taken");
    }
    carry_mem(0);                       /* (a sandbox's regions, 0237) */
    int full = has_imports(&exe) || wow;

    /* the stack (its reserve, at least 1 MiB), TEB, PEB */
    uint64_t ssize = exe.stack_reserve > (1u << 20) ? (exe.stack_reserve + 0xFFFF) & ~0xFFFFull : 1u << 20;
    uint8_t *stk = page(ssize), *teb = page(wow ? 0x6000 : 0x4000) /* (and NOT's scratch pages after it; WoW64: then
                                                                        the TEB32) */, *peb = page(0x1000);
    uint64_t top = (uint64_t)stk + ssize;
    W64(teb, 0x08, top);                        /* NtTib.StackBase */
    W64(teb, 0x10, stk);                        /* NtTib.StackLimit */
    W64(teb, 0x30, teb);                        /* NtTib.Self */
    W64(teb, 0x40, (uint64_t)getpid() << 2);   /* (NT ids: Linux ids x 4, as not.h NT_ID) */                   /* ClientId */
    W64(teb, 0x48, (uint64_t)syscall(SYS_gettid) << 2);
    W64(teb, 0x60, peb);                        /* ProcessEnvironmentBlock */
    W32(teb, 0x108, 0x409);                     /* CurrentLocale: en-US */
    W64(teb, 0x7D8, (uint64_t)getpid() << 2);                  /* RealClientId */
    W64(teb, 0x7E0, (uint64_t)syscall(SYS_gettid) << 2);
    W16(teb, 0x1258, 0);                        /* StaticUnicodeString: empty, over StaticUnicodeBuffer */
    W16(teb, 0x125A, 261 * 2);
    W64(teb, 0x1260, teb + 0x1268);
    W64(teb, 0x1478, stk);                      /* DeallocationStack */
    W64(peb, 0x10, exe.base);                   /* ImageBaseAddress */

    if (!full) {                                /* M1: no DLLs, the entry gets the PEB */
        if (syscall(SYS_arch_prctl, ARCH_SET_GS, (unsigned long)teb) < 0)
            die("arch_prctl(ARCH_SET_GS)", strerror(errno));
        fflush(0);
        if (prctl(PR_RULSW_ENTER, 0, 0, 0, 0) < 0)
            die(errno == ENXIO ? "no NOT running (/dev/rulsw)" : "PR_RULSW_ENTER", strerror(errno));
        pe_jump((uint64_t)exe.base + exe.entry, top - 0x28, (uint64_t)peb);
    }

    /* ntdll, the shared user data, the code page tables */
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/c/ReactOS/system32/ntdll.dll", root);
    struct image ntdll;
    map_image(path, &ntdll, 0);
    uint64_t thunk = export(&ntdll, "LdrInitializeThunk");
    carry_mem(1);                       /* (its writes over the image and ntdll, 0237) */
    if (!thunk)
        die(path, "no LdrInitializeThunk");
    shared_user_data();
    void *nls[3];
    static const char *nls_files[3] = { "c_1252.nls", "c_437.nls", "l_intl.nls" };
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/c/ReactOS/system32/%s", root, nls_files[i]);
        nls[i] = map_file(path);
    }

    /* the PEB (what MmCreatePeb sets) */
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    W64(peb, 0xA0, nls[0]);                     /* AnsiCodePageData */
    W64(peb, 0xA8, nls[1]);                     /* OemCodePageData */
    W64(peb, 0xB0, nls[2]);                     /* UnicodeCaseTableData */
    W32(peb, 0xB8, ncpu);                       /* NumberOfProcessors */
    W64(peb, 0xC0, -25920000000000ll);          /* CriticalSectionTimeout: 30 days */
    W64(peb, 0xC8, 0x100000);                   /* HeapSegmentReserve */
    W64(peb, 0xD0, 0x2000);                     /* HeapSegmentCommit */
    W64(peb, 0xD8, 0x1000000);                  /* HeapDeCommitTotalFreeThreshold: 16 MiB, not Windows' 64 KiB: a heap keeps
                                                   and reuses freed blocks until it holds this much free (0153, with
                                                   ReactOS patch 0037: both thresholds needed to decommit) */
    W64(peb, 0xE0, 0x1000);                     /* HeapDeCommitFreeBlockThreshold */
    W32(peb, 0xEC, (0x1000 - 0x400) / 8);       /* MaximumNumberOfHeaps */
    W64(peb, 0xF0, peb + 0x400);                /* ProcessHeaps */
    uint32_t wv[4];
    winver(wv);                                 /* (kusd.h: NOT_WINVER, else 6.1.7601 SP1) */
    if (getenv("NOT_WINVER") && !strcmp(getenv("NOT_WINVER"), "manifest") && says_windows10(argv[1]))
        wv[0] = 10, wv[1] = 0, wv[2] = 19045, wv[3] = 0;   /* (Windows 10 22H2) */
    W32(peb, 0x118, wv[0]); W32(peb, 0x11C, wv[1]);     /* OSMajorVersion, OSMinorVersion */
    W16(peb, 0x120, (uint16_t)wv[2]);           /* OSBuildNumber */
    W16(peb, 0x122, (uint16_t)(wv[3] << 8));    /* OSCSDVersion: the service pack */
    W32(peb, 0x124, 2);                         /* OSPlatformId: VER_PLATFORM_WIN32_NT */
    W32(peb, 0x128, exe.subsystem);
    W32(peb, 0x12C, exe.submajor);
    W32(peb, 0x130, exe.subminor);
    W64(peb, 0x138, ncpu >= 64 ? ~0ull : (1ull << ncpu) - 1);   /* ImageProcessAffinityMask */

    /* the process parameters (normalized: pointers, not offsets): CreateProcess's, as kernel32 wrote them for
       the process (NOT keeps them till it starts: PELOAD_PARAMS, the file; its Environment the offset of the
       block after them), else made here */
    const char *ppf = getenv("PELOAD_PARAMS");
    if (ppf && *ppf) {
        int fd = open(ppf, O_RDONLY | O_CLOEXEC);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) < 0 || st.st_size < 0x100 || st.st_size > 0x400000)
            die(ppf, "the process parameters: unreadable");
        uint64_t sz = ((uint64_t)st.st_size + 0x1000 + 0xFFF) & ~0xFFFull;
        uint8_t *pp = page(sz);
        if (read(fd, pp, (size_t)st.st_size) != st.st_size)
            die(ppf, "the process parameters: short");
        close(fd);
        unlink(ppf);
        static const uint16_t strs[] = { 0x38, 0x50, 0x60, 0x70, 0xB0, 0xC0, 0xD0, 0xE0 };
        for (unsigned i = 0; i < sizeof strs / sizeof *strs; i++) {
            uint64_t o = *(uint64_t *)(pp + strs[i] + 8);
            *(uint64_t *)(pp + strs[i] + 8) = o && o < (uint64_t)st.st_size ? (uint64_t)pp + o : 0;
            if (!*(uint64_t *)(pp + strs[i] + 8))
                W16(pp, strs[i], 0);
        }
        uint64_t eo = *(uint64_t *)(pp + 0x80);
        W64(pp, 0x80, eo && eo < (uint64_t)st.st_size ? (uint64_t)pp + eo : 0);
        W64(pp, 0x48, 0);                       /* CurrentDirectory.Handle: none here */
        W32(pp, 0x00, (uint32_t)sz);            /* MaximumLength */
        W32(pp, 0x08, *(uint32_t *)(pp + 0x08) | 1);   /* Flags: NORMALIZED */
        W64(peb, 0x20, pp);                     /* ProcessParameters */
        pool = page(0x1000);                    /* (strings set later: WoW64's 64-bit DllPath) */
        pool_end = pool + 0x1000;
        pool_at = pool;
        unsetenv("PELOAD_PARAMS");
        goto params_done;
    }
    pool = page(0x10000);
    pool_end = pool + 0x10000;
    pool_at = pool + 0x400;
    uint8_t *pp = pool;
    char lin[PATH_MAX], win[PATH_MAX + 4], cmd[8192];
    if (!realpath(argv[1], lin))
        die(argv[1], strerror(errno));
    win_path(lin, win, sizeof win, 0);
    ustr(pp, 0x60, win);                        /* ImagePathName */
    char image_dir[PATH_MAX + 4];
    snprintf(image_dir, sizeof image_dir, "%s", win);
    size_t at = (size_t)snprintf(cmd, sizeof cmd, "\"%s\"", win);
    for (int i = 2; i < argc && at < sizeof cmd; i++)
        at += (size_t)snprintf(cmd + at, sizeof cmd - at, strpbrk(argv[i], " \t") || !*argv[i] ? " \"%s\"" : " %s", argv[i]);
    ustr(pp, 0x70, cmd);                        /* CommandLine */
    if (!getcwd(lin, sizeof lin))
        strcpy(lin, "/");
    win_path(lin, win, sizeof win, 1);
    ustr(pp, 0x38, win);                        /* CurrentDirectory.DosPath */
    {   /* DllPath: as CreateProcess's (BasepComputeProcessPath): the program's directory
           first, then the system's, the current one, PATH (here: none) */
        char dp[PATH_MAX + 64], *slash;
        snprintf(dp, sizeof dp, "%s", image_dir);
        slash = strrchr(dp, '\\');
        if (slash)
            *slash = 0;
        size_t l = strlen(dp);
        snprintf(dp + l, sizeof dp - l, ";C:\\ReactOS\\system32;C:\\ReactOS\\system;C:\\ReactOS;.");
        ustr(pp, 0x50, dp);
    }
    ustr(pp, 0xB0, "");                         /* WindowTitle */
    ustr(pp, 0xC0, "");                         /* DesktopInfo */
    ustr(pp, 0xD0, "");                         /* ShellInfo */
    uint8_t *env = pool_at;                     /* Environment: NAME=VALUE\0 ... \0 */
    /* (one block: no gaps between the strings) Windows' own variables, as
       a logon gives them (until NOT makes processes: from Session
       Manager\Environment then), Path with Linux's PATH after the system's
       (as Z:\...); the rest of Linux's environment as it is */
    {
        static const char *const std_env[] = {
            "SystemRoot=C:\\ReactOS", "windir=C:\\ReactOS", "SystemDrive=C:", "OS=Windows_NT",
            "ComSpec=C:\\ReactOS\\system32\\cmd.exe", "PATHEXT=.COM;.EXE;.BAT;.CMD;.VBS;.JS;.WSF",
            "PROCESSOR_ARCHITECTURE=AMD64", "ProgramFiles=C:\\Program Files", "TEMP=Z:\\tmp", "TMP=Z:\\tmp",
            "USERPROFILE=C:\\Users\\Default", 0 };
        for (int i = 0; std_env[i]; i++)
            wstr_at(std_env[i], 0, 0);
        char ncpu_s[48], wpath[8192], one[PATH_MAX + 4];
        snprintf(ncpu_s, sizeof ncpu_s, "NUMBER_OF_PROCESSORS=%ld", ncpu);
        wstr_at(ncpu_s, 0, 0);
        size_t at = (size_t)snprintf(wpath, sizeof wpath, "Path=C:\\ReactOS\\system32;C:\\ReactOS");
        const char *lp = getenv("PATH");
        while (lp && *lp && at < sizeof wpath - 1) {
            size_t n = strcspn(lp, ":");
            char d[PATH_MAX];
            if (n && n < sizeof d) {
                memcpy(d, lp, n);
                d[n] = 0;
                win_path(d, one, sizeof one, 1);
                size_t ol = strlen(one);
                if (ol > 1 && one[ol - 1] == '\\')
                    one[ol - 1] = 0;
                at += (size_t)snprintf(wpath + at, sizeof wpath - at, ";%s", one);
            }
            lp += n + (lp[n] == ':');
        }
        wstr_at(wpath, 0, 0);
    }
    for (char **e = environ; *e; e++)
        if (strncmp(*e, "NOT_ROOT=", 9) && strncmp(*e, "PELOAD_", 7) && strncasecmp(*e, "PATH=", 5) &&
            strncmp(*e, "TEMP=", 5) && strncmp(*e, "TMP=", 4))
            wstr_at(*e, 0, 0);
    W16(pool_at, 0, 0);                         /* (the empty string that ends it) */
    pool_at = (uint8_t *)(((uint64_t)pool_at + 2 + 7) & ~7ull);
    W64(pp, 0x80, env);
    W32(pp, 0x00, pool_at - pool);              /* MaximumLength */
    W32(pp, 0x04, pool_at - pool);              /* Length */
    W32(pp, 0x08, 1);                           /* Flags: RTL_USER_PROCESS_PARAMETERS_NORMALIZED */
    W64(pp, 0x20, 4); W64(pp, 0x28, 8); W64(pp, 0x30, 12);     /* StandardInput, Output, Error */
    W64(peb, 0x20, pp);                         /* ProcessParameters */
params_done:

    /* the start: a CONTEXT for LdrInitializeThunk (what the thread runs after) */
    uint64_t ctxa = (top - 0x600) & ~0xFull;
    uint8_t *ctx = (uint8_t *)ctxa;
    W32(ctx, 0x30, 0x10000B);                   /* ContextFlags: CONTEXT_FULL (AMD64) */
    W32(ctx, 0x34, 0x1F80);                     /* MxCsr */
    W32(ctx, 0x44, 0x202);                      /* EFlags */
    W64(ctx, 0x80, (uint64_t)exe.base + exe.entry);    /* Rcx: the entry */
    W64(ctx, 0x98, ctxa - 0x28);                /* Rsp */
    W64(ctx, 0xF8, (uint64_t)exe.base + exe.entry);    /* Rip */

    uint16_t fs32 = wow ? wow64_setup(&exe, &ntdll, teb, peb, ssize) : 0;

    if (syscall(SYS_arch_prctl, ARCH_SET_GS, (unsigned long)teb) < 0)
        die("arch_prctl(ARCH_SET_GS)", strerror(errno));
    fflush(0);
    if (prctl(PR_RULSW_ENTER, 0, 0, 0, 0) < 0)
        die(errno == ENXIO ? "no NOT running (/dev/rulsw)" : "PR_RULSW_ENTER", strerror(errno));
    if (fs32)       /* (the TEB32's selector: what 32-bit code finds its TEB by, and wow64cpu its selector. Last: glibc's
                       thread pointer is fs's base, and peload's C is done) */
    {
        __asm__ volatile("mov %0, %%fs" :: "r"(fs32));
        /* ds and es as ss (0x2B): 32-bit code addresses through them, and a null one faults there (64-bit
           code leaves them 0) */
        __asm__ volatile("mov %%ss, %%ax; mov %%ax, %%ds; mov %%ax, %%es" ::: "ax");
    }
    pe_start(thunk, ctxa - 0x28, ctxa, (uint64_t)exe.base + exe.entry, (uint64_t)ntdll.base);
}
