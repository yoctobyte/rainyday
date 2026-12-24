/* Rainyday aarch64: the CPU's own protections, and what entry.S hands to C:
   trap(), for everything but system calls. As arch/x86_64/cpu.c's. */
#include <stdint.h>
#include "asm/trap.h"
#include "asm/smp.h"
#include "asm/clock.h"
#include "asm/cpu.h"
#include "asm/setup.h"
#include "../../proc.h"
#include "../../multiboot.h"
#include "../../lib/string.h"
#include "../../errno.h"
#include "../../panic.h"
#include "../../kprintf.h"
#include "../../kprof.h"
#include "../../uaccess.h"
#include "arm64.h"

int cpu_has_pan;                        /* uaccess.S reads it */

/* PAN is SMAP: the kernel does not reach a program's memory but through
   uaccess.S (whose LDTR and STTR act as the program). It comes on with
   every exception (SCTLR_EL1.SPAN clear) and here. PXN on every page of a
   program's (vm.c) is SMEP. */
#define SCTLR_SPAN (1UL << 23)
#define SET_PAN_1  ".inst 0xd500419f"

static int no_pan;

void cpu_init(void)
{
    if (ID_FIELD(id_aa64mmfr1_el1, 20) && !no_pan) {
        write_sysreg(read_sysreg(sctlr_el1) & ~SCTLR_SPAN, sctlr_el1);
        isb();
        __asm__ volatile (SET_PAN_1);
        cpu_has_pan = 1;
    }
    /* no debugger's leavings: no watchpoints, breakpoints or single step */
    write_sysreg(0, mdscr_el1);
    __asm__ volatile ("msr oslar_el1, xzr");
    write_sysreg(0, tpidrro_el0);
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
    if (kind > 2 || va >= USER_TOP || (kind == 0 && !cpu_has_pan))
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

/* ESR_EL1's exception classes */
#define EC(tf)          ((tf)->esr >> 26 & 0x3F)
#define EC_UNKNOWN      0x00
#define EC_FP_OFF       0x07
#define EC_ILLEGAL      0x0E
#define EC_SYSREG       0x18
#define EC_SVE          0x19
#define EC_IABT_USER    0x20
#define EC_IABT_KERNEL  0x21
#define EC_PC_ALIGN     0x22
#define EC_DABT_USER    0x24
#define EC_DABT_KERNEL  0x25
#define EC_SP_ALIGN     0x26
#define EC_FP           0x2C
#define EC_BREAK_USER   0x30
#define EC_STEP_USER    0x32
#define EC_WATCH_USER   0x34
#define EC_BRK          0x3C

/* an abort's syndrome */
#define ISS_WNR         (1u << 6)
#define ISS_CM          (1u << 8)       /* cache maintenance: says "write", is not */
#define FSC(tf)         ((tf)->esr & 0x3F)
#define FSC_TRANSLATION 0x04            /* + the level */
#define FSC_ACCESS      0x08
#define FSC_PERMISSION  0x0C
#define FSC_ALIGN       0x21

static int is_abort(const struct trapframe *tf)
{
    uint64_t ec = EC(tf);
    return tf->vector == VEC_SYNC &&
           (ec == EC_IABT_USER || ec == EC_IABT_KERNEL || ec == EC_DABT_USER || ec == EC_DABT_KERNEL);
}

static int is_fetch(const struct trapframe *tf)
{
    return EC(tf) == EC_IABT_USER || EC(tf) == EC_IABT_KERNEL;
}

/* an abort the page tables answer for (a page missing or not allowing it) */
static int is_page_fault(const struct trapframe *tf)
{
    unsigned f = FSC(tf) & 0x3C;
    return is_abort(tf) && (f == FSC_TRANSLATION || f == FSC_ACCESS || f == FSC_PERMISSION);
}

static const char *what(const struct trapframe *tf)
{
    if (tf->vector == VEC_SERROR)
        return "SError";
    if (tf->vector == VEC_FIQ)
        return "FIQ";
    if (tf->vector != VEC_SYNC)
        return "a vector never used";
    switch (EC(tf)) {
    case EC_UNKNOWN:     return "undefined instruction";
    case EC_FP_OFF:      return "FP or SIMD off";
    case EC_ILLEGAL:     return "illegal execution state";
    case EC_SYSREG:      return "system register access";
    case EC_SVE:         return "SVE instruction";
    case EC_IABT_USER: case EC_IABT_KERNEL: return "instruction abort";
    case EC_DABT_USER: case EC_DABT_KERNEL: return "data abort";
    case EC_PC_ALIGN:    return "misaligned pc";
    case EC_SP_ALIGN:    return "misaligned sp";
    case EC_FP:          return "FP exception";
    case EC_BREAK_USER: case EC_BRK: return "breakpoint";
    case EC_STEP_USER:   return "single step";
    case EC_WATCH_USER:  return "watchpoint";
    }
    return "exception";
}

/* the signal a fault in user mode raises, and its si_code */
static int fault_signal(const struct trapframe *tf, int *code)
{
    *code = 1;
    if (tf->vector != VEC_SYNC)
        return SIGBUS;
    switch (EC(tf)) {
    case EC_FP:         return SIGFPE;
    case EC_BRK:        return SIGTRAP;             /* TRAP_BRKPT */
    case EC_BREAK_USER: *code = 4; return SIGTRAP;  /* TRAP_HWBKPT */
    case EC_WATCH_USER: *code = 4; return SIGTRAP;
    case EC_STEP_USER:  *code = 2; return SIGTRAP;  /* TRAP_TRACE */
    case EC_PC_ALIGN: case EC_SP_ALIGN: return SIGBUS;      /* BUS_ADRALN */
    case EC_IABT_USER: case EC_DABT_USER:
        if (FSC(tf) == FSC_ALIGN)
            return SIGBUS;
        if (!is_page_fault(tf)) {       /* (an external abort) */
            *code = 3;
            return SIGBUS;
        }
        *code = (FSC(tf) & 0x3C) == FSC_PERMISSION ? 2 : 1;     /* SEGV_ACCERR, SEGV_MAPERR */
        return SIGSEGV;
    }
    return SIGILL;                      /* (undefined, a trapped register: ILL_ILLOPC) */
}

static void dump(struct trapframe *tf)
{
    kprintf("\ntrap %llu (%s) esr %#llx in %s mode, cpu %d\n", tf->vector, what(tf), tf->esr,
            tf_user(tf) ? "user" : "kernel", cpu_index());
    kprintf("  pc %#018llx  sp %#018llx  pstate %#llx  far %#018llx\n", tf->pc, tf->sp, tf->pstate, tf->far);
    for (int i = 0; i < 31; i++)
        kprintf("%s%s%d %#llx", i % 4 ? " " : i ? "\n  " : "  ", "x", i, tf->x[i]);
    kprintf("\n");
    if (!tf_user(tf)) {                 /* the callers, by the frame pointers */
        kprintf("  called from");
        uint64_t fp = tf->x[29];
        for (int i = 0; i < 12 && fp >= tf->sp && fp < tf->sp + KSTACK_SIZE && !(fp & 15); i++) {
            const uint64_t *f = (const uint64_t *)(unsigned long)fp;
            kprintf(" %#llx", f[1]);
            fp = f[0];
        }
        kprintf("\n");
    }
}

extern char uaccess_start[], uaccess_fault[];    /* uaccess.S: the copies that may fault */
extern char semihost_hlt[];                     /* entry.S */

static int in_uaccess(const struct trapframe *tf)
{
    return !tf_user(tf) && tf->pc >= (uint64_t)uaccess_start && tf->pc < (uint64_t)uaccess_fault;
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
    int there = (FSC(tf) & 0x3C) == FSC_PERMISSION;
    kprintf("rainyday: kernel access to user memory outside uaccess: pc %#llx, address %#llx%s\n",
            tf->pc, tf->far, there ? " (a page that is there: PAN, PXN)" : "");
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
    if (tf->vector == VEC_SYNC && tf->pc == (uint64_t)semihost_hlt) {
        tf->pc += 4;                    /* (no semihosting here: QEMU's exit does nothing) */
        return;
    }
    if (tf->vector > VEC_SERROR || (!user && (tf->vector == VEC_FIQ || tf->vector == VEC_SERROR))) {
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
        gic_handle(user);
        goto out;
    }
    int pf = -1;                        /* a user address's page fault: uvm_fault's answer */
    int user_page = is_page_fault(tf) && tf->far < USER_TOP;
    if (user_page && current && !stray_user_access(tf) &&
        !(is_fetch(tf) && (FSC(tf) & 0x3C) == FSC_PERMISSION))
        pf = uvm_fault(current, tf->far, !is_fetch(tf) && (tf->esr & ISS_WNR) && !(tf->esr & ISS_CM));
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
                        tf->pc);
                if (is_abort(tf))
                    kprintf(", address %#llx", tf->far);
                kprintf("\n");
            }
            proc_kill_self(sig);
        }
        struct ksiginfo k = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        k.code = code;
        k.addr = is_abort(tf) || EC(tf) == EC_WATCH_USER ? tf->far : tf->pc;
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

/* a word of the command line, before that is taken apart (main.c) */
static int cmdline_has(const char *w)
{
    size_t n = strlen(w);
    for (const char *s = boot.cmdline; *s; s++)
        if ((s == boot.cmdline || s[-1] == ' ') && strncmp(s, w, n) == 0 && (!s[n] || s[n] == ' '))
            return 1;
    return 0;
}

/* Spectre v2 (0163): the indirect branch predictions one program trained must
   not steer another. The CPUs open to it that Arm made before CSV2 have an
   instruction of their own for that, which only the firmware may use: it
   is asked each time another address space is loaded (vm.c), as Linux does.
   (The CPUs taken as alike.) nospectre_v2: not. */
int cpu_v2;

void cpu_v2_init(void)
{
    if (ID_FIELD(id_aa64pfr0_el1, 56) || cmdline_has("nospectre_v2") || cmdline_has("mitigations=off") ||
        psci(PSCI_FEATURES, SMCCC_VERSION, 0, 0) < 0 || psci(SMCCC_VERSION, 0, 0, 0) < 0x10001)
        return;
    long r = psci(SMCCC_FEATURES, SMCCC_WORKAROUND_1, 0, 0);
    cpu_v2 = r == 0 ? 1 : r == 1 ? 2 : 0;
    if (cpu_v2 == 1)
        kprintf("rainyday: the firmware clears the branch predictions at each change of program\n");
}

/* pti=on: KPTI (off by default as on x86-64: 0163; vm.c asks once) */
int cpu_pti_wanted(void)
{
    return cmdline_has("pti=on");
}

/* nopan: the protection left off; semihost is setup.c's */
int cpu_param(const char *w);
int cpu_param(const char *w)
{
    if (strcmp(w, "nopan") == 0)
        no_pan = 1;
    else if (strcmp(w, "pti=on") != 0 && strcmp(w, "pti=off") != 0 && strcmp(w, "nopti") != 0 &&
             strcmp(w, "nospectre_v2") != 0 && strcmp(w, "mitigations=off") != 0)
        return 0;
    return 1;
}
