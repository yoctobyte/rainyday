/* Rainyday arm: the CPU's features, and what entry.S hands to C:
   trap(), for everything but system calls. As aarch64's. */
#include <stdint.h>
#include "asm/trap.h"
#include "asm/abort.h"
#include "asm/smp.h"
#include "asm/clock.h"
#include "asm/cpu.h"
#include "asm/setup.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../panic.h"
#include "../../kprintf.h"
#include "../../kprof.h"
#include "../../uaccess.h"
#include "arm.h"
#include "asm/fpu.h"

uint32_t fpu_d32;                       /* fpu.S reads it */

void cpu_init(void)
{
    uint32_t mvfr0;
    __asm__ volatile (".fpu neon\n\tvmrs %0, mvfr0" : "=r"(mvfr0));
    fpu_d32 = (mvfr0 & 0xF) == 2;
    predictor_check();
    write_cp(0, 0, c13, c0, 2);         /* no TLS yet */
    write_cp(0, 0, c13, c0, 3);
    isb();
}

static __attribute__((noinline)) void smash(volatile uint64_t n)
{
    char b[16];
    for (uint64_t i = 0; i < n; i++)
        ((volatile char *)b)[i] = 0x41;
}

long arch_probe(int kind, uint64_t va)
{
    if (kind == 2) {
        smash(48);                      /* (returns into __stack_chk_fail: a panic) */
        return 0;
    }
    if ((kind != 1 && !(kind == 0 && KERNEL_HAS_PAN)) || va >= USER_TOP)
        return -ENODEV;
    uaccess_probing = 1;
    if (kind == 1)
        ((void (*)(void))(unsigned long)va)();
    else
        (void)*(volatile uint8_t *)(unsigned long)va;
    uaccess_probing = 0;
    return 0;                           /* (not reached: it faulted) */
}

/* ---- exceptions ---- */

#define KIND(tf) abort_kind((tf)->fsr)

static int is_abort(const struct trapframe *tf)
{
    return tf->vector == VEC_PABT || tf->vector == VEC_DABT;
}

static int is_fetch(const struct trapframe *tf)
{
    return tf->vector == VEC_PABT;
}

/* an abort the page tables answer for (a page missing or not allowing it) */
static int is_page_fault(const struct trapframe *tf)
{
    return is_abort(tf) && (KIND(tf) == ABORT_MISSING || KIND(tf) == ABORT_DENIED);
}

static const char *what(const struct trapframe *tf)
{
    switch (tf->vector) {
    case VEC_UNDEF: return "undefined instruction";
    case VEC_IRQ:   return "interrupt";
    case VEC_FIQ:   return "FIQ";
    case VEC_PABT:  return KIND(tf) == ABORT_DEBUG ? "breakpoint" : "instruction abort";
    case VEC_DABT:  return KIND(tf) == ABORT_ALIGN ? "misaligned access" : "data abort";
    }
    return "a vector never used";
}

/* an undefined instruction that debuggers put in as a breakpoint, as on Linux */
static int is_breakpoint(const struct trapframe *tf)
{
    uint32_t w = 0;
    if (tf->cpsr & PSR_T)
        return copy_from_user(&w, tf->pc, 2) == 0 && w == 0xDE01;
    return copy_from_user(&w, tf->pc, 4) == 0 && (w & 0x0FFFFFFF) == 0x07F001F0;
}

/* the signal a fault in user mode raises, and its si_code */
static int fault_signal(const struct trapframe *tf, int *code)
{
    *code = 1;
    if (tf->vector == VEC_UNDEF)
        return is_breakpoint(tf) ? SIGTRAP : SIGILL;    /* TRAP_BRKPT; ILL_ILLOPC */
    if (is_abort(tf) && KIND(tf) == ABORT_ALIGN && !uvm_find(current, tf->far))
        return SIGSEGV;                 /* (nothing there at all: Linux, doing the access itself, says so) */
    if (!is_abort(tf) || KIND(tf) == ABORT_ALIGN)
        return SIGBUS;                  /* BUS_ADRALN */
    if (is_fetch(tf) && KIND(tf) == ABORT_DEBUG)
        return SIGTRAP;                 /* (BKPT) */
    if (!is_page_fault(tf)) {           /* (an external abort) */
        *code = 3;
        return SIGBUS;
    }
    *code = KIND(tf) == ABORT_DENIED ? 2 : 1;     /* SEGV_ACCERR, SEGV_MAPERR */
    return SIGSEGV;
}

static void dump(struct trapframe *tf)
{
    kprintf("\ntrap %u (%s) fsr %#x in %s mode, cpu %d\n", tf->vector, what(tf), tf->fsr,
            tf_user(tf) ? "user" : "kernel", cpu_index());
    kprintf("  pc %#010x  lr %#010x  sp %#010x  cpsr %#x  far %#010x\n", tf->pc, tf->lr, tf->sp, tf->cpsr, tf->far);
    for (int i = 0; i < 13; i++)
        kprintf("%s%s%d %#x", i % 4 ? " " : i ? "\n  " : "  ", "r", i, tf->r[i]);
    kprintf("\n");
    if (!tf_user(tf)) {                 /* the callers, by the frame pointers */
        kprintf("  called from");
        uint32_t fp = tf->r[11];
        for (int i = 0; i < 12 && fp >= tf->sp && fp < tf->sp + KSTACK_SIZE && !(fp & 3); i++) {
            const uint32_t *f = (const uint32_t *)(unsigned long)fp;
            kprintf(" %#x", f[1]);
            fp = f[0];
        }
        kprintf("\n");
    }
}

extern char uaccess_start[], uaccess_fault[];    /* uaccess.S: the copies that may fault */
extern char semihost_hlt[];                     /* entry.S */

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
    int there = KIND(tf) == ABORT_DENIED;
    kprintf("rainyday: kernel access to user memory outside uaccess: pc %#x, address %#x%s\n",
            tf->pc, tf->far, there ? " (a page that is there)" : "");
    if (uaccess_probing) {
        uaccess_probing = 0;
        return 1;                       /* (a test asked for it: the process goes) */
    }
    if (uaccess_strict) {
        dump(tf);
        panic("user memory touched outside uaccess");
    }
    return there || is_fetch(tf);
}

void trap(struct trapframe *tf)
{
    int user = tf_user(tf);
    if (user && is_abort(tf) && tf->far >= USER_TOP)
        predictor_flush();              /* (a program at a kernel address: it may be training) */
    if (tf->vector == VEC_UNDEF)        /* (the CPU left it past the instruction) */
        tf->pc -= tf->cpsr & PSR_T ? 2 : 4;
    if (tf->vector == VEC_UNDEF && tf->pc == (uint32_t)(unsigned long)semihost_hlt) {
        tf->pc += 4;                    /* (no semihosting here: QEMU's exit does nothing) */
        return;
    }
    if (tf->vector >= VEC_UNUSED || (!user && tf->vector == VEC_FIQ)) {
        dump(tf);                       /* (no lock, no sleep) */
        panic(what(tf));
    }
    if (tf->vector == VEC_IRQ && !user && bkl_mine()) {
        dump(tf);
        panic("an interrupt in the kernel");
    }
    if (user && current)
        acct_enter(current);            /* (waiting for the lock is the kernel's time) */
    int took = !bkl_mine();             /* from user mode, or an idle CPU woken */
    if (took) {
        bkl_lock();
        if (kprof_on)
            kprof_hold(user ? current : 0, KPROF_HOLD_TRAP + (int)tf->vector);
        ticks_catch_up();
    }
    if (user && current)
        current->orig_nr = (uint64_t)-1;        /* not a syscall */

    if (tf->vector == VEC_IRQ) {
        irq_handle(user);
        goto out;
    }
    if (tf->vector == VEC_UNDEF && user && current && fpu_trap(tf))
        goto out;                       /* (the floating point unit's: done) */
    int pf = -1;                        /* a user address's page fault: uvm_fault's answer */
    int user_page = is_page_fault(tf) && tf->far < USER_TOP;
    if (user_page && current && !stray_user_access(tf) &&
        !(is_fetch(tf) && KIND(tf) == ABORT_DENIED))
        pf = uvm_fault(current, tf->far, !is_fetch(tf) && (tf->fsr & FSR_WNR) && !(tf->fsr & FSR_CM));
    if (pf == 0 || (pf == -ENOMEM && oom_fault(user))) {
        /* a user page the process may touch, now mapped; or no memory for
           it and a process killed to make room: the access goes again */
    } else if (is_abort(tf) && in_uaccess(tf)) {
        tf->pc = (uint32_t)(unsigned long)uaccess_fault;       /* the copy returns -EFAULT (ticket 0024) */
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
                    kprintf(", address %#x", tf->far);
                kprintf("\n");
            }
            dies = 1;
        }
        struct ksiginfo k = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        k.code = code;
        k.addr = is_abort(tf) ? tf->far : tf->pc;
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
