/* Rainyday s390x: what entry.S hands to C: trap(), for everything but system
   calls. As arch/x86_64/cpu.c's.

   A fault says which address space it was in (TEID, asm/trap.h): the
   program's (the primary) or the kernel's own. So a stray kernel access to
   a program's address never reaches the program's memory: there is no such
   address in the kernel's space. */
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
#include "s390.h"

void cpu_init(void) { }                 /* (boot.S: boot_crs has it all) */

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
    uaccess_probing = 1;
    if (kind == 1)
        ((void (*)(void))(unsigned long)va)();
    else
        (void)*(volatile uint8_t *)(unsigned long)va;
    uaccess_probing = 0;
    return 0;
}

/* ---- program interruptions ---- */

static int is_translation(const struct trapframe *tf)
{
    return tf->vector == PGM_SEGMENT || tf->vector == PGM_PAGE || (tf->vector >= PGM_ASCE && tf->vector <= PGM_REGION3);
}

static int is_abort(const struct trapframe *tf)         /* an access to memory that failed */
{
    return is_translation(tf) || tf->vector == PGM_PROTECTION || tf->vector == PGM_ADDRESSING;
}

static uint64_t fault_page(const struct trapframe *tf) { return tf->teid & ~0xFFFUL; }
static int in_program(const struct trapframe *tf) { return (tf->teid & 3) != 3; }  /* (3: the home space) */
static int not_to_run(const struct trapframe *tf)       /* a fetch from a page without execution */
{
    return tf->vector == PGM_PROTECTION && (tf->teid & 0x80);
}

static const char *what(const struct trapframe *tf)
{
    switch (tf->vector) {
    case PGM_OPERATION:  return "illegal instruction";
    case PGM_PRIVILEGED: return "privileged instruction";
    case PGM_PROTECTION: return not_to_run(tf) ? "execution not allowed" : "protection";
    case PGM_ADDRESSING: return "no such memory";
    case PGM_SPEC:       return "specification";
    case PGM_DATA:       return "data exception";
    case PGM_OVERFLOW:   return "overflow";
    case PGM_DIVIDE:     return "division";
    case PGM_VECTOR:     return "vector exception";
    case PGM_PER:        return "a debugger's event";
    case VEC_EXT:        return "external interruption";
    case VEC_IO:         return "a device's interruption";
    }
    return is_translation(tf) ? "page fault" : "program interruption";
}

/* the signal a program interruption raises, and its si_code (Linux's) */
static int fault_signal(const struct trapframe *tf, int *code)
{
    uint16_t op = 0;
    uint32_t d;
    *code = 1;
    switch (tf->vector) {
    case PGM_PER:
        *code = 2;                      /* TRAP_TRACE */
        return SIGTRAP;
    case PGM_OPERATION:
        if (copy_from_user(&op, tf->pc - tf->ilc, 2) == 0 && op == 1)
            return SIGTRAP;             /* the instruction debuggers put (TRAP_BRKPT) */
        return SIGILL;
    case PGM_SPEC:
        *code = 2;                      /* ILL_ILLOPN */
        return SIGILL;
    case PGM_DATA:
    case PGM_VECTOR:
        d = tf->vector == PGM_VECTOR ? 0 : (uint32_t)tf->param & 0xFF;
        if (tf->vector == PGM_VECTOR) { /* (which: 1 invalid, 2 by zero, 3 over, 4 under, 5 inexact) */
            static const uint8_t vxc[8] = { 0, 0x80, 0x40, 0x20, 0x10, 0x08, 0, 0 };
            d = vxc[current->arch.fp->fpc >> 8 & 7];
        }
        if (d == 0xFF || !(d & 0xF8) || (d & 7))
            return d == 0xFF ? SIGFPE : (*code = 2, SIGILL);
        *code = d & 0x80 ? 7 : d & 0x40 ? 3 : d & 0x20 ? 4 : d & 0x10 ? 5 : 6;
        return SIGFPE;
    case PGM_OVERFLOW:
        *code = 2;                      /* FPE_INTOVF */
        return SIGFPE;
    case PGM_DIVIDE:
        return SIGFPE;                  /* FPE_INTDIV */
    }
    if (is_abort(tf)) {
        uint64_t at = fault_page(tf);
        *code = at < USER_TOP && uvm_overlap(current, at, at + 1) ? 2 : 1;      /* SEGV_ACCERR, SEGV_MAPERR */
        return SIGSEGV;
    }
    return tf->vector >= 0x0A && tf->vector <= 0x0F ? SIGFPE : SIGILL;
}

static void dump(struct trapframe *tf)
{
    kprintf("\ntrap %#llx (%s) in %s mode, cpu %d\n", tf->vector, what(tf), tf_user(tf) ? "user" : "kernel", cpu_index());
    kprintf("  psw %#018llx %#018llx  teid %#018llx  code %#x  param %#llx\n", tf->mask, tf->pc, tf->teid, tf->code, tf->param);
    for (int i = 0; i < 16; i++)
        kprintf("%sr%d %#llx", i % 4 ? " " : i ? "\n  " : "  ", i, tf->x[i]);
    kprintf("\n");
    if (!tf_user(tf)) {                 /* the callers, by the frames' chain */
        kprintf("  called from");
        uint64_t sp = tf_sp(tf);
        for (int i = 0; i < 16; i++) {
            const uint64_t *f = (const uint64_t *)sp;
            uint64_t up = f[0];
            if (up <= sp || up >= tf_sp(tf) + KSTACK_SIZE || (up & 7))
                break;
            kprintf(" %#llx", ((const uint64_t *)up)[14]);
            sp = up;
        }
        kprintf("\n");
    }
    sclp_flush();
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

/* the kernel at an address of its own space that only a program's could be
   (and is not there): a bug (as x86-64's) */
static int stray_user_access(struct trapframe *tf)
{
    if (tf_user(tf) || in_uaccess(tf))
        return 0;
    kprintf("rainyday: kernel access to user memory outside uaccess: pc %#llx, address %#llx\n", tf_pc(tf), fault_page(tf));
    if (uaccess_probing) {
        uaccess_probing = 0;
        return 1;                       /* (a test asked for it: the process goes) */
    }
    dump(tf);
    panic("user memory touched outside uaccess");
}

void trap(struct trapframe *tf)
{
    int user = tf_user(tf);
    int irq = tf->vector == VEC_EXT || tf->vector == VEC_IO;
    if (irq && !user) {
        if (!(tf->mask & PSW_WAIT) || bkl_mine()) {
            dump(tf);
            panic("an interrupt in the kernel");
        }
        tf->mask &= ~(PSW_WAIT | PSW_EXT | PSW_IO);     /* (an idle CPU's: it goes on masked, entry.S) */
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
        if (tf->vector == VEC_IO)
            io_interrupt(tf->code & 0xFFFF, (uint32_t)tf->param);
        else if (tf->code == 0x1004) {
            irq_count(0);
            timer_irq(user);
            sclp_flush();
        } else
            ext_interrupt(tf->code, (uint32_t)tf->param);
        goto out;
    }
    tf->vector &= 0xFF;                 /* (without the transaction bit) */
    if (tf->vector & PGM_PER && tf->vector != PGM_PER)
        tf->vector &= 0x7F;             /* (the other reason first; the step's comes again) */
    if (user && current && (tf->vector == PGM_DATA || tf->vector == PGM_VECTOR))
        arch_thread_sync(current);
    if (tf->vector == PGM_PROTECTION)
        tf->pc -= tf->ilc;              /* (it points past the instruction, a translation's fault at it) */
    int pf = -1;                        /* a user address's page fault: uvm_fault's answer */
    uint64_t addr = fault_page(tf);
    int user_page = (is_translation(tf) || tf->vector == PGM_PROTECTION) && addr < USER_TOP;
    if (user_page && current && !stray_user_access(tf) && in_program(tf) && !not_to_run(tf))
        pf = uvm_fault(current, addr, tf->vector == PGM_PROTECTION || (tf->teid & 0x400));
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
                    kprintf(", address %#llx", addr);
                kprintf("\n");
            }
            dies = 1;
        }
        struct ksiginfo k = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        k.code = code;
        k.addr = is_abort(tf) ? addr : tf->vector == PGM_PER ? tf_pc(tf) : tf_pc(tf) - tf->ilc;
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
