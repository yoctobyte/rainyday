/* Rainyday loongarch64: the CPU's own protections, and what entry.S hands to C:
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
#include "loongarch.h"

extern char halt_wait[], halt_end[];     /* entry.S */

/* The architecture has nothing like SMAP and SMEP: the kernel can reach and
   run a program's pages, so that it does so only in uaccess.S is checked only
   where such an access faults (stray_user_access). */
void cpu_init(void)
{
    iocsr_write(IOCSR_IPI_CLEAR, 0xFFFFFFFFu);
    iocsr_write(IOCSR_IPI_EN, 0xFFFFFFFFu);
    csr_write(CSR_ECFG, 1 << IRQ_EXTERNAL | 1 << IRQ_IPI);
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
    (void)va;
    return -ENODEV;                     /* (nothing stops the others) */
}

/* ---- exceptions ---- */

static int is_page_fault(const struct trapframe *tf)
{
    return tf->vector >= EXC_LOAD_INV && tf->vector <= EXC_PRIVILEGE;
}

static int is_fetch(const struct trapframe *tf)
{
    return tf->vector == EXC_FETCH_INV || tf->vector == EXC_NO_EXEC;
}

/* an access to memory that failed, whatever the reason */
static int is_abort(const struct trapframe *tf)
{
    return is_page_fault(tf) || tf->vector == EXC_ADDRESS || tf->vector == EXC_ALIGN;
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
        "exception 0", "load page fault", "store page fault", "instruction page fault",
        "store to a read-only page", "read not allowed", "execution not allowed", "privileged page",
        "address error", "misaligned access", "bound check", "system call of the kernel's", "breakpoint",
        "illegal instruction", "privileged instruction", "floating point off", "LSX off", "LASX off",
        "floating-point exception",
    };
    if (tf->vector < sizeof names / sizeof names[0])
        return names[tf->vector];
    return tf->vector >= VEC_IRQ ? "interrupt" : "exception";
}

/* the signal a fault in user mode raises, and its si_code */
static int fault_signal(const struct trapframe *tf, int *code)
{
    uint32_t v = 0;
    *code = 1;
    switch (tf->vector) {
    case EXC_BREAK:                     /* the instruction's number says what for (Linux's asm/break.h) */
        if (copy_from_user(&v, tf_pc(tf), 4) == 0 && (v & 0x7FFF) >= 6 && (v & 0x7FFF) <= 7) {
            *code = (v & 0x7FFF) == 6 ? 2 : 1;      /* FPE_INTOVF, FPE_INTDIV */
            return SIGFPE;
        }
        return SIGTRAP;                 /* TRAP_BRKPT */
    case EXC_ALIGN:   return SIGBUS;    /* BUS_ADRALN */
    case EXC_ADDRESS: return SIGSEGV;
    case EXC_BOUNDS:  *code = 3; return SIGSEGV;        /* SEGV_BNDERR */
    case EXC_FP:
        v = current->arch.fp->fcsr >> 24 & 31;          /* the causes: inexact, under-, overflow, by zero, invalid */
        *code = v & 16 ? 7 : v & 8 ? 3 : v & 4 ? 4 : v & 2 ? 5 : 6;
        return SIGFPE;
    }
    if (is_page_fault(tf)) {
        *code = tf->addr < USER_TOP && uvm_overlap(current, tf->addr, tf->addr + 1) ? 2 : 1;   /* SEGV_ACCERR, SEGV_MAPERR */
        return SIGSEGV;
    }
    return SIGILL;                      /* (ILL_ILLOPC) */
}

static void dump(struct trapframe *tf)
{
    kprintf("\ntrap %llu (%s) in %s mode, cpu %d\n", tf->vector, what(tf), tf_user(tf) ? "user" : "kernel", cpu_index());
    kprintf("  pc %#018llx  sp %#018llx  prmd %#llx  badv %#018llx\n", tf_pc(tf), tf_sp(tf), tf->status, tf->addr);
    for (int i = 1; i < 32; i++)
        kprintf("%sr%d %#llx", i % 4 != 1 ? " " : i > 1 ? "\n  " : "  ", i, tf->x[i]);
    kprintf("\n");
    if (!tf_user(tf)) {                 /* the callers, by the frame pointers */
        kprintf("  called from");
        uint64_t fp = tf->x[22];
        for (int i = 0; i < 12 && fp > tf_sp(tf) && fp < tf_sp(tf) + KSTACK_SIZE && !(fp & 7); i++) {
            const uint64_t *f = (const uint64_t *)(unsigned long)fp;
            kprintf(" %#llx", f[-1]);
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
    kprintf("rainyday: kernel access to user memory outside uaccess: pc %#llx, address %#llx%s\n",
            tf_pc(tf), tf->addr, there ? " (a page that is there)" : "");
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
        /* (an idle CPU's, right before it waits: not to be slept over) */
        if (!user && tf_pc(tf) >= (uint64_t)halt_wait && tf_pc(tf) < (uint64_t)halt_end)
            tf->pc = (uint64_t)halt_end;
        if (tf->irqs & 1 << IRQ_IPI) {
            irq_count(IRQ_IPI);
            ipi_handle();
        }
        if (tf->irqs & 1 << IRQ_EXTERNAL)
            eiointc_handle();
        if (tf->irqs & 1 << IRQ_TIMER) {
            irq_count(IRQ_TIMER);
            csr_write(CSR_TICLR, 1);
            timer_irq(user);
        }
        goto out;
    }
    if (user && current && (tf->vector == EXC_LSX_OFF || tf->vector == EXC_LASX_OFF) &&
        vector_first_use(current, tf->vector))
        goto out;
    if (user && current && tf->vector == EXC_FP)
        arch_thread_sync(current);
    int pf = -1;                        /* a user address's page fault: uvm_fault's answer */
    int user_page = is_page_fault(tf) && tf->addr < USER_TOP;
    if (user_page && current && !stray_user_access(tf) &&
        !(is_fetch(tf) && page_there(tf) && (vm_entry(current->mm->pml4, tf->addr) & PTE_NX))) {
        pf = uvm_fault(current, tf->addr, tf->vector == EXC_STORE_INV || tf->vector == EXC_MODIFY);
        if (pf == 0)
            tlb_drop(tf->addr);         /* (this CPU remembers the entry as it was: vm.c) */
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
                    kprintf(", address %#llx", tf->addr);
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
