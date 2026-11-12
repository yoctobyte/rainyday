/* Gibux: processes and the scheduler.
 *
 * One CPU. The kernel runs with interrupts off; they are on in user mode and
 * while the scheduler waits for work. A process gives up the CPU in sched():
 * it switches (swtch) to the scheduler's stack, and the scheduler switches to
 * the next runnable process. The timer preempts a process running in user
 * mode (user_return calls yield).
 */
#include "proc.h"
#include "mm.h"
#include "fs.h"
#include "errno.h"
#include "kmalloc.h"
#include "kprintf.h"
extern const char *trace_name;     /* syscall.c */
#include "panic.h"
#include "lib/string.h"
#include "tty.h"
#include "net/net.h"
#include "arch/x86_64/trap.h"
#include "arch/x86_64/layout.h"
#include "arch/x86_64/x86.h"

struct proc procs[NPROC];
struct proc *current;
volatile uint64_t ticks;
static struct proc *initproc;
static uint64_t scheduler_ctx;
static int next_pid = 1;
static int need_resched;
uint8_t fx_clean[512] __attribute__((aligned(16)));

#define KBLOCK (KSTACK_SIZE + 512 + 16)

static void set_name(struct proc *p, const char *path)
{
    const char *base = path;
    for (const char *s = path; *s; s++)
        if (*s == '/' && s[1])
            base = s + 1;
    size_t i = 0;
    for (; base[i] && base[i] != '/' && i < sizeof p->name - 1; i++)
        p->name[i] = base[i];
    p->name[i] = 0;
}

static struct proc *proc_alloc(void)
{
    struct proc *p = 0;
    for (int i = 0; i < NPROC; i++)
        if (procs[i].state == P_UNUSED) {
            p = &procs[i];
            break;
        }
    if (!p)
        return 0;
    memset(p, 0, sizeof *p);
    p->kstack = kmalloc(KBLOCK);
    if (!p->kstack)
        return 0;
    p->fx = (uint8_t *)(((uint64_t)p->kstack + 15) & ~15UL);
    memcpy(p->fx, fx_clean, 512);
    p->kstack_top = ((uint64_t)p->kstack + KBLOCK) & ~15UL;
    p->tf = (struct trapframe *)(p->kstack_top - sizeof(struct trapframe));
    /* the first switch to p "returns" into fork_trampoline, which leaves
       the kernel through p->tf; six zeros for swtch's callee-saved pops */
    uint64_t *sp = (uint64_t *)p->tf;
    *--sp = (uint64_t)fork_trampoline;
    for (int i = 0; i < 6; i++)
        *--sp = 0;
    p->ctx = (uint64_t)sp;
    p->pid = next_pid++;
    p->umask = 022;
    p->start_tick = ticks;
    p->state = P_EMBRYO;
    procfs_add(p);
    return p;
}

static void proc_free(struct proc *p)
{
    procfs_remove(p->pid);
    kfree(p->kstack);
    p->kstack = 0;
    p->state = P_UNUSED;
}

struct proc *proc_find(int pid)
{
    for (int i = 0; i < NPROC; i++)
        if (procs[i].state != P_UNUSED && procs[i].state != P_EMBRYO && procs[i].pid == pid)
            return &procs[i];
    return 0;
}

/* ---- scheduling ---------------------------------------------------- */

void scheduler(void)
{
    int last = 0;
    current = 0;
    for (;;) {
        struct proc *p = 0;
        for (int i = 1; i <= NPROC; i++) {
            struct proc *q = &procs[(last + i) % NPROC];
            if (q->state == P_RUNNABLE) {
                p = q;
                last = (last + i) % NPROC;
                break;
            }
        }
        if (!p) {
            irq_enable_and_halt();
            continue;
        }
        p->state = P_RUNNING;
        current = p;
        need_resched = 0;
        vm_switch(p->pml4);
        cpu_set_kernel_stack(p->kstack_top);
        fxrstor(p->fx);
        wrmsr(MSR_FS_BASE, p->fs_base);
        wrmsr(MSR_GS_BASE, p->gs_base);
        swtch(&scheduler_ctx, p->ctx);
        current = 0;
    }
}

void sched(void)
{
    struct proc *p = current;
    fxsave(p->fx);
    p->fs_base = rdmsr(MSR_FS_BASE);
    p->gs_base = rdmsr(MSR_GS_BASE);
    swtch(&p->ctx, scheduler_ctx);
}

void yield(void)
{
    current->state = P_RUNNABLE;
    sched();
}

int sleep_until(void *chan, uint64_t tick)
{
    struct proc *p = current;
    if (signal_pending(p))
        return -EINTR;
    p->chan = chan;
    p->wake_tick = tick;
    p->state = P_SLEEPING;
    sched();
    p->chan = 0;
    p->wake_tick = 0;
    return signal_pending(p) ? -EINTR : 0;
}

int sleep_on(void *chan)
{
    return sleep_until(chan, 0);
}

void wakeup(void *chan)
{
    for (int i = 0; i < NPROC; i++)
        if (procs[i].state == P_SLEEPING && procs[i].chan == chan)
            procs[i].state = P_RUNNABLE;
}

void timer_tick(int from_user)
{
    ticks++;
    if (current) {
        if (from_user)
            current->utime++;
        else
            current->stime++;
    }
    for (int i = 0; i < NPROC; i++)
        if (procs[i].state == P_SLEEPING && procs[i].wake_tick && ticks >= procs[i].wake_tick)
            procs[i].state = P_RUNNABLE;
    need_resched = 1;
    net_timer();
}

/* On every way back to user mode: let others run, then deliver signals. */
void user_return(struct trapframe *tf)
{
    if (need_resched) {
        need_resched = 0;
        yield();
    }
    signal_deliver(tf);
}

/* ---- the first process --------------------------------------------- */

static char *const init_envp[] = { "PATH=/bin:/sbin:/usr/bin:/usr/sbin", "HOME=/",
                                   "TERM=vt100", 0 };

static void start_user(struct proc *p, uint64_t entry, uint64_t user_rsp)
{
    struct trapframe *tf = p->tf;
    memset(tf, 0, sizeof *tf);
    tf->rip = entry;
    tf->cs = USER_CS;
    tf->rflags = 0x202;                 /* IF */
    tf->rsp = user_rsp;
    tf->ss = USER_DS;
}

/* ---- exit and wait ------------------------------------------------- */

static void free_vma_list(struct vma *v)
{
    while (v) {
        struct vma *next = v->next;
        kfree(v);
        v = next;
    }
}

static void do_exit(int wstatus) __attribute__((noreturn));
static void do_exit(int wstatus)
{
    struct proc *p = current;
    if (p == initproc) {
        int code = (wstatus & 0x7F) ? 128 + (wstatus & 0x7F) : (wstatus >> 8) & 0xFF;
        kprintf("gibux: pid 1 exited with status %d\n", code);
        kernel_shutdown(code);
    }
    if (trace_name && (strcmp(trace_name, "all") == 0 || strcmp(trace_name, p->name) == 0))
        kprintf("trace: %d %s: exit %s %d\n", p->pid, p->name,
                (wstatus & 0x7F) ? "signal" : "status",
                (wstatus & 0x7F) ? (wstatus & 0x7F) : (wstatus >> 8) & 0xFF);
    for (int i = 0; i < NFILE; i++)
        if (p->files[i]) {
            file_close(p->files[i]);
            p->files[i] = 0;
        }
    p->cwd = 0;
    /* the controlling process of a terminal hangs it up */
    if (p->ctty && p->sid == p->pid && p->ctty->sid == p->sid) {
        signal_send_group(p->ctty->fg_pgrp, SIGHUP);
        p->ctty->sid = 0;
    }
    p->ctty = 0;
    /* free the user half from the kernel's own page tables */
    vm_switch(vm_kernel_pml4());
    vm_destroy(p->pml4);
    p->pml4 = 0;
    uvm_free_all(p);

    int orphan_zombie = 0;
    for (int i = 0; i < NPROC; i++)
        if (procs[i].state != P_UNUSED && procs[i].parent == p) {
            procs[i].parent = initproc;
            if (procs[i].state == P_ZOMBIE)
                orphan_zombie = 1;
            /* a stopped job nobody can continue any more: hang it up
               (a simplification of POSIX's orphaned process groups) */
            if (procs[i].state == P_STOPPED) {
                signal_send_group(procs[i].pgid, SIGHUP);
                signal_send_group(procs[i].pgid, SIGCONT);
            }
        }
    if (orphan_zombie)
        wakeup(initproc);

    p->exit_status = wstatus;
    p->state = P_ZOMBIE;
    if (p->parent) {
        signal_send(p->parent, SIGCHLD);
        wakeup(p->parent);
    }
    sched();
    panic("a zombie ran");
}

void proc_exit(int status)
{
    do_exit((status & 0xFF) << 8);
}

void proc_kill_self(int sig)
{
    do_exit(sig & 0x7F);
}

#define WNOHANG    1
#define WUNTRACED  2
#define WCONTINUED 8

static int wait_match(struct proc *q, int pid, struct proc *p)
{
    if (pid > 0)
        return q->pid == pid;
    if (pid == -1)
        return 1;
    if (pid == 0)
        return q->pgid == p->pgid;
    return q->pgid == -pid;
}

long proc_wait4(int pid, uint64_t status_va, int options)
{
    struct proc *p = current;
    if (status_va && !uvm_range_ok(p, status_va, 4))
        return -EFAULT;
    for (;;) {
        int have = 0;
        for (int i = 0; i < NPROC; i++) {
            struct proc *q = &procs[i];
            if (q->state == P_UNUSED || q->state == P_EMBRYO || q->parent != p ||
                !wait_match(q, pid, p))
                continue;
            have = 1;
            if (q->state == P_ZOMBIE) {
                int id = q->pid;
                if (status_va)
                    *(int32_t *)status_va = q->exit_status;
                proc_free(q);
                return id;
            }
            if (q->job_report == JOB_STOPPED && q->state == P_STOPPED && (options & WUNTRACED)) {
                q->job_report = 0;
                if (status_va)
                    *(int32_t *)status_va = (q->stop_sig << 8) | 0x7F;
                return q->pid;
            }
            if (q->job_report == JOB_CONTINUED && (options & WCONTINUED)) {
                q->job_report = 0;
                if (status_va)
                    *(int32_t *)status_va = 0xFFFF;
                return q->pid;
            }
        }
        if (!have)
            return -ECHILD;
        if (options & WNOHANG)
            return 0;
        if (sleep_on(p) < 0)
            return -EINTR;
    }
}

/* ---- fork ---------------------------------------------------------- */

#define CLONE_VM      0x00000100
#define CLONE_VFORK   0x00004000
#define CLONE_THREAD  0x00010000
#define CLONE_SETTLS  0x00080000

long proc_fork(uint64_t flags, uint64_t child_stack, uint64_t tls)
{
    struct proc *p = current;
    if ((flags & CLONE_THREAD) || ((flags & CLONE_VM) && !(flags & CLONE_VFORK)))
        return -ENOSYS;                 /* threads: not yet */
    struct proc *c = proc_alloc();
    if (!c)
        return -EAGAIN;
    c->pml4 = vm_create();
    if (!c->pml4 || uvm_copy(c, p) < 0) {
        if (c->pml4)
            vm_destroy(c->pml4);
        uvm_free_all(c);
        proc_free(c);
        return -ENOMEM;
    }
    c->brk = p->brk;
    c->mmap_next = p->mmap_next;
    for (int i = 0; i < NFILE; i++)
        if (p->files[i]) {
            c->files[i] = file_dup(p->files[i]);
            c->cloexec[i] = p->cloexec[i];
        }
    c->cwd = p->cwd;
    c->umask = p->umask;
    c->ctty = p->ctty;
    c->pgid = p->pgid;
    c->sid = p->sid;
    c->parent = p;
    memcpy(c->name, p->name, sizeof c->name);
    memcpy(c->sigact, p->sigact, sizeof c->sigact);
    c->sig_blocked = p->sig_blocked;

    fxsave(p->fx);
    memcpy(c->fx, p->fx, 512);
    c->fs_base = (flags & CLONE_SETTLS) ? tls : rdmsr(MSR_FS_BASE);
    c->gs_base = rdmsr(MSR_GS_BASE);
    *c->tf = *p->tf;
    c->tf->rax = 0;
    if (child_stack)
        c->tf->rsp = child_stack;
    c->state = P_RUNNABLE;
    return c->pid;
}

/* ---- execve -------------------------------------------------------- */

#define ARG_MAX   (256 * 1024)
#define ARGV_MAX  4096

/* Copy a user string vector into one kernel block: the pointers, then the
   strings. *out is NULL-terminated; free it with kfree. */
static int copy_strv(uint64_t uv, char ***out, size_t *budget)
{
    struct proc *p = current;
    size_t n = 0, bytes = 0;
    if (uv) {
        for (;; n++) {
            if (n >= ARGV_MAX || !uvm_range_ok(p, uv + n * 8, 8))
                return -E2BIG;
            uint64_t s = ((uint64_t *)uv)[n];
            if (!s)
                break;
            if (!uvm_string_ok(p, s, *budget - bytes))
                return -E2BIG;
            bytes += strlen((const char *)s) + 1;
        }
    }
    *budget -= bytes;
    char **v = kmalloc((n + 1) * sizeof(char *) + bytes);
    if (!v)
        return -ENOMEM;
    char *dst = (char *)(v + n + 1);
    for (size_t i = 0; i < n; i++) {
        const char *s = (const char *)((uint64_t *)uv)[i];
        size_t len = strlen(s) + 1;
        memcpy(dst, s, len);
        v[i] = dst;
        dst += len;
    }
    v[n] = 0;
    *out = v;
    return 0;
}

/* "#!interp [arg]" in the first line: the interpreter and its argument */
static int shebang(struct inode *ip, char *buf, size_t bufsz, char **interp, char **arg)
{
    long n = fs_read(ip, 0, buf, bufsz - 1);
    if (n < 2 || buf[0] != '#' || buf[1] != '!')
        return 0;
    buf[n] = 0;
    char *s = buf + 2, *e = s;
    while (*e && *e != '\n')
        e++;
    *e = 0;
    while (*s == ' ' || *s == '\t')
        s++;
    if (!*s)
        return -ENOEXEC;
    *interp = s;
    while (*s && *s != ' ' && *s != '\t')
        s++;
    *arg = 0;
    if (*s) {
        *s++ = 0;
        while (*s == ' ' || *s == '\t')
            s++;
        if (*s) {
            *arg = s;
            char *t = s + strlen(s);    /* trailing blanks */
            while (t > s && (t[-1] == ' ' || t[-1] == '\t' || t[-1] == '\r'))
                *--t = 0;
        }
    }
    return 1;
}

static int find_exec(struct inode *cwd, const char *path, struct inode **ip)
{
    int r = fs_lookup(cwd, path, ip);
    if (r < 0)
        return r;
    if (((*ip)->mode & S_IFMT) != S_IFREG)
        return -EACCES;
    if (!((*ip)->mode & 0111))
        return -EACCES;
    return 0;
}

/* Replace p's program with path (kernel strings). On failure p is unchanged. */
static long do_exec(struct proc *p, const char *path, char *const argv[], char *const envp[])
{
    char **xargv = 0;
    char *sb = 0;
    long r;
    struct inode *ip;
    if ((r = find_exec(p->cwd, path, &ip)) < 0)
        goto out;
    sb = kmalloc(256);
    char *interp, *iarg;
    if (!sb) {
        r = -ENOMEM;
        goto out;
    }
    r = shebang(ip, sb, 256, &interp, &iarg);
    if (r < 0)
        goto out;
    char *const *run_argv = argv;
    if (r == 1) {
        size_t argc = 0;
        while (argv[argc])
            argc++;
        xargv = kmalloc((argc + 4) * sizeof(char *));
        if (!xargv) {
            r = -ENOMEM;
            goto out;
        }
        size_t k = 0;
        xargv[k++] = interp;
        if (iarg)
            xargv[k++] = iarg;
        xargv[k++] = (char *)path;
        for (size_t i = 1; i < argc; i++)
            xargv[k++] = argv[i];
        xargv[k] = 0;
        run_argv = xargv;
        if ((r = find_exec(p->cwd, interp, &ip)) < 0)
            goto out;
    }

    /* build the new image in a fresh address space; keep the old one until
       it has worked */
    uint64_t old_pml4 = p->pml4;
    struct vma *old_vmas = p->vmas, *old_heap = p->heap;
    uint64_t old_brk = p->brk, old_mmap = p->mmap_next;
    p->pml4 = vm_create();
    p->vmas = 0;
    p->heap = 0;
    uint64_t entry, user_rsp;
    r = p->pml4 ? elf_exec(p, ip, run_argv, envp, &entry, &user_rsp) : -ENOMEM;
    if (r < 0) {
        if (p->pml4)
            vm_destroy(p->pml4);
        uvm_free_all(p);
        p->pml4 = old_pml4;
        p->vmas = old_vmas;
        p->heap = old_heap;
        p->brk = old_brk;
        p->mmap_next = old_mmap;
        goto out;
    }
    vm_switch(p->pml4);
    vm_destroy(old_pml4);
    free_vma_list(old_vmas);

    for (int i = 0; i < NFILE; i++)
        if (p->files[i] && p->cloexec[i]) {
            file_close(p->files[i]);
            p->files[i] = 0;
            p->cloexec[i] = 0;
        }
    for (int s = 1; s <= NSIG; s++)
        if (p->sigact[s].handler != SIG_IGN)
            memset(&p->sigact[s], 0, sizeof p->sigact[s]);
    set_name(p, path);
    {
        size_t k = 0;
        for (size_t i = 0; run_argv[i] && k < sizeof p->cmdline; i++) {
            size_t len = strlen(run_argv[i]) + 1;
            if (k + len > sizeof p->cmdline)
                len = sizeof p->cmdline - k;
            memcpy(p->cmdline + k, run_argv[i], len);
            k += len;
        }
        p->cmdline_len = (int)k;
        size_t plen = strlen(path);
        if (path[0] == '/' || fs_path(p->cwd, p->exe, sizeof p->exe) < 0) {
            p->exe[0] = 0;
        } else if (strlen(p->exe) > 1) {
            size_t e = strlen(p->exe);
            if (e + 1 < sizeof p->exe)
                p->exe[e++] = '/', p->exe[e] = 0;
        } else {
            p->exe[0] = '/';
            p->exe[1] = 0;
        }
        size_t e = strlen(p->exe);
        if (e + plen < sizeof p->exe)
            memcpy(p->exe + e, path, plen + 1);
    }
    p->fs_base = p->gs_base = 0;
    wrmsr(MSR_FS_BASE, 0);
    wrmsr(MSR_GS_BASE, 0);
    fxrstor(fx_clean);
    start_user(p, entry, user_rsp);
    r = 0;
out:
    kfree(sb);
    kfree(xargv);
    return r;
}

long proc_execve(const char *upath, char *const uargv[], char *const uenvp[])
{
    struct proc *p = current;
    if (!uvm_string_ok(p, (uint64_t)upath, 4096))
        return -EFAULT;
    char *path = kstrdup(upath);
    char **argv = 0, **envp = 0;
    long r;
    size_t budget = ARG_MAX;
    if (!path)
        return -ENOMEM;
    if ((r = copy_strv((uint64_t)uargv, &argv, &budget)) == 0 &&
        (r = copy_strv((uint64_t)uenvp, &envp, &budget)) == 0)
        r = do_exec(p, path, argv, envp);
    kfree(argv);
    kfree(envp);
    kfree(path);
    return r;
}

void proc_start_init(const char *path, char *const argv[], const char *cwd)
{
    fpu_reset();
    fxsave(fx_clean);

    struct proc *p = proc_alloc();
    if (!p)
        panic("init: out of memory");
    initproc = p;
    p->pgid = p->sid = p->pid;
    p->pml4 = vm_create();
    if (!p->pml4)
        panic("init: out of memory");
    p->cwd = fs_root();
    if (cwd && fs_lookup(fs_root(), cwd, &p->cwd) < 0)
        panic("init: no such working directory");
    p->files[0] = file_console();
    p->files[1] = file_console();
    p->files[2] = file_console();
    p->ctty = &console_tty;
    console_tty.fg_pgrp = p->pgid;
    console_tty.sid = p->sid;
    current = p;                        /* do_exec works on the current process */
    long r = do_exec(p, path, argv, init_envp);
    current = 0;
    if (r < 0) {
        kprintf("gibux: init: %s: cannot execute (error %ld)\n", path, -r);
        panic("no init program");
    }
    p->state = P_RUNNABLE;
    kprintf("gibux: starting %s (pid 1)\n", path);
}

