/* Rainyday riscv64: the CPU's own protections, and what entry.S hands to C:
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
#include "riscv.h"

/* sstatus.SUM is SMAP turned round: clear but in uaccess.S, so the kernel
   does not reach a program's memory elsewhere. That it never runs a
   program's page (SMEP) is the architecture's. */
void cpu_init(void)
{
    csr_clear(sstatus, SR_SUM);
    csr_set(sstatus, SR_FS);
    envcfg_init();
    csr_write(scounteren, 2);           /* programs read the time CSR (the vDSO) */
    csr_write(sie, 1 << IRQ_SOFT | 1 << IRQ_EXTERNAL);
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

static int is_page_fault(const struct trapframe *tf)
{
    return tf->vector == EXC_FETCH_PAGE || tf->vector == EXC_LOAD_PAGE || tf->vector == EXC_STORE_PAGE;
}

static int is_fetch(const struct trapframe *tf)
{
    return tf->vector == EXC_FETCH_PAGE;
}

/* an access to memory that failed, whatever the reason */
static int is_abort(const struct trapframe *tf)
{
    return is_page_fault(tf) || (tf->vector <= EXC_STORE_ACCESS && tf->vector != EXC_ILLEGAL && tf->vector != EXC_BREAK);
}

/* there is a page, so it does not allow what was tried (for a fetch: it is
   not to be run) */
static int page_there(const struct trapframe *tf)
{
    return current && current->mm && (vm_entry(current->mm->pml4, tf->addr) & PTE_P) != 0;
}

static const char *what(const struct trapframe *tf)
{
    static const char *const names[] = {
        "misaligned fetch", "fetch access fault", "illegal instruction", "breakpoint",
        "misaligned load", "load access fault", "misaligned store", "store access fault",
        "system call", "system call of the kernel's", "exception 10", "exception 11",
        "instruction page fault", "load page fault", "exception 14", "store page fault",
    };
    if (tf->vector < sizeof names / sizeof names[0])
        return names[tf->vector];
    return tf->vector >= VEC_IRQ ? "interrupt" : "exception";
}

/* the signal a fault in user mode raises, and its si_code */
static int fault_signal(const struct trapframe *tf, int *code)
{
    *code = 1;
    switch (tf->vector) {
    case EXC_BREAK:     return SIGTRAP;             /* TRAP_BRKPT */
    case EXC_FETCH_ALIGN: case EXC_LOAD_ALIGN: case EXC_STORE_ALIGN: return SIGBUS;     /* BUS_ADRALN */
    case EXC_FETCH_ACCESS: case EXC_LOAD_ACCESS: case EXC_STORE_ACCESS: return SIGSEGV; /* (as Linux) */
    case EXC_FETCH_PAGE: case EXC_LOAD_PAGE: case EXC_STORE_PAGE:
        *code = tf->addr < USER_TOP && uvm_overlap(current, tf->addr, tf->addr + 1) ? 2 : 1;   /* SEGV_ACCERR, SEGV_MAPERR */
        return SIGSEGV;
    }
    return SIGILL;                      /* (ILL_ILLOPC) */
}

static void dump(struct trapframe *tf)
{
    kprintf("\ntrap %lu (%s) in %s mode, cpu %d\n", tf->vector, what(tf), tf_user(tf) ? "user" : "kernel", cpu_index());
    kprintf("  pc %#018llx  sp %#018llx  sstatus %#lx  stval %#018lx\n", tf_pc(tf), tf_sp(tf), tf->status, tf->addr);
    for (int i = 1; i < 32; i++)
        kprintf("%sx%d %#lx", i % 4 != 1 ? " " : i > 1 ? "\n  " : "  ", i, tf->x[i]);
    kprintf("\n");
    if (!tf_user(tf)) {                 /* the callers, by the frame pointers */
        kprintf("  called from");
        reg_t fp = tf->x[8];
        for (int i = 0; i < 12 && fp > tf_sp(tf) && fp < tf_sp(tf) + KSTACK_SIZE && !(fp & (REGBYTES - 1)); i++) {
            const reg_t *f = (const reg_t *)fp;
            kprintf(" %#lx", f[-1]);
            fp = f[-2];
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
    kprintf("rainyday: kernel access to user memory outside uaccess: pc %#llx, address %#lx%s\n",
            tf_pc(tf), tf->addr, there ? " (a page that is there: SUM)" : "");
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
    int irq = tf->vector >= VEC_IRQ;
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
            kprof_hold(user ? current : 0, KPROF_HOLD_TRAP + (int)tf->vector);
        ticks_catch_up();
    }
    if (user && current)
        current->orig_nr = (uint64_t)-1;        /* not a syscall */

    if (irq) {
        int cause = (int)(tf->vector - VEC_IRQ);
        if (cause == IRQ_TIMER) {
            irq_count(cause);
            timer_irq(user);
        } else if (cause == IRQ_SOFT) {
            irq_count(cause);
            csr_clear(sip, 1 << IRQ_SOFT);
            smp_ipi(IPI_FLUSH);         /* (one kind of message: whatever was asked, done) */
            smp_ipi(IPI_STOP);
        } else if (cause == IRQ_EXTERNAL) {
            plic_handle();
        }
        goto out;
    }
    if (user && tf->vector == EXC_ILLEGAL && current && vector_first_use(current, tf))
        goto out;
    int pf = -1;                        /* a user address's page fault: uvm_fault's answer */
    int user_page = is_page_fault(tf) && tf->addr < USER_TOP;
    if (user_page && current && !stray_user_access(tf) &&
        !(is_fetch(tf) && page_there(tf) && (vm_entry(current->mm->pml4, tf->addr) & PTE_NX))) {
        pf = uvm_fault(current, tf->addr, tf->vector == EXC_STORE_PAGE);
        if (pf == 0 && !has_svvptc)
            sfence_va(tf->addr);        /* (this CPU may remember the entry as it was: tlb_made) */
    }
    if (pf == 0 || (pf == -ENOMEM && oom_fault(user))) {
        /* a user page the process may touch, now mapped; or no memory for
           it and a process killed to make room: the access goes again */
    } else if (is_abort(tf) && in_uaccess(tf)) {
        tf->x[0] = (reg_t)uaccess_fault;       /* the copy returns -EFAULT (ticket 0024) */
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
                    kprintf(", address %#lx", tf->addr);
                kprintf("\n");
            }
            dies = 1;
        }
        struct ksiginfo k = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        k.code = code;
        k.addr = is_abort(tf) ? tf->addr : tf_pc(tf);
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
