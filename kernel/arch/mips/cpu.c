/* Rainyday mips: the CPU's features, and what entry.S hands to C:
   trap(), for everything but system calls. As aarch64's. */
#include <stdint.h>
#include "asm/trap.h"
#include "asm/smp.h"
#include "asm/clock.h"
#include "asm/cpu.h"
#include "asm/fpu.h"
#include "asm/setup.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../panic.h"
#include "../../kprintf.h"
#include "../../kprof.h"
#include "../../uaccess.h"
#include "../common/common.h"
#include "mips.h"

int fpu_there, tls_there;

void cpu_init(void)
{
    fpu_there = (read_c0(16, 1) & 1) && !cmdline_has("nofpu");  /* Config1.FP; without: fpemu.c */
    cache_colours();
    write_c0(0xF, 7, 0);                /* HWREna: the CPU's number, SYNCI's step, the counter and its step */
    int more = (read_c0(16, 1) >> 31) && (read_c0(16, 2) >> 31);        /* (there is a Config3) */
    if (more && (read_c0(16, 3) >> 13 & 1)) {   /* ULRI: UserLocal, which rdhwr $29 reads */
        tls_there = 1;
        write_c0(0x2000000F, 7, 0);
    }
    if (more && (read_c0(16, 3) >> 12 & 1))     /* RXI: PageGrain.XIE, and IEC, an exception of its own for it */
        write_c0(read_c0(5, 1) | 1u << 30 | 1u << 27, 5, 1);
}

static __attribute__((noinline)) void smash(volatile uint64_t n)
{
    char b[16];
    for (uint64_t i = 0; i < n; i++)
        ((volatile char *)b)[i] = 0x41;
}

long arch_probe(int kind, uint64_t va)
{
    (void)va;
    if (kind == 2) {
        smash(48);                      /* (returns into __stack_chk_fail: a panic) */
        return 0;
    }
    return -ENODEV;                     /* (nothing keeps this CPU's kernel from a program's pages) */
}

/* ---- exceptions ---- */

/* a fault the page tables answer for (a page missing or not allowing it) */
static int is_page_fault(const struct trapframe *tf)
{
    return (tf->vector >= EXC_MOD && tf->vector <= EXC_TLBS) || tf->vector == EXC_NO_EXEC;
}

static int is_abort(const struct trapframe *tf)
{
    return (tf->vector >= EXC_MOD && tf->vector <= EXC_DBE) || tf->vector == EXC_NO_EXEC;
}

static uint32_t fault_pc(const struct trapframe *tf)
{
    return tf->pc + (tf->cause & CAUSE_BD ? 4 : 0);
}

static int is_fetch(const struct trapframe *tf)
{
    return tf->vector == EXC_NO_EXEC || (tf->vector == EXC_TLBL && (tf->addr & ~3u) == fault_pc(tf));
}

static const char *what(const struct trapframe *tf)
{
    static const char *const names[] = {
        [EXC_INT] = "interrupt", [EXC_MOD] = "write to a read-only page", [EXC_TLBL] = "no page (load)",
        [EXC_TLBS] = "no page (store)", [EXC_ADEL] = "bad address (load)", [EXC_ADES] = "bad address (store)",
        [EXC_IBE] = "bus error (fetch)", [EXC_DBE] = "bus error", [EXC_SYSCALL] = "system call",
        [EXC_BREAK] = "breakpoint", [EXC_NO_INSN] = "undefined instruction", [EXC_NO_CP] = "no such unit",
        [EXC_OVERFLOW] = "integer overflow", [EXC_TRAP] = "trap instruction", [EXC_FP] = "floating-point exception",
        [EXC_NO_EXEC] = "execution not allowed",
    };
    return tf->vector < sizeof names / sizeof names[0] && names[tf->vector] ? names[tf->vector] : "a vector never used";
}

/* the signal a fault in user mode raises, and its si_code */
static int fault_signal(const struct trapframe *tf, int *code)
{
    uint32_t w = 0;
    *code = 1;
    switch (tf->vector) {
    case EXC_BREAK: case EXC_TRAP:      /* the compilers' division by zero: BREAK 7, TEQ ..., 7 */
        if (copy_from_user(&w, fault_pc(tf), 4) == 0) {
            uint32_t n = tf->vector == EXC_TRAP ? w >> 6 & 0x3FF : w >> 6 & 0xFFFFF;
            if (n == 7 || n == 7 << 10)
                return SIGFPE;          /* FPE_INTDIV */
            if (n == 6 || n == 6 << 10) {
                *code = 2;              /* FPE_INTOVF */
                return SIGFPE;
            }
        }
        return SIGTRAP;                 /* TRAP_BRKPT */
    case EXC_NO_INSN: case EXC_NO_CP:
        return SIGILL;
    case EXC_OVERFLOW:
        *code = 2;
        return SIGFPE;
    case EXC_FP: {
        uint32_t cause = current->arch.fp ? current->arch.fp->fcsr >> 12 & 0x1F : 0;
        *code = cause & 16 ? 7 : cause & 8 ? 3 : cause & 4 ? 4 : cause & 2 ? 5 : 6;
        return SIGFPE;
    }
    case EXC_ADEL: case EXC_ADES:
        if (tf->addr >= USER_TOP)       /* (the kernel's half: no such page to a program) */
            return SIGSEGV;
        if (!uvm_find(current, tf->addr)) {     /* (insn_emulate met no page there: Linux's SIGSEGV too) */
            *code = 1;
            return SIGSEGV;
        }
        return SIGBUS;                  /* BUS_ADRALN */
    case EXC_MOD: case EXC_TLBL: case EXC_TLBS: case EXC_NO_EXEC:
        *code = uvm_find(current, tf->addr) ? 2 : 1;    /* SEGV_ACCERR, SEGV_MAPERR */
        return SIGSEGV;
    }
    *code = 3;                          /* BUS_OBJERR */
    return SIGBUS;
}

static void dump(struct trapframe *tf)
{
    static const char names[32][3] = { "0", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5",
        "t6", "t7", "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra" };
    kprintf("\ntrap %u (%s) in %s mode\n", tf->vector, what(tf), tf_user(tf) ? "user" : "kernel");
    kprintf("  pc %#010x  ra %#010x  sp %#010x  status %#x  cause %#x  address %#010x\n", tf->pc, tf->x[31], tf->x[29],
            tf->status, tf->cause, tf->addr);
    for (int i = 1; i < 31; i++)
        kprintf("%s%s %#x", (i - 1) % 6 ? "  " : i > 1 ? "\n  " : "  ", names[i], tf->x[i]);
    kprintf("\n");
    if (!tf_user(tf)) {                 /* (no frame pointers to follow: what on the stack looks like a return address) */
        extern char _start[], __data_start[];
        kprintf("  on the stack:");
        const uint32_t *s = (const uint32_t *)(unsigned long)(tf->x[29] & ~3u);
        for (int i = 0, n = 0; i < 512 && n < 16 && (((uint32_t)(unsigned long)(s + i) ^ tf->x[29]) & ~4095u) == 0; i++)
            if (s[i] >= (uint32_t)(unsigned long)_start && s[i] < (uint32_t)(unsigned long)__data_start && !(s[i] & 3))
                kprintf(" %#x", s[i]), n++;
        kprintf("\n");
    }
}

extern char uaccess_start[], uaccess_fault[];    /* uaccess.S: the copies that may fault */
extern char halt_wait[], halt_end[];            /* entry.S */

static int in_uaccess(const struct trapframe *tf)
{
    return !tf_user(tf) && tf->pc >= (uint32_t)(unsigned long)uaccess_start && tf->pc < (uint32_t)(unsigned long)uaccess_fault;
}

/* a page fault with no memory for the page (as x86-64's) */
static int oom_fault(int user)
{
    if (!oom_kill())
        return 0;
    if (oom_victim(current->tgid))
        return user;
    yield();
    return 1;
}

/* the kernel touched user memory outside uaccess.S: a bug (as x86-64's) */
static int stray_user_access(struct trapframe *tf)
{
    if (tf_user(tf) || in_uaccess(tf))
        return 0;
    kprintf("rainyday: kernel access to user memory outside uaccess: pc %#x, address %#x\n", tf->pc, tf->addr);
    if (uaccess_strict) {
        dump(tf);
        panic("user memory touched outside uaccess");
    }
    return is_fetch(tf);
}

void trap(struct trapframe *tf)
{
    int user = tf_user(tf);
    if (!user && !in_uaccess(tf) && (tf->vector == EXC_ADEL || tf->vector == EXC_ADES) && insn_emulate(tf) > 0)
        return;                         /* (no lock: it touches the kernel's memory alone) */
    if (tf->vector == EXC_INT && !user && bkl_mine()) {
        dump(tf);
        panic("an interrupt in the kernel");
    }
    if (tf->vector == EXC_INT && !user && tf->pc >= (uint32_t)(unsigned long)halt_wait &&
        tf->pc < (uint32_t)(unsigned long)halt_end)
        tf->pc = (uint32_t)(unsigned long)halt_end;     /* (entry.S) */
    if (user && current)
        acct_enter(current);            /* (waiting for the lock is the kernel's time) */
    int took = !bkl_mine();             /* from user mode, or the idle CPU woken */
    if (took) {
        bkl_lock();
        if (kprof_on)
            kprof_hold(user ? current : 0, KPROF_HOLD_TRAP + (int)tf->vector);
        ticks_catch_up();
    }
    if (user && current)
        current->orig_nr = (uint64_t)-1;        /* not a syscall */

    if (tf->vector == EXC_INT) {
        if (tf->cause & tf->status & ST_IM_IPI)
            ipi_handle();
        irq_handle(tf->cause & tf->status & ST_IM, user);
        goto out;
    }
    if (tf->vector == EXC_FP && user && current)
        arch_thread_sync(current);      /* (fault_signal reads why) */
    int pf = -1;                        /* a user address's page fault: uvm_fault's answer */
    int user_page = is_page_fault(tf) && tf->addr < USER_TOP;
    if (user_page && current && !stray_user_access(tf) && tf->vector != EXC_NO_EXEC)    /* (the page is there) */
        pf = uvm_fault(current, tf->addr, tf->vector != EXC_TLBL);
    if (pf == 0)                        /* (this CPU may remember the pair as it was: tlb_made) */
        tlb_drop(tf->addr);
    if (pf == 0 || (pf == -ENOMEM && oom_fault(user))) {
        /* a user page the process may touch, now mapped; or no memory for
           it and a process killed to make room: the access goes again */
    } else if (is_abort(tf) && in_uaccess(tf)) {
        tf->pc = (uint32_t)(unsigned long)uaccess_fault;       /* the copy returns -EFAULT (ticket 0024) */
    } else if (user && current && !user_page && insn_emulate(tf) > 0) {
        /* (done, and past it) */
    } else if (current && (user || user_page)) {
        int code, sig = user ? fault_signal(tf, &code) : (code = 1, SIGSEGV);
        if (user_page && pf == -EFAULT)
            sig = SIGBUS, code = 2;     /* a file's page past its end (uvm.c), as Linux */
        struct k_sigaction *a = &current->sighand->act[sig];
        int dies = 0;
        if (user && current->tracer) {
            /* the tracer sees the fault; the signal must not be blocked or
               ignored, or the instruction would fault again unseen */
            current->sig_blocked &= ~SIGBIT(sig);
            if (a->handler == SIG_IGN)
                a->handler = SIG_DFL;
        } else if (!user || a->handler <= SIG_IGN || (current->sig_blocked & SIGBIT(sig))) {
            if (!user || kprintf_ratelimit()) {
                kprintf("rainyday: pid %d (%s): %s at pc %#x", current->pid, current->name,
                        sig == SIGSEGV ? "segmentation fault" : pf == -EFAULT ? "bus error (past a file's end)" : what(tf),
                        tf->pc);
                if (is_abort(tf))
                    kprintf(", address %#x", tf->addr);
                kprintf("\n");
            }
            dies = 1;
        }
        struct ksiginfo k = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        k.code = code;
        k.addr = is_abort(tf) ? tf->addr : tf->pc;
        if (dies) {
            current->siginfo[sig] = k;  /* (its core has them) */
            proc_kill_self(sig);
        }
        signal_send_info(current, sig, &k);     /* its handler runs on the way out */
    } else {
        dump(tf);
        panic("unhandled trap");
    }
out:
    if (user) {
        user_return(tf);                /* (it lets the lock go) */
    } else if (took) {
        smp_kick();
        kprof_hold(0, 0);
        bkl_unlock();
    }
}
