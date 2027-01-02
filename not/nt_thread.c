/* NOT: threads, exceptions, APCs, NtContinue (RULSW M3; ticket 0084).

   The kernel gives NOT three tools for a thread's registers (rulsw.h):
   RULSW_GETCTX writes them as an NT CONTEXT into its memory, RULSW_CONTINUE
   loads them from one (the call is over, the thread goes on from there),
   RULSW_THREAD makes a new thread from one. With those NOT does what NT's
   kernel does in user mode's name:

   - an exception (a CPU fault the kernel forwards, or NtRaiseException):
     below the thread's stack pointer the frame ntdll's
     KiUserExceptionDispatcher expects (CONTEXT, EXCEPTION_RECORD, 8 bytes,
     MACHINE_FRAME), then on to the dispatcher (a small "jump" CONTEXT:
     rip the dispatcher, rsp the frame). A second chance (unhandled): the
     process ends with the code.
   - an APC: the frame of KiUserApcDispatcher (CONTEXT with P1-P4Home the
     routine's arguments and the routine, MACHINE_FRAME); it calls the
     routine, then NtContinue(frame, TRUE) back to where the thread was.
     Delivered at NtTestAlert, NtContinue(.., TRUE) and alertable waits.
   - a thread (NtCreateThread): a TEB, the APC frame of NT's thread start
     (LdrInitializeThunk with ntdll's base, the caller's CONTEXT to
     continue to) on its stack, and the clone started parked: on the
     syscall instruction of an ntdll stub with RULSW_NR_THREAD_START in
     eax. That first call NOT holds while the thread is suspended.
   - stack growth: a fault in the thread's reserved stack below its
     committed part commits down to it (NT's guard page, without the guard). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "not.h"
#include "w32k.h"
#include <signal.h>

#define CTX_SIZE   0x4D0
#define CTX_P1     0x00                 /* P1Home .. P4Home: 8 apart */
#define CTX_FLAGS  0x30
#define CTX_SEGCS  0x38
#define CTX_SEGSS  0x42
#define CTX_EFLAGS 0x44
#define CTX_RAX    0x78
#define CTX_RCX    0x80
#define CTX_RDX    0x88
#define CTX_RSP    0x98
#define CTX_RIP    0xF8
#define REC_SIZE   0x98
#define MF_SIZE    0x28                 /* MACHINE_FRAME: Rip, SegCs, EFlags, Rsp, SegSs */
#define EXC_FRAME  (CTX_SIZE + REC_SIZE + 8 + MF_SIZE)
#define APC_FRAME  (CTX_SIZE + MF_SIZE + 8)
#define CONTEXT_CONTROL 0x100001u
#define STATUS_SINGLE_STEP 0x80000004u
#define STATUS_BREAKPOINT 0x80000003u

/* ---- ntdll's exports, found through the PEB's loader list ---- */

static struct { int pid; uint64_t base; } ntdll_cache[64];

static uint64_t ntdll_base(struct call *c)
{
    for (int i = 0; i < 64; i++)
        if (ntdll_cache[i].pid == c->q.pid)
            return ntdll_cache[i].base;
    uint64_t peb = peb_of(c), ldr = 0, head, e;
    if (!peb || peek(c->q.pid, peb + 0x18, &ldr, 8) || !ldr)
        return 0;
    head = ldr + 0x10;                  /* PEB_LDR_DATA.InLoadOrderModuleList */
    if (peek(c->q.pid, head, &e, 8))
        return 0;
    for (int n = 0; e && e != head && n < 256; n++) {
        struct { uint16_t len, max; uint32_t pad; uint64_t buf; } name;
        uint16_t w[16];
        uint64_t base = 0;
        /* LDR_DATA_TABLE_ENTRY: DllBase 0x30, BaseDllName 0x58 */
        if (peek(c->q.pid, e + 0x30, &base, 8) || peek(c->q.pid, e + 0x58, &name, sizeof name))
            return 0;
        if (name.len == 18 && !peek(c->q.pid, name.buf, w, 18)) {
            char a[10];
            for (int i = 0; i < 9; i++)
                a[i] = (char)(w[i] | 0x20);
            a[9] = 0;
            if (!strcmp(a, "ntdll.dll")) {
                for (int i = 0; i < 64; i++)
                    if (!ntdll_cache[i].pid || i == 63) {
                        ntdll_cache[i].pid = c->q.pid;
                        ntdll_cache[i].base = base;
                        break;
                    }
                return base;
            }
        }
        if (peek(c->q.pid, e, &e, 8))
            return 0;
    }
    return 0;
}

static uint64_t ntdll_sym_walk(struct call *c, uint64_t b, const char *sym);

/* an ntdll export's address in the caller's process: its export table walked once per process (and ntdll's base),
   then kept (each callback, exception and APC asks; a walk is about 150 reads of the other process: 0155) */
static uint64_t ntdll_sym(struct call *c, const char *sym)
{
    static struct { int pid; uint64_t base; const char *sym; uint64_t at; } cache[128];
    static unsigned next;
    uint64_t b = ntdll_base(c);
    if (!b)
        return 0;
    for (unsigned i = 0; i < 128; i++)
        if (cache[i].pid == c->q.pid && cache[i].base == b && cache[i].sym && !strcmp(cache[i].sym, sym))
            return cache[i].at;
    uint64_t at = ntdll_sym_walk(c, b, sym);
    if (at) {
        unsigned i = next++ & 127;
        cache[i].pid = c->q.pid, cache[i].base = b, cache[i].sym = sym, cache[i].at = at;
    }
    return at;
}

static uint64_t ntdll_sym_walk(struct call *c, uint64_t b, const char *sym)
{
    uint32_t pe, dir[2], ed[10];
    if (!b || peek(c->q.pid, b + 0x3C, &pe, 4) || peek(c->q.pid, b + pe + 24 + 112, dir, 8) ||
        !dir[0] || peek(c->q.pid, b + dir[0], ed, sizeof ed))
        return 0;
    uint32_t n = ed[6], funcs = ed[7], names = ed[8], ords = ed[9];
    size_t want = strlen(sym) + 1;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t nrva;
        char s[64];
        if (peek(c->q.pid, b + names + 4 * i, &nrva, 4) || peek(c->q.pid, b + nrva, s, want))
            return 0;
        if (!memcmp(s, sym, want)) {
            uint16_t o;
            uint32_t f;
            if (peek(c->q.pid, b + ords + 2 * i, &o, 2) || peek(c->q.pid, b + funcs + 4 * o, &f, 4))
                return 0;
            return b + f;
        }
    }
    return 0;
}

/* a jump CONTEXT (control only: rip, rsp, eflags) written at at */
static int jump_ctx(struct call *c, uint64_t at, uint64_t rip, uint64_t rsp)
{
    uint8_t j[CTX_SIZE] = { 0 };
    *(uint32_t *)(j + CTX_FLAGS) = CONTEXT_CONTROL;
    *(uint32_t *)(j + CTX_EFLAGS) = 0x202;
    *(uint64_t *)(j + CTX_RSP) = rsp;
    *(uint64_t *)(j + CTX_RIP) = rip;
    return poke(c->q.pid, at, j, sizeof j);
}

static int machine_frame(struct call *c, uint64_t at, uint64_t rip, uint64_t rsp)
{
    uint64_t mf[5] = { rip, 0x33, 0x202, rsp, 0x2B };
    return poke(c->q.pid, at, mf, sizeof mf);
}

/* ---- exceptions ---- */


/* the frame at f (CONTEXT there, the record after it) is written: on to the dispatcher */
static void to_dispatcher(struct call *c, uint64_t f)
{
    uint64_t disp = ntdll_sym(c, "KiUserExceptionDispatcher"), rip = 0, rsp = 0;
    peek(c->q.pid, f + CTX_RIP, &rip, 8);
    peek(c->q.pid, f + CTX_RSP, &rsp, 8);
    uint64_t j = (f - CTX_SIZE) & ~15ull;
    if (!disp || machine_frame(c, f + CTX_SIZE + REC_SIZE + 8, rip, rsp) || jump_ctx(c, j, disp, f)) {
        char m[160];
        uint64_t tib[3] = { 0, 0, 0 }, bottom = 0;  /* (NT_TIB: its stack's base and limit; its reserve's bottom) */
        peek(c->q.pid, c->q.teb, tib, sizeof tib);
        peek(c->q.pid, c->q.teb + 0x1478, &bottom, 8);
        nt_where(c, rip, m, sizeof m);
        fprintf(stderr, "not: %d/%d: no exception dispatch (dispatcher %#llx): at %#llx %s, rsp %#llx, the stack "
                "%#llx..%#llx (reserved from %#llx); vector %llu, address %#llx\n", c->q.pid, c->q.tid,
                (unsigned long long)disp, (unsigned long long)rip, m, (unsigned long long)rsp,
                (unsigned long long)tib[2], (unsigned long long)tib[1], (unsigned long long)bottom,
                (unsigned long long)c->v[0], (unsigned long long)c->v[2]);
        done(c, STATUS_UNSUCCESSFUL);   /* (a fault: the signal; a raise: the call fails) */
        return;
    }
    cont(c, j);
}

/* the process's modules (PEB->Ldr): "module NAME BASE SIZE" lines, for tools/unwind.py */
static void modules_dump(struct call *c)
{
    uint64_t peb = 0, ldr = 0, head, e;
    if (peek(c->q.pid, c->q.teb + 0x60, &peb, 8) || !peb || peek(c->q.pid, peb + 0x18, &ldr, 8) || !ldr)
        return;
    head = ldr + 0x10;                  /* InLoadOrderModuleList */
    if (peek(c->q.pid, head, &e, 8))
        return;
    for (int i = 0; e && e != head && i < 256; i++) {
        uint64_t base = 0, name[2] = { 0, 0 };
        uint32_t size = 0;
        char m[128];
        if (peek(c->q.pid, e + 0x30, &base, 8) || peek(c->q.pid, e + 0x40, &size, 4) ||
            peek(c->q.pid, e + 0x58, name, 16))
            return;
        if (!read_wstr(c, name[1], (uint32_t)(name[0] & 0xFFFF), m, sizeof m))
            fprintf(stderr, "not:   module %s %#llx %#x\n", m, (unsigned long long)base, size);
        if (peek(c->q.pid, e, &e, 8))
            return;
    }
}

static void nt_where64(struct call *c, uint64_t a, char *out, size_t n);

/* a 32-bit address in a WoW64 process: "module+offset" from the PEB32's loader list (its i386 layouts), else "" */
static void where32(struct call *c, uint64_t a, char *out, size_t n)
{
    int32_t off = 0;
    uint32_t peb = 0, ldr = 0, head, e;
    if (a >= 0x100000000ull || !c->q.teb || peek(c->q.pid, c->q.teb + 0x180C, &off, 4) || !off ||
        peek(c->q.pid, c->q.teb + (int64_t)off + 0x30, &peb, 4) || !peb || peek(c->q.pid, peb + 0x0C, &ldr, 4) || !ldr)
        return;
    head = ldr + 0x0C;                  /* InLoadOrderModuleList */
    if (peek(c->q.pid, head, &e, 4))
        return;
    for (int i = 0; e && e != head && i < 256; i++) {
        uint32_t base = 0, size = 0, name[2] = { 0, 0 };
        if (peek(c->q.pid, e + 0x18, &base, 4) || peek(c->q.pid, e + 0x20, &size, 4) ||
            peek(c->q.pid, e + 0x2C, name, 8))
            return;
        if (a >= base && a < (uint64_t)base + size) {
            char m[128];
            if (read_wstr(c, name[1], name[0] & 0xFFFF, m, sizeof m))
                snprintf(m, sizeof m, "?");
            snprintf(out, n, "%s+%#llx", m, (unsigned long long)(a - base));
            return;
        }
        if (peek(c->q.pid, e, &e, 4))
            return;
    }
}

/* where an address is: "module+offset" from the process's loader list (PEB->Ldr; a WoW64 one's 32-bit list
   too), else "" */
void nt_where(struct call *c, uint64_t a, char *out, size_t n)
{
    nt_where64(c, a, out, n);
    if (!out[0])
        where32(c, a, out, n);
}

static void nt_where64(struct call *c, uint64_t a, char *out, size_t n)
{
    uint64_t peb = 0, ldr = 0, head, e;
    out[0] = 0;
    if (peek(c->q.pid, c->q.teb + 0x60, &peb, 8) || !peb || peek(c->q.pid, peb + 0x18, &ldr, 8) || !ldr)
        return;
    head = ldr + 0x10;                  /* InLoadOrderModuleList */
    if (peek(c->q.pid, head, &e, 8))
        return;
    for (int i = 0; e && e != head && i < 256; i++) {
        uint64_t base = 0, name[2] = { 0, 0 };
        uint32_t size = 0;
        if (peek(c->q.pid, e + 0x30, &base, 8) || peek(c->q.pid, e + 0x40, &size, 4) ||
            peek(c->q.pid, e + 0x58, name, 16))
            return;
        if (a >= base && a < base + size) {
            char m[128];
            if (read_wstr(c, name[1], (uint32_t)(name[0] & 0xFFFF), m, sizeof m))
                snprintf(m, sizeof m, "?");
            snprintf(out, n, "%s+%#llx", m, (unsigned long long)(a - base));
            return;
        }
        if (peek(c->q.pid, e, &e, 8))
            return;
    }
}

/* an exception's registers (the first four arguments, rbx, the stack; an access violation's address) and what
   looks like return addresses on its stack (up to k) */
static void exception_regs(struct call *c, const uint8_t *rec, const uint8_t *ctx, int most)
{
    char m[160];
    uint32_t code = *(const uint32_t *)rec, np = *(const uint32_t *)(rec + 0x18);
    uint64_t rsp = *(const uint64_t *)(ctx + CTX_RSP);
    fprintf(stderr, "not:   rcx %#llx rdx %#llx r8 %#llx r9 %#llx rbx %#llx rsp %#llx", *(const unsigned long long *)(ctx + 0x80),
            *(const unsigned long long *)(ctx + 0x88), *(const unsigned long long *)(ctx + 0xB8),
            *(const unsigned long long *)(ctx + 0xC0), *(const unsigned long long *)(ctx + 0x90), (unsigned long long)rsp);
    if (code == 0xC0000005u && np >= 2)
        fprintf(stderr, "; %s %#llx", *(const uint64_t *)(rec + 0x20) ? "writing" : "reading",
                *(const unsigned long long *)(rec + 0x28));
    if ((code == 0xC06D007Eu || code == 0xC06D007Fu) && np >= 1) {   /* (a delay load's failure: its DelayLoadInfo's
                                           szDll, and its function's name when by name: x64's layout) */
        uint64_t dli = *(const uint64_t *)(rec + 0x20), dll = 0, byname = 0, fn = 0;
        char dn[80] = "", fnn[80] = "";
        if (!peek(c->q.pid, dli + 24, &dll, 8) && dll && !peek(c->q.pid, dll, dn, sizeof dn - 1))
            dn[sizeof dn - 1] = 0;
        if (code == 0xC06D007Fu && !peek(c->q.pid, dli + 32, &byname, 4) && byname &&
            !peek(c->q.pid, dli + 40, &fn, 8) && fn && !peek(c->q.pid, fn, fnn, sizeof fnn - 1))
            fnn[sizeof fnn - 1] = 0;
        fprintf(stderr, "; delay load of %s%s%s", dn[0] ? dn : "?", fnn[0] ? "!" : "", fnn);
    }
    if (code == 0x80000003u) {          /* (a breakpoint: rax, and its text when it points at one: MOZ_CRASH's
                                           reason is in rax at its int3, Firefox 0232) */
        uint64_t rax = *(const uint64_t *)(ctx + 0x78);
        char t[121] = "";
        fprintf(stderr, "; rax %#llx", (unsigned long long)rax);
        if (rax && !peek(c->q.pid, rax, t, sizeof t - 1)) {
            int n = 0;
            while (n < (int)sizeof t - 1 && t[n] >= 0x20 && t[n] < 0x7f)
                n++;
            if (n >= 4 && (n == (int)sizeof t - 1 || !t[n])) {
                t[n] = 0;
                fprintf(stderr, " \"%s\"", t);
            }
        }
    }
    fprintf(stderr, "\n");
    if (code == 0x80000003u && traced("exmem")) {   /* (NOT_TRACE=exmem: a breakpoint's rcx object, the texts its
                                           first 0x140 bytes point at, each with the next 8 bytes: a Chromium CHECK's
                                           LogMessage keeps its file there, the line after, Firefox 0232) */
        uint64_t rcx = *(const uint64_t *)(ctx + 0x80), q[40];
        for (int i = 0, shown = 0; rcx && !peek(c->q.pid, rcx, q, sizeof q) && i < 40 && shown < 8; i++) {
            char t[241];
            if (q[i] < 0x10000 || peek(c->q.pid, q[i], t, sizeof t - 1))
                continue;
            int n = 0;
            while (n < (int)sizeof t - 1 && t[n] >= 0x20 && t[n] < 0x7f)
                n++;
            if (n < 6 || (n < (int)sizeof t - 1 && t[n]))
                continue;
            t[n] = 0;
            fprintf(stderr, "not:   rcx+%#x -> \"%s\", then %#llx\n", i * 8, n > 100 ? t + n - 100 : t,
                    (unsigned long long)(i + 1 < 40 ? q[i + 1] : 0));
            shown++;
        }
    }
    int w = *(const uint16_t *)(ctx + CTX_SEGCS) == 0x23 ? 4 : 8;   /* (32-bit code's: esp, 4-byte slots; WoW64, 0200) */
    for (int i = 0, k = 0; rsp && i < 1024 && k < most; i++) {  /* (what looks like return addresses on its stack) */
        uint64_t v = 0;
        if (peek(c->q.pid, rsp + (uint64_t)w * (uint64_t)i, &v, w))
            break;
        nt_where(c, v, m, sizeof m);
        if (m[0]) {
            fprintf(stderr, "not:   stack +%#x: %s\n", w * i, m);
            k++;
        }
    }
}

static void unhandled(struct call *c, const uint8_t *rec, const uint8_t *ctx)
{
    char m[160];
    uint64_t addr = *(const uint64_t *)(rec + 0x10);
    nt_where(c, addr, m, sizeof m);
    fprintf(stderr, "not: %d/%d: unhandled exception %#x at %#llx %s: the process ends\n", c->q.pid, c->q.tid,
            *(const uint32_t *)rec, (unsigned long long)addr, m);
    exception_regs(c, rec, ctx, 16);
    proc_exiting(c->q.pid, *(const uint32_t *)rec);    /* (its status whole, for who made it: exit_group's keeps 8 bits) */
    process_gone(c->q.pid);
    delegate(c, 0, L_exit_group, *(const uint32_t *)rec, 0, 0, 0, 0, 0);
}

/* v: 0 vector, 1 error, 2 cr2, 3 the frame */
static void fault_saved(struct call *c, int64_t r)
{
    uint64_t f = c->v[3];
    if (r < 0) {                        /* (no room on its stack: the signal) */
        done(c, STATUS_UNSUCCESSFUL);
        return;
    }
    uint8_t rec[REC_SIZE] = { 0 };
    uint32_t code;
    uint64_t rip = c->q.rip, *info = (uint64_t *)(rec + 0x20);
    uint32_t np = 0;
    switch (c->v[0]) {
    case 0: code = 0xC0000094; break;                   /* STATUS_INTEGER_DIVIDE_BY_ZERO */
    case 1: code = STATUS_SINGLE_STEP; break;
    case 3: {                                           /* int3: at the instruction, as NT */
        uint8_t b = 0;
        code = STATUS_BREAKPOINT;
        if (!peek(c->q.pid, rip - 1, &b, 1) && b == 0xCC) {
            rip--;
            poke(c->q.pid, f + CTX_RIP, &rip, 8);
        }
        np = 1;
        break;
    }
    case 4: code = 0xC0000095; break;                   /* STATUS_INTEGER_OVERFLOW */
    case 5: code = 0xC000008C; break;                   /* STATUS_ARRAY_BOUNDS_EXCEEDED */
    case 6: code = 0xC000001D; break;                   /* STATUS_ILLEGAL_INSTRUCTION */
    case 13: {                                          /* #GP: an access violation, address unknown */
        uint8_t ib[2] = { 0 };
        static uint8_t fctx[CTX_SIZE];
        if (!peek(c->q.pid, rip, ib, 2) && ib[0] == 0xCD && ib[1] == 0x29 && !peek(c->q.pid, f, fctx, sizeof fctx)) {
            /* int 0x29: __fastfail(rcx), as Windows 8's: no handler runs, the process ends with
               STATUS_STACK_BUFFER_OVERRUN (Rust's abort, Firefox's crashhelper.exe: it was told as an access
               violation and its handlers ran) */
            *(uint32_t *)(rec + 0) = 0xC0000409u;
            *(uint32_t *)(rec + 4) = 1;     /* EXCEPTION_NONCONTINUABLE */
            *(uint64_t *)(rec + 0x10) = rip;
            *(uint32_t *)(rec + 0x18) = 1;
            info[0] = *(const uint64_t *)(fctx + CTX_RCX);  /* (the fail code) */
            fprintf(stderr, "not: %d/%d: __fastfail(%llu)\n", c->q.pid, c->q.tid, (unsigned long long)info[0]);
            unhandled(c, rec, fctx);
            return;
        }
        code = 0xC0000005;
        info[0] = 0;
        info[1] = ~0ull;
        np = 2;
        break;
    }
    case 14:
        code = 0xC0000005;                              /* STATUS_ACCESS_VIOLATION: read 0, write 1, execute 8 */
        info[0] = c->v[1] & 0x10 ? 8 : c->v[1] & 2 ? 1 : 0;
        info[1] = c->v[2];
        np = 2;
        break;
    case 16: code = 0xC0000090; break;                  /* STATUS_FLOAT_INVALID_OPERATION */
    case 17: code = 0x80000002; break;                  /* STATUS_DATATYPE_MISALIGNMENT */
    case 19: code = 0xC00002B5; break;                  /* STATUS_FLOAT_MULTIPLE_TRAPS */
    default: code = 0xC000001D; break;
    }
    *(uint32_t *)(rec + 0) = code;
    *(uint64_t *)(rec + 0x10) = rip;
    *(uint32_t *)(rec + 0x18) = np;
    if (verbose || traced("exception")) {   /* (each one's registers: the first of a cascade is the one that tells) */
        static uint8_t ctx[CTX_SIZE];
        char wm[160];
        nt_where(c, rip, wm, sizeof wm);   /* (its module: a 32-bit one's too, 0218) */
        fprintf(stderr, "not:   %d/%d: exception %#x at %#llx %s\n", c->q.pid, c->q.tid, code, (unsigned long long)rip, wm);
        if (np >= 2) {                  /* (the mapping the address is in, as Linux has it) */
            char mp[64], l[256];
            snprintf(mp, sizeof mp, "/proc/%d/maps", c->q.pid);
            FILE *m = fopen(mp, "r");
            int found = 0;
            while (m && fgets(l, sizeof l, m)) {
                unsigned long long lo, hi;
                if (sscanf(l, "%llx-%llx", &lo, &hi) == 2 && info[1] >= lo && info[1] < hi) {
                    fprintf(stderr, "not:   %#llx in %s", (unsigned long long)info[1], l);
                    found = 1;
                }
            }
            if (m)
                fclose(m);
            if (!found)
                fprintf(stderr, "not:   %#llx: in no mapping%s\n", (unsigned long long)info[1], m ? "" : " (no maps)");
        }
        if (!peek(c->q.pid, f, ctx, sizeof ctx)) {
            exception_regs(c, rec, ctx, 8);
            static int dumps;           /* (the first two's stacks whole, rip and rsp first: tools/unwind.py walks them) */
            uint64_t sp = *(const uint64_t *)(ctx + CTX_RSP), st[16];
            if (dumps < 2 && sp) {
                dumps++;
                fprintf(stderr, "not:   stackdump %#llx %#llx regs", (unsigned long long)rip, (unsigned long long)sp);
                for (int i = 0; i < 16; i++)    /* (rax..r15, as CONTEXT keeps them) */
                    fprintf(stderr, " %llx", *(const unsigned long long *)(ctx + 0x78 + 8 * i));
                fprintf(stderr, "\n");
                modules_dump(c);
                for (uint64_t o = 0; o < 0x8000; o += sizeof st) {   /* (32 KiB: an RPC call's frames reach past 8) */
                    if (peek(c->q.pid, sp + o, st, sizeof st))
                        break;
                    fprintf(stderr, "not:   stackdump+%#llx", (unsigned long long)o);
                    for (int i = 0; i < 16; i++)
                        fprintf(stderr, " %llx", (unsigned long long)st[i]);
                    fprintf(stderr, "\n");
                }
            }
        }
    }
    {                                   /* (a fault in 32-bit code: its SegSs the flat 0x2B, as wow64 knows it from the
                                           start; else Wine's wow64 takes the 32-bit stack from TEB32's SystemReserved1) */
        uint16_t cs = 0, sg[5] = { 0 };   /* (SegDs, SegEs, SegFs, SegGs, SegSs: 0x3A..0x42) */
        uint64_t cpu = 0;
        uint32_t fs = 0;
        if (!peek(c->q.pid, f + CTX_SEGCS, &cs, 2) && cs == 0x23 && !peek(c->q.pid, f + 0x3A, sg, sizeof sg)) {
            if (verbose)
                fprintf(stderr, "not:   32-bit fault: ds %#x es %#x fs %#x gs %#x ss %#x\n", sg[0], sg[1], sg[2], sg[3], sg[4]);
            /* (the 32-bit side's selectors, as wow64cpu restores them from this CONTEXT: its fs the TEB32's, the
               CPU area's (TlsSlots[WOW64_TLS_CPURESERVED] + 4, SegFs at 0x90)) */
            if (!peek(c->q.pid, c->q.teb + 0x1488, &cpu, 8) && cpu && !peek(c->q.pid, cpu + 4 + 0x90, &fs, 4) && fs)
                sg[2] = (uint16_t)fs;
            sg[0] = sg[1] = sg[4] = 0x2B;
            if (!sg[3])
                sg[3] = 0x2B;
            poke(c->q.pid, f + 0x3A, sg, sizeof sg);
        }
    }
    if (poke(c->q.pid, f + CTX_SIZE, rec, sizeof rec)) {
        done(c, STATUS_UNSUCCESSFUL);
        return;
    }
    to_dispatcher(c, f);
}

static void retry_saved(struct call *c, int64_t r)
{
    if (r < 0) {
        done(c, STATUS_UNSUCCESSFUL);
        return;
    }
    cont(c, c->v[3]);                   /* the same instruction again */
}

static void grown_then_retry(struct call *c, int64_t r)
{
    if (r < 0) {
        done(c, STATUS_UNSUCCESSFUL);
        return;
    }
    poke(c->q.pid, c->v[5], &c->v[4], c->v[6]);   /* (its TEB's StackLimit: a TEB32's 4 bytes) */
    get_context(c, c->v[3], retry_saved);
}

/* RULSW_NR_EXCEPTION(vector, error, cr2) */
void exception(struct call *c)
{
    c->v[0] = c->q.arg[0];
    c->v[1] = c->q.arg[1];
    c->v[2] = c->q.arg[2];
    c->v[3] = (c->q.rsp - EXC_FRAME) & ~15ull;
    if (c->v[0] == 14 && c->q.teb) {    /* its stack, reserved but not committed: grow it */
        uint64_t limit = 0, bottom = 0, a = c->v[2];
        int32_t wo = 0;
        c->v[5] = c->q.teb + 0x10, c->v[6] = 8;
        if (c->q.rip < 0x100000000ull && !peek(c->q.pid, c->q.teb + 0x180C, &wo, 4) && wo) {
            uint32_t l32 = 0, b32 = 0;  /* (a 32-bit program's fault, 0200: its TEB32's stack, StackLimit and
                                           DeallocationStack; the TEB64's are wow64's own) */
            peek(c->q.pid, c->q.teb + wo + 0x8, &l32, 4);
            peek(c->q.pid, c->q.teb + wo + 0xE0C, &b32, 4);
            limit = l32, bottom = b32, c->v[5] = c->q.teb + wo + 0x8, c->v[6] = 4;
        } else {
            peek(c->q.pid, c->q.teb + 0x10, &limit, 8);
            peek(c->q.pid, c->q.teb + 0x1478, &bottom, 8);
        }
        if (bottom && a >= bottom && a < limit && limit - (a & ~0xFFFull) <= (64u << 20)) {
            /* (16 KiB more than the fault needs: room for the CONTEXT the retry goes through) */
            uint64_t lo = (a & ~0xFFFull) > bottom + 0x4000 ? (a & ~0xFFFull) - 0x4000 : bottom;
            c->v[4] = lo;
            c->v[3] = (c->q.rsp - CTX_SIZE - 0x100) & ~15ull;
            if (verbose)
                fprintf(stderr, "not:   %d/%d: stack grows to %#llx\n", c->q.pid, c->q.tid, (unsigned long long)lo);
            delegate(c, grown_then_retry, L_mprotect, lo, limit - lo, PROT_READ | PROT_WRITE, 0, 0, 0);
            return;
        }
        if (a < limit && limit - a <= (64u << 20) && (!bottom || a < bottom))   /* (a stack overflow: said) */
            fprintf(stderr, "not: %d/%d: stack overflow: a fault at %#llx, below its reserve (%#llx..%#llx)\n",
                    c->q.pid, c->q.tid, (unsigned long long)a, (unsigned long long)bottom, (unsigned long long)limit);
        if (a < limit && limit - a <= (64u << 20) && (!bottom || a < bottom)) {
            char m[160];                /* (what recursed: the return addresses at its stack's end, from its lowest
                                           committed page when the fault's rsp is below it: it was said nothing) */
            uint64_t sp = c->q.rsp < limit && limit - c->q.rsp <= (64u << 20) && c->q.rsp < bottom ? bottom : c->q.rsp;
            for (int i = 0, k = 0; i < 4096 && k < 24; i++) {
                uint64_t v;
                if (c->v[6] == 4) {     /* (a 32-bit stack: 4-byte return addresses) */
                    uint32_t v32;
                    if (peek(c->q.pid, sp + 4 * (uint64_t)i, &v32, 4))
                        break;
                    v = v32;
                } else if (peek(c->q.pid, sp + 8 * (uint64_t)i, &v, 8))
                    break;
                nt_where(c, v, m, sizeof m);
                if (m[0]) {
                    fprintf(stderr, "not:   overflow stack +%#x: %s\n", (int)c->v[6] * i, m);
                    k++;
                }
            }
        }
    }
    get_context(c, c->v[3], fault_saved);
}

/* NtRaiseException(record, context, first chance) */
void nt_raise_exception(struct call *c)
{
    uint8_t ctx[CTX_SIZE], rec[REC_SIZE];
    if (peek(c->q.pid, arg(c, 0), rec, sizeof rec) || peek(c->q.pid, arg(c, 1), ctx, sizeof ctx)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    uint32_t code = *(uint32_t *)rec;
    if (!(uint8_t)arg(c, 2)) {          /* the second chance: none handled it */
        unhandled(c, rec, ctx);
        return;
    }
    if (verbose)
        fprintf(stderr, "not:   %d/%d: raised %#x\n", c->q.pid, c->q.tid, code);
    uint64_t f = (*(uint64_t *)(ctx + CTX_RSP) - EXC_FRAME) & ~15ull;
    if (poke(c->q.pid, f, ctx, sizeof ctx) || poke(c->q.pid, f + CTX_SIZE, rec, sizeof rec)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    to_dispatcher(c, f);
}

/* ---- threads ---- */

#define NTHREAD 512
#define NSEEN 4096                      /* (every thread's TEB from its calls: thread_seen) */
#define SEEN_PROBE 16
static struct { int pid, tid; uint64_t teb; } seen[NSEEN];
static struct thr {
    int pid, tid;
    int suspend, gone;
    uint32_t status;                    /* its exit status (STATUS_PENDING while it runs) */
    uint64_t frame, teb;                /* its start: the APC frame of LdrInitializeThunk */
    struct call *parked;                /* its first call, held while suspended */
    struct call *held;                  /* stopped: its RULSW_NR_INTERRUPT call, or its own NtSuspendThread */
    int intr_sent, busy;                /* an interrupt on its way; an operation in flight */
    struct apc { struct apc *next; uint64_t routine, a[3]; } *apcs;
    struct op { struct op *next; int kind; uint32_t status; struct call *req; void *run; } *ops;  /* waiting for it to stop */
    struct cb *cbs;                     /* win32k's callbacks it is in, innermost first */
    uint16_t wow_fs;                    /* a 32-bit program's thread (0200): its fs selector, set at its start for */
    uint64_t wow_teb32;                 /* its TEB32 */
} thr[NTHREAD];

/* a callback in progress: the call it came from (its context, kept here
   and put back at f when it is over), what goes on after it */
struct cb {
    struct cb *next;
    uint64_t f;                         /* where the context goes back (above the callback's stack) */
    uint8_t ctx[CTX_SIZE];
    callback_k *k;
    void *state;
    int wow;                            /* (a 32-bit user32's: its result converted, nt_w32k32.c; wow_api, wow_tag for it) */
    uint32_t wow_api;
    uint64_t wow_tag;
};
enum { OP_GET, OP_SET, OP_TERM, OP_RUN, OP_SHOW };   /* (OP_SHOW: where it is, logged: SIGUSR2's dump) */

/* work in another process (remote_run): on one of its threads, held; the held call's own state kept aside */
struct rop {
    struct call *req;
    remote_fn *go;
    uint64_t v[12];
    void *p;
};

static struct thr *thread(int pid, int tid, int make)
{
    struct thr *free_one = 0;
    for (int i = 0; i < NTHREAD; i++) {
        if (thr[i].pid == pid && thr[i].tid == tid)
            return &thr[i];
        if (!thr[i].pid && !free_one)
            free_one = &thr[i];
    }
    if (!make || !free_one)
        return 0;
    memset(free_one, 0, sizeof *free_one);
    free_one->pid = pid;
    free_one->tid = tid;
    free_one->status = STATUS_PENDING;
    return free_one;
}

/* a thread handle (or -2, this thread) to its record */
static struct thr *thread_of_handle(struct call *c, uint64_t h)
{
    if (h == (uint64_t)-2)
        return thread(c->q.pid, c->q.tid, 1);
    struct handle *x = handle_get(c->q.pid, h, H_THREAD);
    return x ? thread(x->x[3] ? (int)x->x[3] : c->q.pid, (int)x->x[0], 1) : 0;
}

/* NtOpenThread(handle*, access, oa, CLIENT_ID*): a handle to a thread of the caller's own process (any thread
   Linux has in it), or of another NOT process's that NOT made (its record known); others: access denied, as
   NtOpenProcess. The thread found by its Linux id (Linux's ids are global: /proc/TID/status names its process);
   the CLIENT_ID's process, when given, must be that one (libuv, Node: 0195) */
void nt_open_thread(struct call *c)
{
    uint64_t cid[2] = { 0, 0 };
    if (!arg(c, 0) || !arg(c, 3) || peek(c->q.pid, arg(c, 3), cid, sizeof cid)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    int tid = (int)(cid[1] >> 2), tgid = 0;
    char p[64], l[128];
    snprintf(p, sizeof p, "/proc/%d/status", tid);
    FILE *f = tid > 0 ? fopen(p, "r") : 0;
    while (f && fgets(l, sizeof l, f))
        if (sscanf(l, "Tgid: %d", &tgid) == 1)
            break;
    if (f)
        fclose(f);
    if (!tgid || (cid[0] && cid[0] != NT_ID(tgid))) {
        done(c, 0xC000000Bu);           /* STATUS_INVALID_CID */
        return;
    }
    if (tgid != c->q.pid && !thread(tgid, tid, 0)) {
        done(c, STATUS_ACCESS_DENIED);
        return;
    }
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_THREAD, &h);
    if (!hv) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    h->x[0] = (uint64_t)tid;
    if (tgid != c->q.pid)
        h->x[3] = (uint64_t)tgid;
    h->access = (uint32_t)arg(c, 1);
    done(c, poke(c->q.pid, arg(c, 0), &hv, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

int thread_exited(int pid, uint64_t tid)
{
    struct thr *t = thread(pid, (int)tid, 0);
    return t && t->gone;
}

uint32_t thread_exit_status(int pid, uint64_t tid)
{
    struct thr *t = thread(pid, (int)tid, 0);
    return t ? t->status : STATUS_PENDING;
}

/* every thread's TEB, from its calls (a process's first thread is made by peload, not NtCreateThread: known
   only so): by tid, probed from tid's slot on (a slot cleared leaves no hole: lookups go the whole way) */

void thread_seen(int pid, int tid, uint64_t teb)
{
    int h = tid & (NSEEN - 1), empty = -1;
    for (int i = 0; i < SEEN_PROBE; i++) {
        int j = (h + i) & (NSEEN - 1);
        if (seen[j].tid == tid) {
            seen[j].pid = pid, seen[j].teb = teb;   /* (a tid used again) */
            return;
        }
        if (!seen[j].tid && empty < 0)
            empty = j;
    }
    int j = empty >= 0 ? empty : h;     /* (all taken: the first given up; it is NtCreateThread's or comes again) */
    seen[j].pid = pid, seen[j].tid = tid, seen[j].teb = teb;
}

static uint64_t seen_teb(int pid, int tid)
{
    for (int i = 0; i < SEEN_PROBE; i++) {
        int j = (tid + i) & (NSEEN - 1);
        if (seen[j].tid == tid && seen[j].pid == pid)
            return seen[j].teb;
    }
    return 0;
}

uint64_t thread_teb(int pid, uint64_t tid)
{
    struct thr *t = thread(pid, (int)tid, 0);
    return t && t->teb ? t->teb : seen_teb(pid, (int)tid);
}

static int task_alive(int pid, int tid)
{
    char p[48];
    snprintf(p, sizeof p, "/proc/%d/task/%d", pid, tid);
    return access(p, F_OK) == 0;
}

/* NtSetInformationProcess(ProcessTlsInformation, 35), ReplaceVector (ntdll's static TLS for a DLL loaded later,
   not/reactos/0022): PROCESS_TLS_INFORMATION at info: Flags, OperationType (1), ThreadDataCount, TlsVectorLength,
   then THREAD_TLS_INFORMATION's (Flags, NewTlsData, OldTlsData, ThreadId: 32 bytes). Each of the process's
   running threads gets one NewTlsData as its vector (TEB + 0x58), its old one's first TlsVectorLength entries
   copied into it first; OldTlsData and ThreadId said. ThreadDataCount comes back as the number given out (the
   first ones); more threads than that: STATUS_INFO_LENGTH_MISMATCH, ThreadDataCount the number needed, nothing
   done. A thread not started yet (no vector) is given one as well: LdrpAllocateTls replaces it then. */
uint32_t threads_tls_replace(int pid, uint64_t info, uint32_t len)
{
    uint32_t h[4];
    if (len < 16 || peek(pid, info, h, 16))
        return STATUS_INFO_LENGTH_MISMATCH;
    if (h[1] != 1)
        return 0xC00000BBu;             /* STATUS_NOT_SUPPORTED (ReplaceIndex: ntdll does not ask it) */
    uint32_t count = h[2], vlen = h[3];
    if (vlen > 65536 || len < 16 + (uint64_t)count * 32)
        return STATUS_INFO_LENGTH_MISMATCH;
    int tids[NTHREAD + 64], n = 0;
    uint64_t tebs[NTHREAD + 64];
    for (int i = 0; i < NTHREAD; i++)   /* (NtCreateThread's first: its TEB is sure; a tid used again included) */
        if (thr[i].pid == pid && !thr[i].gone && thr[i].teb && task_alive(pid, thr[i].tid))
            tids[n] = thr[i].tid, tebs[n++] = thr[i].teb;
    for (int i = 0; i < NSEEN && n < NTHREAD + 64; i++) {
        if (seen[i].pid != pid || !seen[i].tid || !seen[i].teb || !task_alive(pid, seen[i].tid))
            continue;
        int dup = 0;
        for (int k = 0; k < n && !dup; k++)
            dup = tids[k] == seen[i].tid;
        if (!dup)
            tids[n] = seen[i].tid, tebs[n++] = seen[i].teb;
    }
    if ((uint32_t)n > count) {
        uint32_t need = (uint32_t)n;
        poke(pid, info + 8, &need, 4);
        return STATUS_INFO_LENGTH_MISMATCH;
    }
    uint64_t *old = vlen ? malloc(vlen * 8) : 0;
    if (vlen && !old)
        return 0xC000009Au;             /* STATUS_INSUFFICIENT_RESOURCES */
    uint32_t given = 0;
    for (int k = 0; k < n; k++) {
        uint64_t at = info + 16 + (uint64_t)given * 32, nv, ov;
        if (peek(pid, at + 8, &nv, 8) || !nv || peek(pid, tebs[k] + 0x58, &ov, 8))
            continue;
        if (ov && vlen && (peek(pid, ov, old, vlen * 8) || poke(pid, nv, old, vlen * 8)))
            continue;                   /* (its old entries not read: the thread left as it was) */
        if (poke(pid, tebs[k] + 0x58, &nv, 8))
            continue;
        uint64_t t[2] = { ov, NT_ID(tids[k]) };
        poke(pid, at + 16, t, 16);
        given++;
        if (verbose)
            fprintf(stderr, "not:   tls: thread %d: vector %#llx (was %#llx, %u entries)\n", tids[k],
                    (unsigned long long)nv, (unsigned long long)ov, vlen);
    }
    free(old);
    poke(pid, info + 8, &given, 4);
    return STATUS_SUCCESS;
}

/* one of the process's threads still running, other than its first (pid's: 0 none) */
int thread_live_tid(int pid)
{
    for (int i = 0; i < NTHREAD; i++)
        if (thr[i].pid == pid && !thr[i].gone && thr[i].tid != pid)
            return thr[i].tid;
    return 0;
}

int thread_count(int pid)
{
    int n = 0;
    for (int i = 0; i < NTHREAD; i++)
        n += thr[i].pid == pid && !thr[i].gone;
    return n;
}

void threads_gone(int pid)
{
    for (int i = 0; i < NTHREAD; i++)
        if (thr[i].pid == pid) {
            while (thr[i].apcs) {
                struct apc *a = thr[i].apcs;
                thr[i].apcs = a->next;
                free(a);
            }
            while (thr[i].ops) {
                struct op *o = thr[i].ops;
                thr[i].ops = o->next;
                free(o);
            }
            while (thr[i].cbs) {
                struct cb *b = thr[i].cbs;
                thr[i].cbs = b->next;
                free(b->state);
                free(b);
            }
            if (thr[i].parked)
                unask(thr[i].parked);
            if (thr[i].held)
                unask(thr[i].held);
            free(thr[i].parked);
            free(thr[i].held);
            memset(&thr[i], 0, sizeof thr[i]);
        }
    for (int i = 0; i < 64; i++)
        if (ntdll_cache[i].pid == pid)
            ntdll_cache[i].pid = 0;
    for (int i = 0; i < NSEEN; i++)
        if (seen[i].pid == pid)
            seen[i].pid = seen[i].tid = 0, seen[i].teb = 0;
}

/* NtCreateThread(handle*, access, oa, process, clientid*, context*, initialteb*, suspended)
   p: the caller's CONTEXT, the INITIAL_TEB after it; v: 0 the TEB, 1 the frame, 2 the parking CONTEXT,
   3 suspended, 6 another process's (the call: one of its threads, held) */
/* NtCreateThread's answer: the caller's, or (v[6]: made on a thread of another process, remote_run) the requester's */
static void ct_done(struct call *c, uint32_t st)
{
    if (!c->v[6]) {
        done(c, st);
        return;
    }
    struct call *rq = remote_req(c);
    int internal = c->v[6] == 2;
    remote_end(c);
    if (internal) {                     /* (NOT's own: thread_inject's; nobody to answer) */
        if (st && verbose)
            fprintf(stderr, "not: a thread of NOT's in %d not made: %#x\n", c->q.pid, st);
        free(rq);
    } else
        done(rq, st);
}

static void created(struct call *c, int64_t r)
{
    if (r < 0) {
        free(c->p);
        ct_done(c, from_errno(r));
        return;
    }
    int tid = (int)r;
    struct thr *t = thread(c->q.pid, tid, 1);
    struct call *rq = c->v[6] ? remote_req(c) : c;  /* (the requester: another process's thread made) */
    struct handle *h = 0;
    free(c->p);
    c->p = 0;
    if (t && c->v[6] == 2) {            /* (NOT's own: no handle, nobody's client id to fill) */
        t->suspend = 0;
        t->frame = c->v[1];
        t->teb = c->v[0];
        uint64_t id[2] = { NT_ID(c->q.pid), NT_ID(tid) };
        poke(c->q.pid, c->v[0] + 0x40, id, 16);
        poke(c->q.pid, c->v[0] + 0x7D8, id, 16);
        if (c->v[7]) {                  /* (a WoW64 one, 0225: its TEB32's ids and segments, as below) */
            uint32_t id32[2] = { (uint32_t)id[0], (uint32_t)id[1] };
            t->wow_fs = (uint16_t)c->v[8];
            t->wow_teb32 = c->v[0] + 0x4000;
            poke(c->q.pid, c->v[0] + 0x4000 + 0x20, id32, 8);
            poke(c->q.pid, c->v[0] + 0x4000 + 0x6B4, id32, 8);
        }
        if (verbose)
            fprintf(stderr, "not:   thread %d made by NOT%s\n", tid, c->v[7] ? " (32-bit)" : "");
        ct_done(c, STATUS_SUCCESS);
        return;
    }
    uint64_t hv = handle_new(rq->q.pid, H_THREAD, &h);
    if (!t || !hv) {
        ct_done(c, STATUS_INSUFFICIENT_RESOURCES);    /* (the thread is parked for good: rare) */
        return;
    }
    t->suspend = (int)c->v[3];
    t->frame = c->v[1];
    t->teb = c->v[0];
    t->wow_fs = c->v[7] ? (uint16_t)c->v[8] : 0;
    t->wow_teb32 = c->v[7] ? c->v[0] + 0x4000 : 0;
    h->x[0] = (uint64_t)tid;
    if (rq != c)
        h->x[3] = (uint64_t)c->q.pid;
    uint64_t id[2] = { NT_ID(c->q.pid), NT_ID(tid) };
    poke(c->q.pid, c->v[0] + 0x40, id, 16);            /* ClientId */
    poke(c->q.pid, c->v[0] + 0x7D8, id, 16);           /* RealClientId */
    uint32_t id32[2] = { (uint32_t)id[0], (uint32_t)id[1] };
    if (c->v[7]) {                      /* (a 32-bit program's: its TEB32's ClientId, RealClientId too) */
        poke(c->q.pid, c->v[0] + 0x4000 + 0x20, id32, 8);
        poke(c->q.pid, c->v[0] + 0x4000 + 0x6B4, id32, 8);
    }
    if (arg(rq, 4))
        rq->wow ? poke(rq->q.pid, arg(rq, 4), id32, 8) : poke(rq->q.pid, arg(rq, 4), id, 16);
    if (verbose)
        fprintf(stderr, "not:   thread %d made%s%s\n", tid, t->suspend ? ", suspended" : "", c->v[7] ? " (32-bit)" : "");
    ct_done(c, poke(rq->q.pid, arg(rq, 0), &hv, rq->wow ? 4 : 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

/* (a 32-bit program's thread, 0200: its TEB32 at TEB+0x4000 and its CPU area at +0x5000, as peload makes the
   first thread's. ctx: the 64-bit start CONTEXT and INITIAL_TEB, then the caller's I386 CONTEXT and INITIAL_TEB32.
   The fs selector is the creator's (its CPU area's SegFs: each thread's slot is the same, its base its own TEB32) */
#define WOW_CTX32 (CTX_SIZE + 40)
static int wow_teb32(struct call *c, uint64_t teb, uint8_t *t, const uint8_t *ctx)
{
    const uint8_t *c32 = ctx + WOW_CTX32;
    const uint32_t *it32 = (const uint32_t *)(c32 + 0x2CC);
    int32_t off = 0;
    uint64_t cpu = 0;
    uint32_t peb32 = 0, fs = 0;
    if (peek(c->q.pid, c->q.teb + 0x180C, &off, 4) || !off || peek(c->q.pid, c->q.teb + off + 0x30, &peb32, 4) ||
        peek(c->q.pid, c->q.teb + 0x1488, &cpu, 8) || !cpu || peek(c->q.pid, cpu + 4 + 0x90, &fs, 4))
        return -1;
    uint8_t t32[0x1000] = { 0 };
    uint32_t b = (uint32_t)(teb + 0x4000);
    *(uint32_t *)(t32 + 0x000) = ~0u;               /* ExceptionList */
    *(uint32_t *)(t32 + 0x004) = it32[2];           /* StackBase, StackLimit */
    *(uint32_t *)(t32 + 0x008) = it32[3];
    *(uint32_t *)(t32 + 0x018) = b;                 /* Self */
    *(uint32_t *)(t32 + 0x020) = (uint32_t)NT_ID(c->q.pid);
    *(uint32_t *)(t32 + 0x030) = peb32;
    *(uint32_t *)(t32 + 0x0C4) = 0x409;             /* CurrentLocale */
    *(uint16_t *)(t32 + 0xBFA) = 261 * 2;           /* StaticUnicodeString */
    *(uint32_t *)(t32 + 0xBFC) = b + 0xC00;
    *(uint32_t *)(t32 + 0xE0C) = it32[4];           /* DeallocationStack */
    *(uint32_t *)(t32 + 0xF70) = (uint32_t)teb;     /* GdiBatchCount: the 64-bit TEB */
    *(uint32_t *)(t32 + 0xFDC) = (uint32_t)-0x4000; /* WowTebOffset */
    *(uint32_t *)(t + 0x180C) = 0x4000;
    *(uint64_t *)(t + 0x1488) = teb + 0x5000;       /* TlsSlots[WOW64_TLS_CPURESERVED] */
    uint8_t cp[4 + 0x2CC];
    memset(cp, 0, 4);
    *(uint16_t *)(cp + 2) = 0x14C;
    memcpy(cp + 4, c32, 0x2CC);
    uint8_t *x = cp + 4;
    *(uint32_t *)(x + 0x00) = 0x10027;
    *(uint32_t *)(x + 0x8C) = 0x2B, *(uint32_t *)(x + 0x90) = fs, *(uint32_t *)(x + 0x94) = 0x2B;
    *(uint32_t *)(x + 0x98) = 0x2B, *(uint32_t *)(x + 0xBC) = 0x23, *(uint32_t *)(x + 0xC8) = 0x2B;
    if (!*(uint32_t *)(x + 0xC0))
        *(uint32_t *)(x + 0xC0) = 0x202;
    if (!*(uint16_t *)(x + 0xCC))
        *(uint16_t *)(x + 0xCC) = 0x27F, *(uint32_t *)(x + 0xCC + 24) = 0x1F80;
    c->v[8] = fs;
    return poke(c->q.pid, teb + 0x4000, t32, sizeof t32) || poke(c->q.pid, teb + 0x5000, cp, sizeof cp);
}

static void teb_mapped(struct call *c, int64_t r)
{
    uint8_t *ctx = c->p;
    if (r < 0 && r > -4096) {
        free(ctx);
        ct_done(c, STATUS_NO_MEMORY);
        return;
    }
    uint64_t teb = (uint64_t)r, it[5];             /* INITIAL_TEB: OldStackBase, OldStackLimit, StackBase, StackLimit, AllocatedStackBase */
    c->v[0] = teb;
    memcpy(it, ctx + CTX_SIZE, sizeof it);
    if (verbose)
        fprintf(stderr, "not:   new thread: rip %#llx rsp %#llx, stack %#llx-%#llx\n", (unsigned long long)*(uint64_t *)(ctx + CTX_RIP),
                (unsigned long long)*(uint64_t *)(ctx + CTX_RSP), (unsigned long long)it[3], (unsigned long long)it[2]);
    uint64_t peb = peb_of(c), thunk = ntdll_sym(c, "LdrInitializeThunk"), apc = ntdll_sym(c, "KiUserApcDispatcher"),
             testalert = ntdll_sym(c, "NtTestAlert"), nbase = ntdll_base(c);
    uint8_t stub[32] = { 0 };
    int sc = -1;                        /* (its syscall's offset: 8 in ReactOS's stub, 0x12 in Windows 10's, 0093) */
    if (thunk && apc && testalert && !peek(c->q.pid, testalert, stub, sizeof stub))
        for (int k = 0; k + 1 < (int)sizeof stub && sc < 0; k++)
            if (stub[k] == 0x0F && stub[k + 1] == 0x05)
                sc = k;
    if (sc < 0) {
        fprintf(stderr, "not: NtCreateThread: ntdll's thread start not found\n");
        free(ctx);
        ct_done(c, STATUS_UNSUCCESSFUL);
        return;
    }
    /* the TEB */
    uint8_t *t = calloc(1, 0x2000);
    if (!t) {
        free(ctx);
        ct_done(c, STATUS_NO_MEMORY);
        return;
    }
    *(uint64_t *)(t + 0x08) = it[2];               /* StackBase */
    *(uint64_t *)(t + 0x10) = it[3];               /* StackLimit */
    {   /* kernel32's guard page under it (BaseCreateStack): NT's kernel moves StackLimit down when the stack
           touches it, NOT keeps no guard pages, and the page is plain memory here. Counted in from the start, so
           a stack that grows into it is still inside [StackLimit, StackBase), as RtlUnwindEx checks (0140:
           an exception's unwind on a new thread returned, its frames there). Below it the reserve faults, and
           exception() grows the stack and moves StackLimit. */
        uint8_t b;
        if (it[3] - 0x1000 >= it[4] && !peek(c->q.pid, it[3] - 0x1000, &b, 1))
            *(uint64_t *)(t + 0x10) = it[3] - 0x1000;
    }
    *(uint64_t *)(t + 0x30) = teb;                 /* Self */
    *(uint64_t *)(t + 0x40) = NT_ID(c->q.pid);  /* ClientId (the thread's id: once made) */
    *(uint64_t *)(t + 0x60) = peb;
    *(uint32_t *)(t + 0x108) = 0x409;              /* CurrentLocale */
    *(uint16_t *)(t + 0x125A) = 261 * 2;           /* StaticUnicodeString over StaticUnicodeBuffer */
    *(uint64_t *)(t + 0x1260) = teb + 0x1268;
    *(uint64_t *)(t + 0x1478) = it[4];             /* DeallocationStack */
    int bad = c->v[7] ? wow_teb32(c, teb, t, ctx) : 0;
    bad |= poke(c->q.pid, teb, t, 0x2000);
    free(t);
    /* NT's thread start: an APC to LdrInitializeThunk(0, ntdll's base, 0), the CONTEXT the caller gave
       to go on with afterwards (KiUserApcDispatcher's NtContinue) */
    /* (the kernel's home space below the start, as Windows' and ReactOS's KiInitializeContextThread take: the
       first frame's caller then reads a zero return address in the fresh stack, where an unwind stops, not the
       byte past the stack's top) */
    /* (only from an aligned start: the ISO's kernel32 gives StackBase - 0x28 itself, already as after a call; another
       0x28 off left the thread's stack 8 bytes off and its first movdqa to a stack slot faulted: spoolsv, 0111) */
    if (!(*(uint64_t *)(ctx + CTX_RSP) & 15))
        *(uint64_t *)(ctx + CTX_RSP) -= 5 * 8;
    /* (0200: kernel32's BaseInitializeContext gives CONTEXT_FULL, FLOATING_POINT in it, but sets MxCsr only:
       FltSave's x87 control word and MXCSR stay 0, every exception unmasked on the new thread, and VLC's Qt
       interface thread died of a 0xc0000090. NT starts a thread's FP state at its defaults; what is 0 here
       takes them) */
    if (*(uint32_t *)(ctx + CTX_FLAGS) & 8) {
        if (!*(uint32_t *)(ctx + 0x34))
            *(uint32_t *)(ctx + 0x34) = 0x1F80;
        if (!*(uint16_t *)(ctx + 0x100))
            *(uint16_t *)(ctx + 0x100) = 0x27F;                       /* FltSave.ControlWord */
        if (!*(uint32_t *)(ctx + 0x100 + 24))
            *(uint32_t *)(ctx + 0x100 + 24) = *(uint32_t *)(ctx + 0x34); /* FltSave.MxCsr */
    }
    uint64_t rsp = *(uint64_t *)(ctx + CTX_RSP), rip = *(uint64_t *)(ctx + CTX_RIP);
    uint64_t f = (rsp - APC_FRAME) & ~15ull;
    *(uint64_t *)(ctx + CTX_P1) = 0;
    *(uint64_t *)(ctx + CTX_P1 + 8) = nbase;
    *(uint64_t *)(ctx + CTX_P1 + 16) = 0;
    *(uint64_t *)(ctx + CTX_P1 + 24) = thunk;
    bad |= poke(c->q.pid, f, ctx, CTX_SIZE) || machine_frame(c, f + CTX_SIZE, rip, rsp);
    /* where the clone starts: parked on NtTestAlert's syscall, RULSW_NR_THREAD_START in eax,
       on to KiUserApcDispatcher (rsp the frame) when let go */
    uint8_t p[CTX_SIZE] = { 0 };
    *(uint32_t *)(p + CTX_FLAGS) = 0x100003;       /* CONTEXT_AMD64 | CONTROL | INTEGER */
    *(uint32_t *)(p + CTX_EFLAGS) = 0x202;
    *(uint64_t *)(p + CTX_RAX) = RULSW_NR_THREAD_START;
    *(uint64_t *)(p + CTX_RSP) = f;
    *(uint64_t *)(p + CTX_RIP) = testalert + (uint64_t)sc;
    uint64_t pa = (f - CTX_SIZE) & ~15ull;
    bad |= poke(c->q.pid, pa, p, sizeof p);
    if (bad) {
        free(ctx);
        ct_done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    c->v[1] = f;
    c->v[2] = pa;
    c->v[4] = apc;
    start_thread(c, pa, teb, created);
}

static void remote_thread_go(struct call *c, struct call *held)
{
    held->p = c->p;
    c->p = 0;
    held->v[3] = (uint8_t)arg(c, 7) != 0;
    held->v[6] = 1;
    held->v[7] = 0;
    delegate(held, teb_mapped, L_mmap, 0, 0x4000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, (uint64_t)-1, 0);
}

/* thread_inject: NOT starts a thread in a process (CONSRV's way: kernel32's console control routine on
   Ctrl+C): on one of its threads, a stack mapped, then as NtCreateThread with entry(param) as its CONTEXT;
   the routine ends with ExitThread (it must: its return address is 0) */
#define INJ_STACK (256 * 1024)
#define WOW_STACK64 (256 * 1024)
static void inj_stack(struct call *c, int64_t r)
{
    if (r < 0 && r > -4096) {
        ct_done(c, STATUS_NO_MEMORY);
        return;
    }
    struct call *rq = remote_req(c);
    uint8_t *ctx = calloc(1, CTX_SIZE + 40);
    if (!ctx) {
        ct_done(c, STATUS_NO_MEMORY);
        return;
    }
    uint64_t base = (uint64_t)r, top = base + INJ_STACK;
    *(uint32_t *)(ctx + CTX_FLAGS) = 0x100003;      /* CONTEXT_AMD64 | CONTROL | INTEGER */
    *(uint16_t *)(ctx + CTX_SEGCS) = 0x33;
    *(uint16_t *)(ctx + CTX_SEGSS) = 0x2B;
    *(uint32_t *)(ctx + CTX_EFLAGS) = 0x202;
    *(uint64_t *)(ctx + CTX_RCX) = rq->v[1];
    *(uint64_t *)(ctx + CTX_RSP) = top - 0x1000 - 8;    /* (as after a call: its home space above) */
    *(uint64_t *)(ctx + CTX_RIP) = rq->v[0];
    uint64_t it[5] = { 0, 0, top, base, base };     /* INITIAL_TEB */
    memcpy(ctx + CTX_SIZE, it, sizeof it);
    c->p = ctx;
    delegate(c, teb_mapped, L_mmap, 0, 0x4000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, (uint64_t)-1, 0);
}

/* a 32-bit program's (0225): kernel32's i386 routine on a WoW64 thread, as nt_wow64_create_thread's: its I386
   CONTEXT and INITIAL_TEB32, a 32-bit stack below 4 GiB with the routine's parameter (stdcall) and a 0 return */
static void wow_stack_mapped(struct call *c, int64_t r);
static void inj32_stack(struct call *c, int64_t r)
{
    if (r < 0 && r > -4096) {
        ct_done(c, STATUS_NO_MEMORY);
        return;
    }
    struct call *rq = remote_req(c);
    uint8_t *ctx = calloc(1, WOW_CTX32 + 0x2CC + 20);
    if (!ctx) {
        ct_done(c, STATUS_NO_MEMORY);
        return;
    }
    uint32_t base = (uint32_t)r, top = base + INJ_STACK, sp = top - 0x1000, frame[2] = { 0, (uint32_t)rq->v[1] };
    if (poke(c->q.pid, sp, frame, sizeof frame)) {
        free(ctx);
        ct_done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    uint8_t *x = ctx + WOW_CTX32;       /* (i386's CONTEXT) */
    *(uint32_t *)x = 0x10007;           /* CONTEXT_i386 | CONTROL | INTEGER | SEGMENTS */
    *(uint32_t *)(x + 0x8C) = 0x2B, *(uint32_t *)(x + 0x90) = 0x53;     /* SegGs, SegFs */
    *(uint32_t *)(x + 0x94) = 0x2B, *(uint32_t *)(x + 0x98) = 0x2B;     /* SegEs, SegDs */
    *(uint32_t *)(x + 0xB8) = (uint32_t)rq->v[0], *(uint32_t *)(x + 0xBC) = 0x23;   /* Eip, SegCs */
    *(uint32_t *)(x + 0xC0) = 0x202, *(uint32_t *)(x + 0xC4) = sp, *(uint32_t *)(x + 0xC8) = 0x2B; /* EFlags, Esp, SegSs */
    uint32_t it[5] = { 0, 0, top, base, base };     /* INITIAL_TEB32 */
    memcpy(x + 0x2CC, it, sizeof it);
    c->p = ctx;
    c->v[7] = 1;
    delegate(c, wow_stack_mapped, L_mmap, 0, WOW_STACK64, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
             (uint64_t)-1, 0);
}

static void inj_go(struct call *req, struct call *held)
{
    (void)req;
    int32_t wo = 0;                     /* (TEB's WowTebOffset: a 32-bit program's thread) */
    int wow = held->q.teb && !peek(held->q.pid, held->q.teb + 0x180C, &wo, 4) && wo;
    held->p = 0;
    held->v[3] = 0;
    held->v[6] = 2;
    held->v[7] = 0;
    delegate(held, wow ? inj32_stack : inj_stack, L_mmap, 0, INJ_STACK, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS | (wow ? MAP_32BIT : 0), (uint64_t)-1, 0);
}

int thread_inject(int pid, uint64_t entry, uint64_t param)
{
    struct call *rq = calloc(1, sizeof *rq);    /* (a requester of NOT's own: tag 0, answered by nobody) */
    if (!rq || !entry)
        return free(rq), 0;
    rq->v[0] = entry, rq->v[1] = param;
    remote_run(pid, rq, inj_go);
    return 1;
}

/* NtCreateThread from a 32-bit program (NtWow64Call kind 5, c->wow: ThreadHandle, access, attributes, process,
   ClientId, the I386 CONTEXT, INITIAL_TEB32, suspended). As Windows' kernel for WoW64: the thread's 64-bit side
   (wow64's) its own stack and TEB, below 4 GiB with the TEB32 and CPU area (wow_teb32); it starts as any (ntdll's
   LdrInitializeThunk, whose LdrpInit hands it to Wow64LdrpInitialize: ReactOS patch 0051) */
static void wow_stack_mapped(struct call *c, int64_t r)
{
    uint8_t *ctx = c->p;
    if (r < 0 && r > -4096) {
        free(ctx);
        ct_done(c, STATUS_NO_MEMORY);
        return;
    }
    uint64_t base = (uint64_t)r, top = base + WOW_STACK64;
    *(uint32_t *)(ctx + CTX_FLAGS) = 0x100003;      /* CONTEXT_AMD64 | CONTROL | INTEGER */
    *(uint16_t *)(ctx + CTX_SEGCS) = 0x33;
    *(uint16_t *)(ctx + CTX_SEGSS) = 0x2B;
    *(uint32_t *)(ctx + CTX_EFLAGS) = 0x202;
    *(uint64_t *)(ctx + CTX_RSP) = top - 0x100;
    *(uint64_t *)(ctx + CTX_RIP) = ntdll_sym(c, "RtlExitUserThread");    /* (wow64 never comes back: if it did) */
    uint64_t it[5] = { 0, 0, top, base, base };
    memcpy(ctx + CTX_SIZE, it, sizeof it);
    delegate(c, teb_mapped, L_mmap, 0, 0x6000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT,
             (uint64_t)-1, 0);
}

/* CreateRemoteThread from a 32-bit program: made by one of the other process's threads (held), as x64's; that
   process a WoW64 one too (as Wine's wow64: else access denied) */
static void remote_wow_go(struct call *c, struct call *held)
{
    int32_t off = 0;
    if (!held->q.teb || peek(held->q.pid, held->q.teb + 0x180C, &off, 4) || !off) {
        free(c->p);
        c->p = 0;
        held->v[6] = 1;
        ct_done(held, STATUS_ACCESS_DENIED);
        return;
    }
    held->p = c->p;
    c->p = 0;
    held->v[3] = (uint8_t)arg(c, 7) != 0;
    held->v[6] = 1;
    held->v[7] = 1;
    delegate(held, wow_stack_mapped, L_mmap, 0, WOW_STACK64, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
             (uint64_t)-1, 0);
}

void nt_wow64_create_thread(struct call *c)
{
    int other = 0;
    if (arg(c, 3) != (uint64_t)-1 && arg(c, 3) != 0xFFFFFFFFull) {    /* (another process's) */
        if (proc_create_thread(c))      /* (a process CreateProcess made, waiting: its first, nt_spawn.c) */
            return;
        if ((other = proc_handle_pid(c->q.pid, arg(c, 3))) == c->q.pid)
            other = 0;
        else if (!other) {
            done(c, STATUS_INVALID_HANDLE);
            return;
        }
    }
    uint8_t *ctx = calloc(1, WOW_CTX32 + 0x2CC + 20);
    if (!ctx || peek(c->q.pid, arg(c, 5), ctx + WOW_CTX32, 0x2CC) || peek(c->q.pid, arg(c, 6), ctx + WOW_CTX32 + 0x2CC, 20)) {
        free(ctx);
        done(c, ctx ? STATUS_ACCESS_VIOLATION : STATUS_NO_MEMORY);
        return;
    }
    thread(c->q.pid, c->q.tid, 1);
    c->p = ctx;
    if (other) {
        remote_run(other, c, remote_wow_go);
        return;
    }
    c->v[3] = (uint8_t)arg(c, 7) != 0;
    c->v[6] = 0;
    c->v[7] = 1;
    delegate(c, wow_stack_mapped, L_mmap, 0, WOW_STACK64, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
             (uint64_t)-1, 0);
}

void nt_create_thread(struct call *c)
{
    if (arg(c, 3) != (uint64_t)-1 && proc_create_thread(c))
        return;
    int other = 0;
    if (arg(c, 3) != (uint64_t)-1 && (other = proc_handle_pid(c->q.pid, arg(c, 3))) == c->q.pid)
        other = 0;
    else if (arg(c, 3) != (uint64_t)-1 && !other) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    uint8_t *ctx = malloc(CTX_SIZE + 40);
    if (!ctx || peek(c->q.pid, arg(c, 5), ctx, CTX_SIZE) || peek(c->q.pid, arg(c, 6), ctx + CTX_SIZE, 40)) {
        free(ctx);
        done(c, ctx ? STATUS_ACCESS_VIOLATION : STATUS_NO_MEMORY);
        return;
    }
    thread(c->q.pid, c->q.tid, 1);                 /* (the caller has a record too: counts) */
    if (other) {                                   /* (CreateRemoteThread: made by one of its threads) */
        c->p = ctx;
        remote_run(other, c, remote_thread_go);
        return;
    }
    c->p = ctx;
    c->v[3] = (uint8_t)arg(c, 7) != 0;
    c->v[6] = 0;
    c->v[7] = 0;
    delegate(c, teb_mapped, L_mmap, 0, 0x4000 /* (the TEB, NOT's scratch pages) */, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, (uint64_t)-1, 0);
}

/* the parked first call: on to KiUserApcDispatcher with the start frame */
static void let_go(struct thr *t)
{
    struct call *c = t->parked;
    t->parked = 0;
    uint64_t apc = ntdll_sym(c, "KiUserApcDispatcher");
    uint64_t j = (t->frame - CTX_SIZE - 0x10) & ~15ull;
    if (!apc || jump_ctx(c, j, apc, t->frame)) {
        fprintf(stderr, "not: thread %d: cannot start\n", t->tid);
        delegate(c, 0, 60 /* exit */, STATUS_UNSUCCESSFUL, 0, 0, 0, 0, 0);
        return;
    }
    cont(c, j);
}

static void thread_parked(struct call *c)
{
    struct thr *t = thread(c->q.pid, c->q.tid, 0);
    if (!t) {
        done(c, STATUS_UNSUCCESSFUL);
        return;
    }
    t->parked = c;
    if (!t->suspend)
        let_go(t);
}

static void wow_fs_set(struct call *c, int64_t r)
{
    if (r < 0)
        fprintf(stderr, "not: thread %d: its 32-bit fs not set (%lld)\n", c->q.tid, (long long)r);
    thread_parked(c);
}

/* RULSW_NR_THREAD_START: a new thread's first call (a 32-bit program's: its TEB32's slot set first, on it) */
void thread_start(struct call *c)
{
    struct thr *t = thread(c->q.pid, c->q.tid, 0);
    if (!t || !t->frame) {
        done(c, STATUS_UNSUCCESSFUL);
        return;
    }
    if (t->wow_fs) {
        uint32_t ud[4] = { t->wow_fs >> 3, (uint32_t)t->wow_teb32, 0xFFF, 0x41 };   /* user_desc: seg_32bit, useable */
        uint64_t at = scratch(c, 0, ud, sizeof ud);
        if (at) {
            delegate(c, wow_fs_set, 205 /* set_thread_area */, at, 0, 0, 0, 0, 0);
            return;
        }
    }
    thread_parked(c);
}

/* ---- another thread: operations once it is stopped ----

   Get or set its registers, or end it, when it is held: stopped by
   RULSW_INTERRUPT on its way back to user mode, or in its own
   NtSuspendThread; or before its start (on its start CONTEXT in memory);
   or in a wait NOT holds (on that call: kept busy meanwhile, so the wait
   is not answered under it). Else NOT interrupts it and the operations
   wait for it to come by. A thread held and not suspended goes on once
   its operations are done. */

static void run_ops(struct thr *t);

static void op_pop(struct thr *t, uint32_t st)
{
    struct op *o = t->ops;
    if (!o)
        return;
    t->ops = o->next;
    if (o->req)
        done(o->req, st);
    free(o);
}

static void op_done(struct call *c, int64_t r)
{
    struct thr *t = &thr[c->v[11]];
    int pid = t->pid;
    unask(c);
    c->busy = 0;
    t->busy = 0;
    op_pop(t, r < 0 ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
    run_ops(t);
    waits_wake(pid);
    if (t->pid && !t->held && apc_pending(pid, t->tid)) {
        struct call *w = waits_take(pid, t->tid);
        if (w)
            apc_deliver(w, STATUS_USER_APC);
    }
}

/* the CONTEXT at src (the requester's) into the start CONTEXT at dst, the parts its flags name */
static int ctx_merge(struct call *c, uint64_t dst, uint64_t src)
{
    uint8_t a[CTX_SIZE], b[CTX_SIZE];
    if (peek(c->q.pid, dst, a, sizeof a) || peek(c->q.pid, src, b, sizeof b))
        return -1;
    uint32_t f = *(uint32_t *)(b + CTX_FLAGS);
    if (f & 1) {                        /* CONTROL: SegCs, EFlags, Rsp, Rip */
        memcpy(a + CTX_SEGCS, b + CTX_SEGCS, 2);
        memcpy(a + CTX_EFLAGS, b + CTX_EFLAGS, 4);
        memcpy(a + CTX_RSP, b + CTX_RSP, 8);
        memcpy(a + CTX_RIP, b + CTX_RIP, 8);
    }
    if (f & 2) {                        /* INTEGER: rax..r15 but rsp */
        memcpy(a + CTX_RAX, b + CTX_RAX, CTX_RSP - CTX_RAX);
        memcpy(a + CTX_RSP + 8, b + CTX_RSP + 8, CTX_RIP - CTX_RSP - 8);
    }
    if (f & 8) {                        /* FLOATING_POINT: MxCsr, the FXSAVE area */
        memcpy(a + 0x34, b + 0x34, 4);
        memcpy(a + 0x100, b + 0x100, 512);
    }
    return poke(c->q.pid, dst, a, sizeof a);
}

static void end_thread(struct thr *t, struct call *on, uint32_t status)
{
    t->gone = 1;
    t->status = status;
    if (verbose)
        fprintf(stderr, "not:   thread %d ended (%#x)\n", t->tid, status);
    delegate(on, 0, 60 /* exit: that thread */, status, 0, 0, 0, 0, 0);
    while (t->ops)
        op_pop(t, 0xC000004Bu);         /* STATUS_THREAD_IS_TERMINATING */
}

static void op_add(struct thr *t, int kind, struct call *req, uint32_t status);
static uint64_t show_at[NTHREAD];       /* (OP_SHOW: where its CONTEXT was put, in its process) */

/* OP_SHOW's CONTEXT got: the thread's rip, rsp and registers, its modules, the top of its stack (a thread that
   spins in user mode, no call of NOT's in sight: where; tools/unwind.py walks the stack) */
static void op_show_done(struct call *c, int64_t r)
{
    struct thr *t = &thr[c->v[11]];
    uint8_t ctx[CTX_SIZE];
    if (r >= 0 && !peek(c->q.pid, show_at[t - thr], ctx, sizeof ctx)) {
        uint64_t rip = *(const uint64_t *)(ctx + CTX_RIP), sp = *(const uint64_t *)(ctx + CTX_RSP), st[16];
        fprintf(stderr, "not: dump: thread %d/%d at rip %#llx rsp %#llx\n", t->pid, t->tid,
                (unsigned long long)rip, (unsigned long long)sp);
        fprintf(stderr, "not:   stackdump %#llx %#llx regs", (unsigned long long)rip, (unsigned long long)sp);
        for (int i = 0; i < 16; i++)
            fprintf(stderr, " %llx", *(const unsigned long long *)(ctx + 0x78 + 8 * i));
        fprintf(stderr, "\n");
        modules_dump(c);
        for (uint64_t o = 0; o < 0x2000; o += sizeof st) {
            if (peek(c->q.pid, sp + o, st, sizeof st))
                break;
            fprintf(stderr, "not:   stackdump+%#llx", (unsigned long long)o);
            for (int i = 0; i < 16; i++)
                fprintf(stderr, " %llx", (unsigned long long)st[i]);
            fprintf(stderr, "\n");
        }
    } else
        fprintf(stderr, "not: dump: thread %d/%d: its context not got (%lld)\n", t->pid, t->tid, (long long)r);
    op_done(c, r);
}

/* SIGUSR2's dump: every live thread's whereabouts (OP_SHOW), as each one stops */
void threads_show(void)
{
    for (int i = 0; i < NTHREAD; i++)
        if (thr[i].pid && !thr[i].gone && kill(thr[i].pid, 0) == 0)
            op_add(&thr[i], OP_SHOW, 0, 0);
}

static void run_ops(struct thr *t)
{
    while (t->ops && !t->busy) {
        struct op *o = t->ops;
        uint64_t addr = o->req ? arg(o->req, 1) : 0;
        if (t->parked && t->frame && o->kind != OP_RUN) {    /* not started: its start CONTEXT */
            uint8_t ctx[CTX_SIZE];
            uint32_t st = STATUS_SUCCESS;
            if (o->kind == OP_GET)
                st = peek(t->pid, t->frame, ctx, sizeof ctx) || poke(t->pid, addr, ctx, sizeof ctx)
                     ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS;
            else if (o->kind == OP_SET)
                st = ctx_merge(o->req, t->frame, addr) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS;
            else if (o->kind == OP_SHOW)
                fprintf(stderr, "not: dump: thread %d/%d: not started\n", t->pid, t->tid);
            else {
                struct call *pc = t->parked;
                t->parked = 0;
                uint32_t status = o->status;
                op_pop(t, STATUS_SUCCESS);
                end_thread(t, pc, status);
                waits_wake(t->pid);
                return;
            }
            op_pop(t, st);
            continue;
        }
        struct call *tc = t->held ? t->held : o->kind == OP_RUN && t->parked && t->frame ? t->parked : 0;
        int waiting = 0;
        if (!tc && (tc = waits_find(t->pid, t->tid)))
            waiting = 1;
        if (!tc) {                      /* running (or in a Linux call): stop it */
            if (!t->intr_sent) {
                t->intr_sent = 1;
                interrupt(t->tid);
            }
            return;
        }
        if (o->kind == OP_RUN) {        /* (its Linux calls delegated on tc, the requester answered by go's end) */
            struct rop *ro = o->run;
            o->run = 0;
            o->req = 0;
            t->busy = 1;
            tc->busy = 1;
            memcpy(ro->v, tc->v, sizeof ro->v);
            ro->p = tc->p;
            tc->p = 0;
            tc->v[11] = (uint64_t)(t - thr);
            tc->v[10] = (uint64_t)(uintptr_t)ro;
            ro->go(ro->req, tc);
            return;
        }
        if (o->kind == OP_TERM) {
            uint32_t status = o->status;
            if (waiting)
                waits_remove(tc);
            else
                t->held = 0;
            op_pop(t, STATUS_SUCCESS);
            end_thread(t, tc, status);
            waits_wake(t->pid);
            return;
        }
        t->busy = 1;
        tc->busy = 1;
        tc->v[11] = (uint64_t)(t - thr);
        if (o->kind == OP_SHOW) {
            static uint8_t full[CTX_SIZE];
            *(uint32_t *)(full + CTX_FLAGS) = 0x10000B;     /* CONTEXT_FULL */
            show_at[t - thr] = scratch(tc, 1, full, sizeof full);
            if (show_at[t - thr])
                get_context(tc, show_at[t - thr], op_show_done);
            else
                op_done(tc, -1);
        } else if (o->kind == OP_GET)
            get_context(tc, addr, op_done);
        else
            set_context(tc, addr, op_done);
        return;
    }
    if (!t->ops && !t->busy && t->held && !t->suspend) {   /* nothing more: it goes on */
        struct call *h = t->held;
        t->held = 0;
        done(h, STATUS_SUCCESS);
    }
}

static void op_add(struct thr *t, int kind, struct call *req, uint32_t status)
{
    struct op *o = calloc(1, sizeof *o), **e = &t->ops;
    if (!o) {
        if (req)
            done(req, STATUS_NO_MEMORY);
        return;
    }
    o->kind = kind;
    o->req = req;
    o->status = status;
    while (*e)
        e = &(*e)->next;
    *e = o;
    run_ops(t);
}

/* the requester of the work running on held (remote_run) */
struct call *remote_req(struct call *held)
{
    return ((struct rop *)(uintptr_t)held->v[10])->req;
}

/* that work done: the held call's state back, the thread on as it was */
void remote_end(struct call *held)
{
    struct rop *ro = (struct rop *)(uintptr_t)held->v[10];
    uint64_t idx = held->v[11];
    memcpy(held->v, ro->v, sizeof ro->v);
    held->p = ro->p;
    free(ro);
    held->v[11] = idx;
    op_done(held, 0);                   /* (v[11] stays the thread's index, as get_context leaves it) */
}

/* go(req, held) on a thread of pid once it is held (one waiting in NOT first; else one interrupted) */
void remote_run(int pid, struct call *req, remote_fn *go)
{
    struct thr *pick = 0;
    for (int i = 0; i < NTHREAD; i++) {
        struct thr *t = &thr[i];
        if (t->pid != pid || t->gone || (t->parked && t->frame))
            continue;
        if (t->held || waits_find(pid, t->tid)) {
            pick = t;
            break;
        }
        if (!pick)
            pick = t;
    }
    if (!pick && process_alive(pid))
        pick = thread(pid, pid, 1);     /* (its first thread, not known here yet) */
    struct rop *ro = pick ? calloc(1, sizeof *ro) : 0;
    struct op *o = ro ? calloc(1, sizeof *o) : 0;
    if (!o) {
        free(ro);
        done(req, pick ? STATUS_NO_MEMORY : 0xC000010Au /* STATUS_PROCESS_IS_TERMINATING */);
        return;
    }
    ro->req = req;
    ro->go = go;
    o->kind = OP_RUN;
    o->run = ro;
    o->req = req;                       /* (the thread ending first: answered so) */
    struct op **e = &pick->ops;
    while (*e)
        e = &(*e)->next;
    *e = o;
    run_ops(pick);
}

void thread_forget(struct call *c)
{
    for (int i = 0; i < NTHREAD; i++) {
        if (thr[i].held == c) {
            thr[i].held = 0;
            thr[i].busy = 0;
        }
        if (thr[i].parked == c)
            thr[i].parked = 0;
    }
}

/* RULSW_NR_INTERRUPT: a thread NOT stopped comes by */
void thread_interrupted(struct call *c)
{
    struct thr *t = thread(c->q.pid, c->q.tid, 1);
    if (!t || t->gone) {
        done(c, STATUS_SUCCESS);
        return;
    }
    t->intr_sent = 0;
    t->held = c;
    run_ops(t);
}

/* NtResumeThread(handle, prev*), NtSuspendThread(handle, prev*) */
void nt_resume_thread(struct call *c)
{
    if (proc_resume(c))                 /* (a process's first thread: the process starts) */
        return;
    struct thr *t = thread_of_handle(c, arg(c, 0));
    if (!t) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    uint32_t prev = (uint32_t)t->suspend;
    if (t->suspend > 0)
        t->suspend--;
    if (arg(c, 1))
        poke(c->q.pid, arg(c, 1), &prev, 4);
    done(c, STATUS_SUCCESS);
    if (t->suspend)
        return;
    if (t->parked)
        let_go(t);
    else
        run_ops(t);                     /* (held and nothing to do: it goes on) */
}

void nt_suspend_thread(struct call *c)
{
    struct thr *t = thread_of_handle(c, arg(c, 0));
    if (!t || t->gone) {
        done(c, t ? 0xC000004Bu : STATUS_INVALID_HANDLE);
        return;
    }
    uint32_t prev = (uint32_t)t->suspend++;
    if (arg(c, 1))
        poke(c->q.pid, arg(c, 1), &prev, 4);
    if (t->tid == c->q.tid) {           /* itself: this call is where it stays, until resumed */
        t->held = c;
        return;
    }
    done(c, STATUS_SUCCESS);
    if (!t->parked && !t->held && !t->intr_sent && !waits_find(t->pid, t->tid)) {
        t->intr_sent = 1;               /* (running: stopped at the next tick; a wait: after it) */
        interrupt(t->tid);
    }
}

/* NtTerminateThread(handle, status): this thread (0 or -2), or another */
void nt_terminate_thread(struct call *c)
{
    struct thr *t = arg(c, 0) ? thread_of_handle(c, arg(c, 0)) : thread(c->q.pid, c->q.tid, 1);
    if (!t) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if (t->gone) {
        done(c, STATUS_SUCCESS);
        return;
    }
    if (t->tid != c->q.tid) {
        op_add(t, OP_TERM, c, (uint32_t)arg(c, 1));
        return;
    }
    t->gone = 1;
    t->status = (uint32_t)arg(c, 1);
    int pid = c->q.pid;
    if (thread_count(pid) == 0) {               /* the last one: the process ends (as NT) */
        process_gone(pid);
        delegate(c, 0, L_exit_group, t->status, 0, 0, 0, 0, 0);
        return;
    }
    delegate(c, 0, 60 /* exit: this thread */, t->status, 0, 0, 0, 0, 0);
    waits_wake(pid);
}

/* NtTerminateProcess(0, status): every thread of the process but the caller */
void threads_end_others(struct call *c, uint32_t status)
{
    thread(c->q.pid, c->q.tid, 1);
    for (int i = 0; i < NTHREAD; i++)
        if (thr[i].pid == c->q.pid && thr[i].tid != c->q.tid && !thr[i].gone)
            op_add(&thr[i], OP_TERM, 0, status);
}

/* ---- NtContinue, APCs, NtGetContextThread ---- */

int apc_pending(int pid, int tid)
{
    struct thr *t = thread(pid, tid, 0);
    return t && t->apcs;
}

/* the APC's frame at f: the CONTEXT there is where the thread goes after;
   P1-P4Home the routine's three arguments and the routine */
static void apc_into(struct call *c, uint64_t f)
{
    struct thr *t = thread(c->q.pid, c->q.tid, 0);
    struct apc *a = t ? t->apcs : 0;
    uint64_t disp = ntdll_sym(c, "KiUserApcDispatcher"), rip = 0, rsp = 0;
    if (!a || !disp) {
        done(c, STATUS_UNSUCCESSFUL);
        return;
    }
    t->apcs = a->next;
    uint64_t p[4] = { a->a[0], a->a[1], a->a[2], a->routine };
    free(a);
    peek(c->q.pid, f + CTX_RIP, &rip, 8);
    peek(c->q.pid, f + CTX_RSP, &rsp, 8);
    uint64_t j = (f - CTX_SIZE - 0x10) & ~15ull;
    if (poke(c->q.pid, f + CTX_P1, p, sizeof p) || machine_frame(c, f + CTX_SIZE, rip, rsp) ||
        jump_ctx(c, j, disp, f)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    cont(c, j);
}

/* v: 0 the status the interrupted call returns, 1 the frame */
static void apc_saved(struct call *c, int64_t r)
{
    if (r < 0) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    uint64_t rax = (uint32_t)c->v[0];
    poke(c->q.pid, c->v[1] + CTX_RAX, &rax, 8);
    apc_into(c, c->v[1]);
}

void apc_deliver(struct call *c, uint32_t status)
{
    c->v[0] = status;
    c->v[1] = (c->q.rsp - APC_FRAME) & ~15ull;
    get_context(c, c->v[1], apc_saved);
}

/* NtContinue(context*, test alert) */
void nt_continue(struct call *c)
{
    if ((uint8_t)arg(c, 1) && apc_pending(c->q.pid, c->q.tid)) {
        /* the next APC first; the frame holds the context to go on with */
        uint8_t ctx[CTX_SIZE];
        if (peek(c->q.pid, arg(c, 0), ctx, sizeof ctx)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
        uint64_t f = (*(uint64_t *)(ctx + CTX_RSP) - APC_FRAME) & ~15ull;
        if (f + APC_FRAME > arg(c, 0) && f < arg(c, 0) + CTX_SIZE)
            f = (arg(c, 0) - APC_FRAME) & ~15ull;   /* (not over the context it reads from) */
        if (poke(c->q.pid, f, ctx, sizeof ctx)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
        apc_into(c, f);
        return;
    }
    cont(c, arg(c, 0));
}

/* NtQueueApcThread(thread, routine, arg1, arg2, arg3) */
static int apc_add(struct thr *t, uint64_t routine, uint64_t a0, uint64_t a1, uint64_t a2)
{
    struct apc *a = malloc(sizeof *a);
    if (!a)
        return -1;
    a->next = 0;
    a->routine = routine;
    a->a[0] = a0;
    a->a[1] = a1;
    a->a[2] = a2;
    struct apc **e = &t->apcs;
    while (*e)
        e = &(*e)->next;
    *e = a;
    return 0;
}

/* an APC from NOT (a timer's): queued; an alertable waiter woken to run it */
void apc_queue(int pid, int tid, uint64_t routine, uint64_t a0, uint64_t a1, uint64_t a2)
{
    struct thr *t = thread(pid, tid, process_alive(pid));
    if (!t || t->gone || apc_add(t, routine, a0, a1, a2))
        return;
    struct call *w = waits_take(pid, tid);
    if (w)
        apc_deliver(w, STATUS_USER_APC);
}

void nt_queue_apc_thread(struct call *c)
{
    struct thr *t = thread_of_handle(c, arg(c, 0));
    if (!t || apc_add(t, arg(c, 1), arg(c, 2), arg(c, 3), arg(c, 4))) {
        done(c, t ? STATUS_NO_MEMORY : STATUS_INVALID_HANDLE);
        return;
    }
    int pid = c->q.pid, tid = t->tid;
    done(c, STATUS_SUCCESS);
    struct call *w = waits_take(pid, tid);      /* in an alertable wait: it ends, the APC runs */
    if (w)
        apc_deliver(w, STATUS_USER_APC);
}

/* NtTestAlert(): the APCs queued run now */
void nt_test_alert(struct call *c)
{
    if (apc_pending(c->q.pid, c->q.tid))
        apc_deliver(c, STATUS_SUCCESS);
    else
        done(c, STATUS_SUCCESS);
}

void nt_alert_thread(struct call *c)
{
    done(c, thread_of_handle(c, arg(c, 0)) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE);
}

/* NtGetContextThread(thread, context*), NtSetContextThread(thread, context*) */
static void got_context(struct call *c, int64_t r)
{
    done(c, r < 0 ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

void nt_get_context_thread(struct call *c)
{
    struct thr *t = thread_of_handle(c, arg(c, 0));
    if (!t || t->gone) {
        done(c, t ? 0xC000004Bu : STATUS_INVALID_HANDLE);
        return;
    }
    if (t->tid == c->q.tid)
        get_context(c, arg(c, 1), got_context);
    else
        op_add(t, OP_GET, c, 0);
}

void nt_set_context_thread(struct call *c)
{
    struct thr *t = thread_of_handle(c, arg(c, 0));
    if (!t || t->gone) {
        done(c, t ? 0xC000004Bu : STATUS_INVALID_HANDLE);
        return;
    }
    if (t->tid == c->q.tid)
        cont(c, arg(c, 1));             /* (itself: on from that context, as NtContinue) */
    else
        op_add(t, OP_SET, c, 0);
}

/* ---- win32k's callbacks into user mode (NT's KeUserModeCallback) ----

   The thread, in a call of win32k's, runs PEB->KernelCallbackTable[api]
   (user32's apfnDispatch) through ntdll's KiUserCallbackDispatcher: below
   its stack pointer the call's context (a copy kept by NOT: put back when
   the callback is over), the argument buffer, and the UCALLOUT_FRAME
   (P1-P4Home, Buffer, Length, ApiNumber, MACHINE_FRAME) the dispatcher
   starts on. It ends with NtCallbackReturn(result, length, status): a call
   of its own, which hands the result to what the first call does next
   (k); that one ends the first call (callback_finish: its context back,
   with the value in rax) or calls back again (on the same context). A
   callback may itself make win32k calls that call back: one stack each
   thread. */

#define UCALLOUT_SIZE 0x58
#define CB_MAGIC 0xCA11BAC4ull          /* (c->v[11]: c is an NtCallbackReturn, c->p its callback) */

static void cb_run2(struct call *c, struct cb *b, uint32_t api, const void *buf, uint32_t len);
static void cb_run(struct call *c, struct cb *b, uint32_t api, const void *buf, uint32_t len)
{
    uint8_t *b32 = 0;
    uint32_t l32 = 0;
    b->wow = 0;
    if (w32k_wow(c->q.pid)) {           /* (what the call has changed so far, there for the 32-bit code it runs) */
        gdi_wow_out(c->q.pid);
        w32k32_mirror();
    }
    if (w32k_wow(c->q.pid) && !w32k32_cb_args(api, buf, len, &b32, &l32, &b->wow_tag)) {
        b->wow = 1, b->wow_api = api;
        buf = b32, len = l32;
    }
    cb_run2(c, b, api, buf, len);
    free(b32);
}

static void cb_run2(struct call *c, struct cb *b, uint32_t api, const void *buf, uint32_t len)
{
    uint64_t disp = ntdll_sym(c, "KiUserCallbackDispatcher");
    uint64_t rip = *(uint64_t *)(b->ctx + CTX_RIP), rsp = *(uint64_t *)(b->ctx + CTX_RSP);
    uint64_t at = (b->f - len) & ~15ull;
    uint64_t fr = (at - UCALLOUT_SIZE) & ~15ull;
    uint64_t j = (fr - CTX_SIZE) & ~15ull;
    struct { uint64_t p[4], buffer; uint32_t length, api; } h = { { 0 }, at, len, api };
    struct thr *t = thread(c->q.pid, c->q.tid, 1);
    if (!disp || !t || (len && poke(c->q.pid, at, buf, len)) || poke(c->q.pid, fr, &h, sizeof h) ||
        machine_frame(c, fr + 0x30, rip, rsp) || jump_ctx(c, j, disp, fr)) {
        uint64_t lim = 0, bot = 0;
        peek(c->q.pid, c->q.teb + 0x10, &lim, 8);
        peek(c->q.pid, c->q.teb + 0x1478, &bot, 8);
        fprintf(stderr, "not: %d/%d: callback %u: no room or no dispatcher (frame %#llx, len %u, stack %#llx..%#llx)\n",
                c->q.pid, c->q.tid, api, (unsigned long long)j, len, (unsigned long long)bot, (unsigned long long)lim);
        /* (the first call fails) */
        *(uint64_t *)(b->ctx + CTX_RAX) = STATUS_UNSUCCESSFUL;
        if (!poke(c->q.pid, b->f, b->ctx, CTX_SIZE))
            cont(c, b->f);
        else
            done(c, STATUS_UNSUCCESSFUL);
        free(b->state);
        free(b);
        return;
    }
    b->next = t->cbs;
    t->cbs = b;
    if (verbose)
        fprintf(stderr, "not:   callback %u (%u bytes)\n", api, len);
    cont(c, j);
}

/* (the first call's context saved at v[0]: kept, and on) v: 1 api, 2 len; p: the buffer, then the cb */
static void cb_saved(struct call *c, int64_t r)
{
    struct cb *b = c->p;
    uint8_t *buf = (uint8_t *)(b + 1);
    if (r < 0 || peek(c->q.pid, b->f, b->ctx, CTX_SIZE)) {
        free(b->state);
        free(b);
        done(c, STATUS_UNSUCCESSFUL);
        return;
    }
    c->p = 0;
    struct cb *nb = malloc(sizeof *nb);
    if (!nb) {
        free(b->state);
        free(b);
        done(c, STATUS_NO_MEMORY);
        return;
    }
    memcpy(nb, b, sizeof *nb);
    cb_run(c, nb, (uint32_t)c->v[1], buf, (uint32_t)c->v[2]);
    free(b);
}

/* (the stack grown for it: StackLimit there, on to the context) */
static void cb_grown(struct call *c, int64_t r)
{
    struct cb *b = c->p;
    if (r < 0) {
        free(b->state);
        free(b);
        c->p = 0;
        done(c, STATUS_UNSUCCESSFUL);
        return;
    }
    poke(c->q.pid, c->q.teb + 0x10, &c->v[3], 8);
    get_context(c, b->f, cb_saved);
}

void user_callback(struct call *c, uint32_t api, const void *buf, uint32_t len, callback_k *k, void *state)
{
    if (c->v[11] == CB_MAGIC && c->p) {   /* again, from the same call: its context as it is */
        struct cb *b = c->p;
        c->p = 0;
        c->v[11] = 0;
        b->k = k;
        b->state = state;
        cb_run(c, b, api, buf, len);
        return;
    }
    struct cb *b = malloc(sizeof *b + len);
    if (!b) {
        free(state);
        done(c, STATUS_NO_MEMORY);
        return;
    }
    memset(b, 0, sizeof *b);
    b->k = k;
    b->state = state;
    b->f = (c->q.rsp - CTX_SIZE) & ~15ull;
    memcpy(b + 1, buf, len);
    c->p = b;
    c->v[1] = api;
    c->v[2] = len;
    /* its stack committed down to what the callback's frames need (the context twice, the buffer, the
       UCALLOUT_FRAME) and 16 KiB for the callback: NOT's writes there do not fault into the stack's growth as
       the thread's own do */
    uint64_t limit = 0, bottom = 0, low = (c->q.rsp - 2 * CTX_SIZE - len - UCALLOUT_SIZE - 0x4000) & ~0xFFFull;
    if (c->q.teb) {
        peek(c->q.pid, c->q.teb + 0x10, &limit, 8);
        peek(c->q.pid, c->q.teb + 0x1478, &bottom, 8);
    }
    if (bottom && low < limit && c->q.rsp > bottom && c->q.rsp <= limit + 0x10000) {
        if (low < bottom)
            low = bottom;
        c->v[3] = low;
        delegate(c, cb_grown, L_mprotect, low, limit - low, PROT_READ | PROT_WRITE, 0, 0, 0);
        return;
    }
    get_context(c, b->f, cb_saved);
}

/* the running callback's state (0: none, or no callback) */
void *callback_state(struct call *c)
{
    struct cb *b = c->v[11] == CB_MAGIC ? c->p : 0;
    return b ? b->state : 0;
}

/* the running callback's state now st (the one before freed, unless it is st) */
void callback_state_set(struct call *c, void *st)
{
    struct cb *b = c->v[11] == CB_MAGIC ? c->p : 0;
    if (b) {
        if (b->state != st)
            free(b->state);
        b->state = st;
    }
}

/* the running callback's state freed (a chained operation's next step: its own state follows) */
void callback_state_drop(struct call *c)
{
    struct cb *b = c->v[11] == CB_MAGIC ? c->p : 0;
    if (b) {
        free(b->state);
        b->state = 0;
    }
}

/* c an NtCallbackReturn standing in for the call a callback came from */
int callback_depth(int pid, int tid)    /* (the thread's callbacks running: nt_w32k32.c's overlays) */
{
    struct thr *t = thread(pid, tid, 0);
    int n = 0;
    for (struct cb *b = t ? t->cbs : 0; b; b = b->next)
        n++;
    return n;
}

int callback_running(struct call *c)
{
    return c->v[11] == CB_MAGIC && c->p;
}

void callback_finish(struct call *c, uint64_t value)
{
    struct cb *b = c->v[11] == CB_MAGIC ? c->p : 0;
    c->p = 0;
    c->v[11] = 0;
    if (!b) {
        done_value(c, value);
        return;
    }
    wow_call_end(c);                    /* (a 32-bit program's: answered here, not by done_value) */
    *(uint64_t *)(b->ctx + CTX_RAX) = value;
    int bad = poke(c->q.pid, b->f, b->ctx, CTX_SIZE);
    uint64_t f = b->f;
    free(b->state);
    free(b);
    if (bad)
        done(c, STATUS_ACCESS_VIOLATION);
    else
        cont(c, f);
}

/* NtCallbackReturn(result, length, status) */
void nt_callback_return(struct call *c)
{
    struct thr *t = thread(c->q.pid, c->q.tid, 0);
    struct cb *b = t ? t->cbs : 0;
    if (!b) {
        done(c, 0xC0000258u);           /* STATUS_NO_CALLBACK_ACTIVE */
        return;
    }
    uint32_t len = (uint32_t)arg(c, 1), st = (uint32_t)arg(c, 2);
    uint8_t *res = 0;
    if (len > (1u << 20) || (len && (!(res = malloc(len)) || peek(c->q.pid, arg(c, 0), res, len)))) {
        free(res);
        res = 0;
        len = 0;
        st = STATUS_ACCESS_VIOLATION;
    }
    if (w32k_wow(c->q.pid))
        gdi_wow_in(c->q.pid);           /* (what its gdi32 changed in the callback: NOT's copy, before the call goes on) */
    if (b->wow && res) {                /* (a 32-bit user32's: back to x64's layout) */
        uint8_t *r64 = 0;
        uint32_t l64 = 0;
        w32k32_cb_result(b->wow_api, b->wow_tag, res, len, &r64, &l64);
        if (r64) {
            free(res);
            res = r64, len = l64;
        }
    }
    t->cbs = b->next;
    c->p = b;
    c->v[11] = CB_MAGIC;
    b->k(c, b->state, res, len, st);
    free(res);
}
