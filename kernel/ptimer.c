/* Rainyday: POSIX per-process timers (timer_create and kin). A timer belongs to
   a process and runs on a clock: REALTIME, MONOTONIC and BOOTTIME count
   ticks of the timer interrupt; PROCESS_CPUTIME and THREAD_CPUTIME count the
   CPU time used, in ticks. On expiry it sends its signal, with SI_TIMER
   facts, to the process or to one of its threads (SIGEV_THREAD_ID), or
   nothing (SIGEV_NONE). An expiry whose signal is still pending counts as an
   overrun of that signal; timer_getoverrun reports the last taken signal's
   (as Linux: later expiries do not change it until the next is taken).

   The timers live in one table; the tick looks only when one is armed. */
#include <stdint.h>
#include "uabi.h"
#include "proc.h"
#include "ns.h"
#include "errno.h"
#include "lib/string.h"

extern uint64_t boot_epoch;

#define NPTIMER         CONFIG_PTIMERS  /* the profile's (Makefile default 128) */
#define PER_PROCESS     32              /* timer ids 0 .. PER_PROCESS-1 */

#define SIGEV_SIGNAL    0
#define SIGEV_NONE      1
#define SIGEV_THREAD_ID 4

#define CLOCK_REALTIME           0
#define CLOCK_MONOTONIC          1
#define CLOCK_PROCESS_CPUTIME_ID 2
#define CLOCK_THREAD_CPUTIME_ID  3
#define CLOCK_BOOTTIME           7
#define TIMER_ABSTIME            1

/* a CPU-time clock: PROCESS_CPUTIME_ID and THREAD_CPUTIME_ID, or Linux's
   encoding of another's (clock_getcpuclockid): ~pid << 3, bit 2 for a
   thread, the low two bits the kind (PROF, VIRT, SCHED: all CPU time here).
   1 with *who and *thread set; 0 for a clock that is not one; -EINVAL. */
int cpu_clock_of(int clock, struct proc **who, int *thread)
{
    if (clock == CLOCK_PROCESS_CPUTIME_ID || clock == CLOCK_THREAD_CPUTIME_ID) {
        *thread = clock == CLOCK_THREAD_CPUTIME_ID;
        *who = *thread ? current : proc_leader(current);
        return 1;
    }
    if (clock >= 0)
        return 0;
    if ((clock & 7) == 7)               /* a dynamic clock (a file): none here */
        return -EINVAL;
    int pid = ~(clock >> 3);
    *thread = (clock & 4) != 0;
    struct proc *p = pid ? proc_find_user(pid) : current;
    if (!p || p->state == P_UNUSED || p->state == P_ZOMBIE)
        return -EINVAL;
    if (*thread) {
        if (p->tgid != current->tgid)
            return -EINVAL;
    } else {
        if (pid && p->pid != p->tgid)
            return -EINVAL;             /* a process clock names a process */
        p = proc_leader(p);
    }
    *who = p;
    return 1;
}

uint64_t cpu_clock_ns(struct proc *who, int thread)
{
    uint64_t u, s;
    if (thread)
        thread_times(who, &u, &s);
    else
        proc_times(who, &u, &s);
    return u + s;
}

struct ptimer {
    struct proc *owner;                 /* the process's first thread; 0: free */
    int tgid;                           /* and its id, as the slot may be reused */
    int id;
    int clock;
    int notify, signo;
    struct proc *thread;                /* SIGEV_THREAD_ID: its target */
    int tid;
    struct proc *cpu;                   /* a CPU-time clock: whose */
    int cpu_pid, cpu_thread;
    uint64_t value;                     /* sigval */
    uint64_t next;                      /* the tick (or CPU tick) it fires at; 0: disarmed */
    uint64_t interval;
    int32_t overrun;                    /* the last taken signal's overruns */
    uint64_t backlog;                   /* intervals already past when an absolute time was set:
                                           overruns of the first expiry, as Linux counts them */
};

static struct ptimer timers[NPTIMER];
static int narmed;

static int live_proc(struct proc *q)
{
    return q->state != P_UNUSED && q->state != P_ZOMBIE;
}

/* where a timer's clock stands, in ticks */
static uint64_t clock_now(struct ptimer *t)
{
    return t->cpu ? cpu_clock_ns(t->cpu, t->cpu_thread) / (1000000000 / HZ) : ticks;
}

static uint64_t to_ticks(int64_t sec, int64_t nsec)    /* rounded up */
{
    if (sec < 0)
        return 0;
    return (uint64_t)sec * HZ + ((uint64_t)nsec + 1000000000 / HZ - 1) / (1000000000 / HZ);
}

static void from_ticks(int64_t *ts, uint64_t t)
{
    ts[0] = (int64_t)(t / HZ);
    ts[1] = (int64_t)(t % HZ) * (1000000000 / HZ);
}

static struct ptimer *lookup(int id)
{
    struct proc *l = proc_leader(current);
    if (id < 0 || id >= PER_PROCESS)
        return 0;
    for (int i = 0; i < NPTIMER; i++)
        if (timers[i].owner == l && timers[i].tgid == l->tgid && timers[i].id == id)
            return &timers[i];
    return 0;
}

static void disarm(struct ptimer *t)
{
    if (t->next)
        narmed--;
    t->next = 0;
}

/* sev: a struct sigevent (value, a word; then signo, notify, tid), or 0 for
   SIGALRM with the timer id as its value */
long ptimer_create(int clock, const uint8_t *sev, int *idp)
{
    struct proc *cpu = 0;
    int cpu_thread = 0;
    int c = cpu_clock_of(clock, &cpu, &cpu_thread);
    if (c < 0 || (!c && clock != CLOCK_REALTIME && clock != CLOCK_MONOTONIC && clock != CLOCK_BOOTTIME))
        return -EINVAL;
    if (!c)
        cpu = 0;
    struct proc *l = proc_leader(current);
    int notify = SIGEV_SIGNAL, signo = SIGALRM, tid = 0;
    uint64_t value = 0;
    struct proc *thread = current;
    if (sev) {
        value = get_word(sev);
        signo = *(const int32_t *)(sev + UWORD);
        notify = *(const int32_t *)(sev + UWORD + 4);
        tid = *(const int32_t *)(sev + UWORD + 8);
        if (notify == SIGEV_THREAD_ID) {
            thread = proc_find_user(tid);
            if (!thread || !live_proc(thread) || thread->tgid != l->tgid)
                return -EINVAL;
        } else if (notify == 2) {       /* SIGEV_THREAD: a signal, as Linux's good_sigevent (the C library's thread its business) */
            notify = SIGEV_SIGNAL;
        } else if (notify != SIGEV_SIGNAL && notify != SIGEV_NONE) {
            return -EINVAL;
        }
        if (notify != SIGEV_NONE && (signo < 1 || signo > NSIG))
            return -EINVAL;
    }
    int used[PER_PROCESS] = { 0 };
    struct ptimer *t = 0;
    for (int i = 0; i < NPTIMER; i++) {
        struct ptimer *q = &timers[i];
        if (q->owner == l && q->tgid == l->tgid)
            used[q->id] = 1;
        else if (!t && (!q->owner || q->tgid != q->owner->tgid || !live_proc(q->owner)))
            t = q;                      /* free, or left by a process gone */
    }
    int id = 0;
    while (id < PER_PROCESS && used[id])
        id++;
    if (id == PER_PROCESS || !t)
        return -EAGAIN;
    if (t->owner)
        disarm(t);
    memset(t, 0, sizeof *t);
    t->owner = l;
    t->tgid = l->tgid;
    t->id = id;
    t->clock = clock;
    t->notify = notify;
    t->signo = signo;
    t->thread = thread;
    t->tid = thread->pid;
    t->cpu = cpu;
    t->cpu_pid = cpu ? cpu->pid : 0;
    t->cpu_thread = cpu_thread;
    t->value = sev ? value : (uint64_t)id;
    *idp = id;
    return 0;
}

static void get(struct ptimer *t, int64_t *its)
{
    uint64_t now = clock_now(t);
    from_ticks(its, t->interval);
    /* the time left, without the tick added for never early (a 50 ms
       timer read back as 60: timer_settime01); 1 ns while it is due */
    uint64_t left = t->next > now ? t->next - now : 0;
    if (left)
        left--;
    from_ticks(its + 2, left);
    if (t->next && !left)
        its[2] = 0, its[3] = 1;
}

long ptimer_gettime(int id, int64_t *its)
{
    struct ptimer *t = lookup(id);
    if (!t)
        return -EINVAL;
    get(t, its);
    return 0;
}

/* its: interval, value (two timespecs) */
long ptimer_settime(int id, int flags, const int64_t *its, int64_t *old)
{
    struct ptimer *t = lookup(id);
    if (!t)
        return -EINVAL;
    for (int i = 0; i < 4; i += 2)
        if (its[i] < 0 || its[i + 1] < 0 || its[i + 1] >= 1000000000)
            return -EINVAL;
    if (old)
        get(t, old);
    disarm(t);
    t->overrun = 0;
    t->backlog = 0;
    t->interval = its[0] || its[1] ? to_ticks(its[0], its[1]) : 0;
    if (!t->interval && (its[0] || its[1]))
        t->interval = 1;
    if (!its[2] && !its[3])
        return 0;
    uint64_t now = clock_now(t);
    if (flags & TIMER_ABSTIME) {
        int64_t sec = its[2], nsec = its[3];
        timens_apply(t->clock, &sec, &nsec, -1);        /* (a time in the caller's time namespace: the host's) */
        uint64_t at;
        if (!t->cpu) {                  /* (by the clock as it reads now: it runs finer than the tick) */
            int64_t s_, ns_;
            clock_read_host(t->clock, &s_, &ns_);
            int64_t d = (sec - s_) * 1000000000 + (nsec - ns_);
            at = d > 0 ? now + to_ticks(d / 1000000000, d % 1000000000) + 1 : now;
            int64_t ival = its[0] * 1000000000 + its[1];
            if (d < 0 && ival > 0)      /* (long past: the intervals since, by the interval asked) */
                t->backlog = (uint64_t)(-d) / (uint64_t)ival;
        } else
            at = to_ticks(sec, nsec);
        t->next = at > now ? at : now;
    } else {
        t->next = now + to_ticks(its[2], its[3]) + 1;   /* (a CPU clock read in whole ticks too: never early) */
    }
    if (!t->next)
        t->next = 1;
    narmed++;
    return 0;
}

/* a timer's signal taken (signal.c), with its overruns: what timer_getoverrun says from now */
void ptimer_taken(int tgid, int id, int32_t overrun)
{
    for (int i = 0; i < NPTIMER; i++)
        if (timers[i].owner && timers[i].id == id && timers[i].tgid == tgid) {
            timers[i].overrun = overrun;
            return;
        }
}

long ptimer_getoverrun(int id)
{
    struct ptimer *t = lookup(id);
    return t ? t->overrun : -EINVAL;
}

long ptimer_delete(int id)
{
    struct ptimer *t = lookup(id);
    if (!t)
        return -EINVAL;
    disarm(t);
    t->owner = 0;
    return 0;
}

/* a process's timers go on exec and exit */
void ptimer_drop(int tgid)
{
    for (int i = 0; i < NPTIMER; i++)
        if (timers[i].owner && timers[i].tgid == tgid) {
            disarm(&timers[i]);
            timers[i].owner = 0;
        }
}

static void fire(struct ptimer *t, uint64_t n)
{
    if (t->notify == SIGEV_NONE)
        return;
    struct proc *to = t->notify == SIGEV_THREAD_ID ? t->thread : t->owner;
    if (!live_proc(to) || to->pid != (t->notify == SIGEV_THREAD_ID ? t->tid : t->tgid))
        return;
    struct ksiginfo *k = &to->siginfo[t->signo];
    int still = (to->sig_pending & SIGBIT(t->signo)) && k->code == SI_TIMER && k->pid == t->id;
    n += t->backlog;
    t->backlog = 0;
    if (still) {                        /* not taken yet: overruns (at most INT_MAX, as Linux's) */
        uint64_t o = (uint64_t)(uint32_t)k->uid + n;
        k->uid = (int32_t)(o > 0x7FFFFFFF ? 0x7FFFFFFF : o);
        return;
    }
    struct ksiginfo s = { SI_TIMER, t->id, (int32_t)(n - 1 > 0x7FFFFFFF ? 0x7FFFFFFF : n - 1), 0, t->value, 0, 0, 0, 0 };
    if (t->notify == SIGEV_THREAD_ID)
        signal_send_info(to, t->signo, &s);
    else
        signal_send_process_info(to, t->signo, &s);
}

/* from the timer interrupt */
void ptimer_tick(void)
{
    if (!narmed)
        return;
    for (int i = 0; i < NPTIMER; i++) {
        struct ptimer *t = &timers[i];
        if (!t->owner || !t->next)
            continue;
        if (t->owner->tgid != t->tgid || !live_proc(t->owner) ||
            (t->cpu && (t->cpu->pid != t->cpu_pid || !live_proc(t->cpu)))) {
            disarm(t);
            continue;
        }
        uint64_t now = clock_now(t);
        if (now < t->next)
            continue;
        uint64_t n = 1;
        if (t->interval) {
            n += (now - t->next) / t->interval;
            t->next += n * t->interval;
        } else {
            disarm(t);
        }
        fire(t, n);
    }
}
