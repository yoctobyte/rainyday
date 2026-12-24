/* Rainyday ppc64le: the CPU's own protections, and what entry.S hands to C:
   trap(), for everything but system calls. As arch/x86_64/cpu.c's. */
#include <stdint.h>
#include "asm/trap.h"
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
#include "../../mm/vm.h"
#include "asm/fpu.h"
#include "ppc64.h"

/* The kernel cannot reach a program's pages but in uaccess.S (the AMR), nor
   run them (the IAMR). A program may use the TAR and the DSCR, and on ISA 3.1
   the prefixed instructions; the fast system call (SCV) and the rest are off. */
void cpu_init(void)
{
    spr_write(SPR_FSCR, 1 << 8 | 1 << 2 | (cpu_isa31 ? 1 << 13 : 0));
    spr_write(SPR_DEC, 0x7FFFFFFF);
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
    if (kind > 2 || va >= USER_TOP)
        return -ENODEV;
    uaccess_probing = 1;
    if (kind == 1)
        ((void (*)(void))(unsigned long)va)();
    else
        (void)*(volatile char *)(unsigned long)va;
    uaccess_probing = 0;
    return 0;                           /* (not reached: it faulted) */
}

/* ---- exceptions ---- */

#define CAUSES     0x783F0000           /* SRR1's bits that are not the MSR's */
#define CAUSE_FP   0x100000
#define CAUSE_PRIV 0x040000
#define CAUSE_TRAP 0x020000

static int is_fetch(const struct trapframe *tf)
{
    return tf->vector == EXC_FETCH || tf->vector == EXC_FETCH_SEG;
}

static int is_page_fault(const struct trapframe *tf)
{
    return tf->vector == EXC_DATA || tf->vector == EXC_DATA_SEG || is_fetch(tf);
}

/* an access to memory that failed, whatever the reason */
static int is_abort(const struct trapframe *tf)
{
    return is_page_fault(tf) || tf->vector == EXC_ALIGN;
}

/* there is a page, so it does not allow what was tried (for a fetch: it is
   not to be run) */
static int page_there(const struct trapframe *tf)
{
    return current && current->mm && (vm_entry(current->mm->pml4, tf->dar) & PTE_P) != 0;
}

static const char *what(const struct trapframe *tf)
{
    switch (tf->vector) {
    case 0x100: return "system reset";
    case 0x200: return "machine check";
    case EXC_DATA: return tf->dsisr & DSISR_STORE ? "store page fault" : "load page fault";
    case EXC_DATA_SEG: return "data address of no page";
    case EXC_FETCH: return "instruction page fault";
    case EXC_FETCH_SEG: return "instruction address of no page";
    case EXC_ALIGN: return "misaligned access";
    case EXC_PROGRAM:
        return tf->dsisr & CAUSE_TRAP ? "trap instruction" : tf->dsisr & CAUSE_FP ? "floating-point exception" :
               tf->dsisr & CAUSE_PRIV ? "privileged instruction" : "illegal instruction";
    case 0x800: return "floating point off";
    case EXC_TRACE: return "single step";
    case 0xF20: return "vectors off";
    case 0xF40: return "VSX off";
    case EXC_FACILITY: return "facility off";
    case EXC_EXTERNAL: case EXC_DEC: case EXC_DOORBELL: return "interrupt";
    }
    return "exception";
}

/* the signal a fault in user mode raises, and its si_code */
static int fault_signal(const struct trapframe *tf, int *code)
{
    *code = 1;
    switch (tf->vector) {
    case EXC_ALIGN: return SIGBUS;      /* BUS_ADRALN */
    case EXC_TRACE: *code = 2; return SIGTRAP;          /* TRAP_TRACE */
    case EXC_PROGRAM:
        if (tf->dsisr & CAUSE_TRAP)
            return SIGTRAP;             /* TRAP_BRKPT */
        if (tf->dsisr & CAUSE_FP) {
            uint64_t f = current->arch.fp->fpscr;       /* invalid, overflow, underflow, by zero, inexact */
            *code = f & 1 << 29 ? 7 : f & 1 << 28 ? 4 : f & 1 << 27 ? 5 : f & 1 << 26 ? 3 : 6;
            return SIGFPE;
        }
        if (tf->dsisr & CAUSE_PRIV)
            *code = 5;                  /* ILL_PRVOPC */
        return SIGILL;
    }
    if (is_page_fault(tf)) {
        *code = tf->dar < USER_TOP && uvm_overlap(current, tf->dar, tf->dar + 1) ? 2 : 1;     /* SEGV_ACCERR, SEGV_MAPERR */
        return SIGSEGV;
    }
    return SIGILL;                      /* (ILL_ILLOPC) */
}

static void dump(struct trapframe *tf)
{
    kprintf("\ntrap %#llx (%s) in %s mode, cpu %d\n", tf->vector, what(tf), tf_user(tf) ? "user" : "kernel", cpu_index());
    kprintf("  pc %#018llx  lr %#018llx  msr %#llx  dar %#018llx  dsisr %#llx\n", tf_pc(tf), tf->lr, tf->msr, tf->dar, tf->dsisr);
    for (int i = 0; i < 32; i++)
        kprintf("%sr%d %#llx", i % 4 ? " " : i ? "\n  " : "  ", i, tf->x[i]);
    kprintf("\n");
    if (!tf_user(tf)) {                 /* the callers, by the stack's back chain */
        kprintf("  called from %#llx", tf->lr);
        uint64_t sp = tf->x[1];
        for (int i = 0; i < 14; i++) {
            uint64_t up = sp >= DIRECT_MAP && !(sp & 15) ? *(const uint64_t *)(unsigned long)sp : 0;
            if (up <= sp || up > sp + KSTACK_SIZE)
                break;
            kprintf(" %#llx", ((const uint64_t *)(unsigned long)up)[2]);
            sp = up;
        }
        kprintf("\n");
    }
}

extern char uaccess_start[], uaccess_fault[];    /* uaccess.S: the copies that may fault */

static int in_uaccess(const struct trapframe *tf)
{
    return !tf_user(tf) && tf_pc(tf) >= (uint64_t)uaccess_start && tf_pc(tf) < (uint64_t)uaccess_fault;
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
    int there = page_there(tf);
    kprintf("rainyday: kernel access to user memory outside uaccess: pc %#llx, address %#llx%s\n",
            tf_pc(tf), tf->dar, there ? " (a page that is there)" : "");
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
    int irq = tf->vector == EXC_EXTERNAL || tf->vector == EXC_DEC || tf->vector == EXC_DOORBELL;
    /* why, for these two, comes in the MSR's place */
    if (tf->vector == EXC_PROGRAM || is_fetch(tf)) {
        tf->dsisr = tf->msr & CAUSES;
        if (is_fetch(tf))
            tf->dar = tf_pc(tf);
    }
    tf->msr &= ~(uint64_t)CAUSES;
    if (irq && !user && bkl_mine()) {
        dump(tf);
        panic("an interrupt in the kernel");
    }
    if (user && current)
        acct_enter(current);            /* (waiting for the lock is the kernel's time) */
    int took = !bkl_mine();             /* from user mode, or an idle CPU woken */
    if (took) {
        bkl_lock();
        if (kprof_on)
            kprof_hold(user ? current : 0, KPROF_HOLD_TRAP + (int)(tf->vector >> 7));
        ticks_catch_up();
    }
    if (user && current)
        current->orig_nr = (uint64_t)-1;        /* not a syscall */

    if (irq) {
        if (tf->vector == EXC_DEC) {
            irq_count(0);
            timer_irq(user);
        } else if (tf->vector == EXC_EXTERNAL) {
            xics_handle();
        }
        goto out;
    }
    if (user && current && tf->vector == EXC_PROGRAM)
        arch_thread_sync(current);
    int pf = -1;                        /* a user address's page fault: uvm_fault's answer */
    int user_page = is_page_fault(tf) && tf->dar < USER_TOP;
    if (user_page && current && !stray_user_access(tf) &&
        !(is_fetch(tf) && page_there(tf) && (vm_entry(current->mm->pml4, tf->dar) & PTE_NX))) {
        pf = uvm_fault(current, tf->dar, !is_fetch(tf) && (tf->dsisr & DSISR_STORE) != 0);
    }
    if (pf == 0 || (pf == -ENOMEM && oom_fault(user))) {
        /* a user page the process may touch, now mapped; or no memory for
           it and a process killed to make room: the access goes again */
    } else if (is_abort(tf) && in_uaccess(tf)) {
        tf->pc = (uint64_t)uaccess_fault;       /* the copy returns -EFAULT (ticket 0024) */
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
                kprintf("rainyday: pid %d (%s): %s at pc %#llx", current->pid, current->name,
                        sig == SIGSEGV ? "segmentation fault" : pf == -EFAULT ? "bus error (past a file's end)" : what(tf),
                        tf_pc(tf));
                if (is_abort(tf))
                    kprintf(", address %#llx", tf->dar);
                kprintf("\n");
            }
            dies = 1;
        }
        struct ksiginfo k = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        k.code = code;
        k.addr = is_abort(tf) ? tf->dar : tf_pc(tf);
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
