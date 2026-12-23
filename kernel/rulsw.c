/* Rainyday: RULSW, the kernel side of NT processes (ticket 0083; the
   messages: include/uapi/rainyday/rulsw.h). An NT process's system call
   is not served here: it becomes a request to NOT, the one userland
   server holding /dev/rulsw, and the calling thread waits for the reply.
   NOT answers with the NT status, or asks the thread to run one Linux
   call in its own context (delegation: the data stays in the client);
   the result goes back as a new request with the same tag.

   Each waiting thread's request lives on its own kernel stack (it
   sleeps there): a queue of them not yet read, a list of those NOT has
   read and not answered. NOT gone: every waiter gets
   STATUS_UNSUCCESSFUL, and new calls too until another one opens. A
   thread killed while it waits leaves; NOT is told (RULSW_GONE). */
#include <stdint.h>
#include <rainyday/rulsw.h>             /* (include/uapi: shared with NOT) */
#include "rulsw.h"
#include "uaccess.h"
#include "fs.h"
#include "proc.h"
#include "cred.h"
#include "errno.h"
#include "kmalloc.h"
#include "kprintf.h"
#include "lib/string.h"
#include "asm/trap.h"
#include "asm/cpu.h"
#include "asm/fpu.h"
#include "asm/layout.h"
#include "arch/x86_64/x86.h"

#define STATUS_UNSUCCESSFUL 0xC0000001u

/* ---- the NT CONTEXT (x64; ReactOS's sdk/include/xdk/amd64/ke.h) and the thread ---- */

#define CTX_SIZE     0x4D0
#define CTX_FLAGS    0x30
#define CTX_MXCSR    0x34
#define CTX_SEGCS    0x38
#define CTX_EFLAGS   0x44
#define CTX_RAX      0x78               /* rax rcx rdx rbx rsp rbp rsi rdi r8..r15: 8 bytes apart */
#define CTX_RIP      0xF8
#define CTX_FLTSAVE  0x100              /* XMM_SAVE_AREA32: FXSAVE's form */
#define CONTEXT_AMD64          0x100000u
#define CONTEXT_CONTROL        0x1u
#define CONTEXT_INTEGER        0x2u
#define CONTEXT_SEGMENTS       0x4u
#define CONTEXT_FLOATING_POINT 0x8u

static uint64_t *ctx_reg(uint8_t *ctx, int i) { return (uint64_t *)(ctx + CTX_RAX + 8 * i); }

/* the thread's registers into an NT CONTEXT (ctx: CTX_SIZE bytes, kernel) */
static void ctx_save(const struct trapframe *tf, uint8_t *ctx)
{
    memset(ctx, 0, CTX_SIZE);
    *(uint32_t *)(ctx + CTX_FLAGS) = CONTEXT_AMD64 | CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS |
                                     CONTEXT_FLOATING_POINT;
    uint16_t *seg = (uint16_t *)(ctx + CTX_SEGCS);  /* cs ds es fs gs ss */
    seg[0] = (uint16_t)tf->cs;          /* (0x23 in compat mode: WoW64, 0201) */
    seg[1] = seg[2] = seg[3] = seg[4] = seg[5] = (uint16_t)tf->ss;
    uint16_t fs;                        /* (the thread's own fs, live: its TEB32's selector) */
    __asm__ volatile ("mov %%fs, %0" : "=r"(fs));
    seg[3] = fs ? fs : (uint16_t)tf->ss;
    *(uint32_t *)(ctx + CTX_EFLAGS) = (uint32_t)tf->rflags;
    const uint64_t r[16] = { tf->rax, tf->rcx, tf->rdx, tf->rbx, tf->rsp, tf->rbp, tf->rsi, tf->rdi,
                             tf->r8, tf->r9, tf->r10, tf->r11, tf->r12, tf->r13, tf->r14, tf->r15 };
    for (int i = 0; i < 16; i++)
        *ctx_reg(ctx, i) = r[i];
    *(uint64_t *)(ctx + CTX_RIP) = tf->rip;
    uint8_t fx[512 + 16];
    uint8_t *a = (uint8_t *)(((uint64_t)fx + 15) & ~15ull);
    fxsave(a);                          /* (the thread's FPU state is live in the CPU in its call) */
    memcpy(ctx + CTX_FLTSAVE, a, 512);
    memcpy(ctx + CTX_MXCSR, a + 24, 4);
}

/* an NT CONTEXT (kernel copy) into tf and the FPU area fx (the thread's
   own: the caller restores it when it is the running one) */
static void ctx_load(struct trapframe *tf, uint8_t *fx, uint8_t *ctx)
{
    uint32_t flags = *(uint32_t *)(ctx + CTX_FLAGS);
    if (flags & CONTEXT_INTEGER & ~CONTEXT_AMD64) {
        uint64_t *const r[16] = { &tf->rax, &tf->rcx, &tf->rdx, &tf->rbx, 0, &tf->rbp, &tf->rsi, &tf->rdi,
                                  &tf->r8, &tf->r9, &tf->r10, &tf->r11, &tf->r12, &tf->r13, &tf->r14, &tf->r15 };
        for (int i = 0; i < 16; i++)
            if (r[i])
                *r[i] = *ctx_reg(ctx, i);
    }
    if (flags & CONTEXT_CONTROL & ~CONTEXT_AMD64) {
        uint64_t rip = *(uint64_t *)(ctx + CTX_RIP);
        uint16_t cs = *(uint16_t *)(ctx + CTX_SEGCS) == USER32_CS ? USER32_CS : USER_CS;
        if (cs == USER32_CS && rip > 0xFFFFFFFFUL)
            rip = 0;                    /* (beyond compat mode's limit: as a kernel address) */
        tf->rip = rip < USER_TOP ? rip : 0;     /* (a kernel address: a fault at 0 instead) */
        tf->rsp = *ctx_reg(ctx, 4);
        tf->rflags = (*(uint32_t *)(ctx + CTX_EFLAGS) & 0x40DD5) | 0x202;  /* as sigreturn */
        tf->cs = cs;                    /* 64-bit or compat mode (0201) */
        tf->ss = USER_DS;
    }
    if (flags & CONTEXT_FLOATING_POINT & ~CONTEXT_AMD64) {
        memcpy(fx, ctx + CTX_FLTSAVE, 512);
        memcpy(fx + 24, ctx + CTX_MXCSR, 4);
        if (fpu_xfeatures) {            /* x87 and SSE from it; the rest (AVX's upper halves) as they were */
            uint64_t bv;
            memcpy(&bv, fx + 512, 8);
            bv |= 3;
            memcpy(fx + 512, &bv, 8);
        }
        fpu_sanitize(fx);
    }
}

/* RULSW_THREAD: a thread of this process from the CONTEXT at ctxva, its gs base gs */
static long new_thread(uint64_t ctxva, uint64_t gs)
{
    uint8_t *ctx = kmalloc(CTX_SIZE);
    if (!ctx)
        return -ENOMEM;
    if (copy_from_user(ctx, ctxva, CTX_SIZE) || gs >= USER_TOP) {
        kfree(ctx);
        return -EFAULT;
    }
    /* (nothing sleeps from the fork to the child's registers: it cannot run before) */
    long tid = proc_fork(0x00000100 | 0x00000200 | 0x00000400 | 0x00000800 | 0x00010000 | 0x00040000,
                         0, 0, 0, 0, 0);          /* VM FS FILES SIGHAND THREAD SYSVSEM */
    if (tid >= 0) {
        struct proc *c = proc_find_user((int)tid);
        if (c && c->tgid == current->tgid) {
            fpu_save(current->arch.fx);
            memcpy(c->arch.fx, current->arch.fx, fpu_size);
            ctx_load(c->tf, c->arch.fx, ctx);
            c->arch.gs_base = gs;
            c->rulsw = 1;
        }
    }
    kfree(ctx);
    return tid;
}

struct waiter {
    struct waiter *next;
    struct rulsw_req req;
    struct rulsw_rep rep;
    int answered;
    int heap;                           /* a GONE notice: kmalloc'd, freed when read */
};

static int server_open;
static struct waiter *queue, **qtail = &queue;   /* not yet read by NOT */
static struct waiter *taken;                      /* read, not yet answered */
static uint64_t seq;

static void enqueue(struct waiter *w)
{
    w->next = 0;
    *qtail = w;
    qtail = &w->next;
    wakeup(&queue);
    poll_wake_key(&queue);              /* (NOT's pollers only: rulsw_poll's key) */
}

static int unlink_from(struct waiter **head, struct waiter *w)
{
    for (struct waiter **pp = head; *pp; pp = &(*pp)->next)
        if (*pp == w) {
            *pp = w->next;
            return 1;
        }
    return 0;
}

static void unqueue(struct waiter *w)
{
    unlink_from(&queue, w);
    qtail = &queue;
    while (*qtail)
        qtail = &(*qtail)->next;
}

/* calls a delegated Linux call may not be: they leave or replace the
   thread's frame (its NT call would never be answered) */
static int not_delegable(uint64_t nr)
{
    return nr == 15 || nr == 56 || nr == 57 || nr == 58 || nr == 59 || nr == 322 || nr == 435;
}

/* *cont: set when NOT's answer was RULSW_CONTINUE (the registers are the context's) */
static long forward(struct trapframe *tf, uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                    int *cont)
{
    struct proc *me = current;
    if (!server_open)
        return STATUS_UNSUCCESSFUL;
    struct waiter w;
    memset(&w, 0, sizeof w);
    w.req.magic = RULSW_MAGIC;
    w.req.kind = RULSW_CALL;
    w.req.tag = (uint64_t)(uint32_t)me->pid << 32 | (uint32_t)++seq;
    w.req.pid = me->tgid;
    w.req.tid = me->pid;
    w.req.nr = nr;
    w.req.arg[0] = a0;
    w.req.arg[1] = a1;
    w.req.arg[2] = a2;
    w.req.arg[3] = a3;
    w.req.rsp = tf->rsp;
    w.req.rip = tf->rip;
    w.req.teb = cpu_gs_base();
    for (;;) {
        w.answered = 0;
        enqueue(&w);
        while (!w.answered) {
            sleep_nointr(&w);
            if (!w.answered && syscall_break() == 2) {
                /* killed: out of the queue, or NOT is told */
                if (!unlink_from(&taken, &w)) {
                    unqueue(&w);
                } else if (server_open) {
                    struct waiter *g = kzalloc(sizeof *g);
                    if (g) {
                        g->req = w.req;
                        g->req.kind = RULSW_GONE;
                        g->heap = 1;
                        enqueue(g);
                    }
                }
                return -EINTR;
            }
        }
        uint64_t *a = w.rep.a;
        long r;
        if (w.rep.kind == RULSW_DONE)
            return (long)w.rep.status;  /* (all 64 bits: an NTSTATUS, or win32k's pointers and LONG_PTRs) */
        if (w.rep.kind == RULSW_CONTINUE) {
            uint8_t *ctx = kmalloc(CTX_SIZE);
            if (!ctx || copy_from_user(ctx, a[0], CTX_SIZE)) {
                kfree(ctx);
                return 0xC0000005u;     /* STATUS_ACCESS_VIOLATION (the call's status) */
            }
            fpu_save(me->arch.fx);
            ctx_load(tf, me->arch.fx, ctx);
            fpu_restore(me->arch.fx);
            kfree(ctx);
            *cont = 1;
            return (long)tf->rax;       /* (the syscall's exit stores it in rax: unchanged) */
        }
        if (w.rep.kind == RULSW_GETCTX) {
            uint8_t *ctx = kmalloc(CTX_SIZE);
            r = -ENOMEM;
            if (ctx) {
                ctx_save(tf, ctx);
                r = copy_to_user(a[0], ctx, CTX_SIZE) ? -EFAULT : 0;
                kfree(ctx);
            }
        } else if (w.rep.kind == RULSW_SETCTX) {
            uint8_t *ctx = kmalloc(CTX_SIZE);
            r = -ENOMEM;
            if (ctx) {
                r = -EFAULT;
                if (!copy_from_user(ctx, a[0], CTX_SIZE)) {
                    fpu_save(me->arch.fx);
                    ctx_load(tf, me->arch.fx, ctx);
                    fpu_restore(me->arch.fx);
                    r = 0;
                }
                kfree(ctx);
            }
        } else if (w.rep.kind == RULSW_THREAD) {
            r = new_thread(a[0], a[1]);
        } else {
            r = not_delegable(w.rep.nr) ? -EPERM
              : syscall_run(tf, w.rep.nr, a[0], a[1], a[2], a[3], a[4], a[5]);
        }
        if (!server_open)
            return STATUS_UNSUCCESSFUL;
        w.req.kind = RULSW_RESULT;
        w.req.result = r;
    }
}

long rulsw_syscall(struct trapframe *tf)
{
    int cont = 0;
    return forward(tf, tf->rax, tf->r10, tf->rdx, tf->r8, tf->r9, &cont);
}

/* NT's debug service, int 0x2d (DbgPrint and friends: eax the service,
   rcx rdx r8 r9 its arguments): its gate is not open to user mode here,
   so it comes as a #GP naming vector 0x2d. Forwarded like a system call;
   then on past the int 0x2d and the int3 that follows it, as NT does. */
int rulsw_trap(struct trapframe *tf)
{
    uint8_t code[2];
    int cont = 0;
    if (!rulsw_on(current) || tf->vector >= 32)
        return 0;
    if (tf->vector == 13 && tf->error == (0x2d << 3 | 2) &&
        !copy_from_user(code, tf->rip, 2) && code[0] == 0xCD && code[1] == 0x2D) {
        long r = forward(tf, RULSW_NR_DEBUG_SERVICE, tf->rax, tf->rcx, tf->rdx, tf->r8, &cont);
        if (!cont) {
            tf->rax = (uint64_t)r;
            tf->rip += 3;
        }
        return 1;
    }
    /* any other exception: NOT dispatches it to the process (its
       KiUserExceptionDispatcher), or says no and the signal follows */
    if (!server_open)
        return 0;
    uint64_t rax = tf->rax;
    forward(tf, RULSW_NR_EXCEPTION, tf->vector, tf->error, tf->vector == 14 ? read_cr2() : 0, 0, &cont);
    if (!cont)
        tf->rax = rax;
    return cont;
}

/* on the way back to user mode, NOT asked (RULSW_INTERRUPT): by it, held
   as long as it says; the registers are what it left (no status) */
void rulsw_interrupted(struct trapframe *tf)
{
    int cont = 0;
    current->rulsw_intr = 0;
    if (server_open)
        forward(tf, RULSW_NR_INTERRUPT, 0, 0, 0, 0, &cont);
}

long rulsw_enter(void)
{
    if (!server_open)
        return -ENXIO;                  /* (no NOT: nobody would answer) */
    current->rulsw = 1;
    return 0;
}

/* ---- NOT's side: /dev/rulsw ---- */

int rulsw_open(struct file **out, int flags)
{
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (server_open)
        return -EBUSY;                  /* (one NOT) */
    struct file *f = file_new(FILE_RULSW, flags);
    if (!f)
        return -ENOMEM;
    server_open = 1;
    *out = f;
    return 0;
}

static void fail(struct waiter *w)
{
    if (w->heap) {
        kfree(w);
        return;
    }
    w->rep.kind = RULSW_DONE;
    w->rep.status = STATUS_UNSUCCESSFUL;
    w->answered = 1;
    wakeup(w);
}

void rulsw_close(struct file *f)
{
    (void)f;
    server_open = 0;
    while (queue) {
        struct waiter *w = queue;
        queue = w->next;
        fail(w);
    }
    qtail = &queue;
    while (taken) {
        struct waiter *w = taken;
        taken = w->next;
        fail(w);
    }
}

int rulsw_poll(struct file *f)
{
    (void)f;
    poll_key(&queue);
    return (queue ? POLLIN : 0) | POLLOUT;
}

/* as many requests as are queued and fit (at least one: waits for it);
   NOT's poll and read in one for a burst */
long rulsw_read(struct file *f, void *buf, uint64_t n)
{
    if (n < sizeof(struct rulsw_req))
        return -EINVAL;
    while (!queue) {
        if (f->flags & O_NONBLOCK)
            return -EAGAIN;
        if (sleep_on(&queue) < 0)
            return -EINTR;
    }
    uint64_t done = 0;
    while (queue && n - done >= sizeof(struct rulsw_req)) {
        struct waiter *w = queue;
        unqueue(w);
        memcpy((char *)buf + done, &w->req, sizeof w->req);
        done += sizeof w->req;
        if (w->heap) {
            kfree(w);
        } else {
            w->next = taken;
            taken = w;
        }
    }
    return (long)done;
}

static long answer(const struct rulsw_rep *rep)
{
    if (rep->magic != RULSW_MAGIC || rep->kind < RULSW_DONE || rep->kind > RULSW_INTERRUPT)
        return -EINVAL;
    if (rep->kind == RULSW_INTERRUPT) {
        struct proc *p = proc_find((int)rep->tag);
        if (!p || !rulsw_on(p) || p->state == P_ZOMBIE || p->state == P_UNUSED)
            return -ESRCH;
        p->rulsw_intr = 1;              /* (running: the next tick brings it in; in a call: after it) */
        return 0;
    }
    for (struct waiter *w = taken; w; w = w->next)
        if (w->req.tag == rep->tag) {
            unlink_from(&taken, w);
            w->rep = *rep;
            w->answered = 1;
            wakeup(w);
            return 0;
        }
    return -ENOENT;                     /* (that thread went: RULSW_GONE is on its way) */
}

/* one reply or several: the whole ones in n (fewer than one: EINVAL),
   up to the first refused (the count before it, or its error) */
long rulsw_write(struct file *f, const void *buf, uint64_t n)
{
    (void)f;
    struct rulsw_rep rep;
    if (n < sizeof rep)
        return -EINVAL;
    uint64_t done = 0;
    for (; n - done >= sizeof rep; done += sizeof rep) {
        memcpy(&rep, (const char *)buf + done, sizeof rep);
        long r = answer(&rep);
        if (r < 0)
            return done ? (long)done : r;
    }
    return (long)done;
}

void rulsw_make_node(void)
{
    fs_mknod(fs_ipath(mount_devroot()), "rulsw", S_IFCHR | 0600, DEV_RULSW);
}
