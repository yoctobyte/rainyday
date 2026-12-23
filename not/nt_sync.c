/* NOT: events, mutants, semaphores, timers, and waits (ticket 0084).
   A wait that cannot be satisfied now stays pending: NOT keeps the call
   and does not answer, so the thread stays parked in the kernel (RULSW)
   until an object it waits for is signaled (by any thread of any process:
   waits are checked across processes) or its timeout passes (NOT's loop
   polls /dev/rulsw no longer than the nearest deadline, timers' included).

   The objects are NOT's (struct obj): a handle holds one reference; a
   named one (\BaseNamedObjects\...) is found by its name, case ignored,
   from any process, so processes share it. Ticket 0084 keeps a kernel
   version (ntsync, Linux's /dev/ntsync interface) as a possible build
   option for later; these stay in userland.

   Keyed events (RTL's condition variables, SRW locks, critical sections
   short of memory): a wait on a key and a release of it meet; whichever
   comes first waits for the other (within the process: keys are its
   addresses). */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "not.h"

#define STATUS_TIMEOUT 0x102u
#define STATUS_ABANDONED_WAIT_0 0x80u
#define STATUS_OBJECT_NAME_EXISTS 0x40000000u
#define STATUS_MUTANT_NOT_OWNED 0xC0000046u
#define STATUS_SEMAPHORE_LIMIT_EXCEEDED 0xC0000047u
#define OBJ_OPENIF 0x80
#define MAXIMUM_WAIT_OBJECTS 64

static uint64_t now_ns(int clock)
{
    if (clock == CLOCK_MONOTONIC)
        return not_mono();              /* (NOT's loop's reading) */
    struct timespec ts;
    clock_gettime(clock, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint64_t nt_time(void)                   /* 100 ns since 1601 */
{
    return now_ns(CLOCK_REALTIME) / 100 + 116444736000000000ull;
}

/* an NT timeout (negative: relative, 100 ns; positive: absolute NT time) to ns from now */
static uint64_t rel_ns(int64_t t)
{
    if (t <= 0)
        return (uint64_t)-t * 100;
    uint64_t real = nt_time();
    return (uint64_t)t > real ? ((uint64_t)t - real) * 100 : 0;
}

/* ---- the objects ---- */

struct obj {
    struct obj *next;
    int kind, refs;                     /* (H_EVENT, H_MUTANT, H_SEMAPHORE, H_TIMER) */
    char *name;                         /* 0: unnamed */
    int64_t s0, s1;                     /* event, timer: set, manual reset; semaphore: count, maximum;
                                           mutant: its count (owned: > 0), abandoned */
    int opid, otid;                     /* a mutant's owner */
    uint64_t deadline, period;          /* a timer's: CLOCK_MONOTONIC ns (0: not set), its period (ns) */
    int apid, atid;                     /* its APC: to the thread that set it */
    uint64_t routine, ctx;
};
static struct obj *objs;
static int armed;                       /* (timers with a deadline: none, and NOT's loop skips looking for them) */

static void arm(struct obj *o, uint64_t deadline)
{
    armed += (deadline != 0) - (o->deadline != 0);
    o->deadline = deadline;
}

struct obj *obj_get(struct obj *o)
{
    if (o)
        o->refs++;
    return o;
}

void obj_put(struct obj *o)
{
    if (!o || --o->refs > 0)
        return;
    for (struct obj **p = &objs; *p; p = &(*p)->next)
        if (*p == o) {
            *p = o->next;
            break;
        }
    arm(o, 0);
    free(o->name);
    free(o);
}

static struct obj *obj_of(struct call *c, uint64_t h, int kind)
{
    struct handle *x = handle_get(c->q.pid, h, kind);
    return x ? x->o : 0;
}

/* a mutant whose owner went: abandoned (and free) */
static void owner_check(struct obj *o)
{
    if (o->kind == H_MUTANT && o->s0 > 0 && (!process_alive(o->opid) || thread_exited(o->opid, (uint64_t)o->otid))) {
        o->s0 = 0;
        o->s1 = 1;
        o->opid = o->otid = 0;
    }
}

static int ready(struct obj *o, int pid, int tid)
{
    owner_check(o);
    switch (o->kind) {
    case H_SEMAPHORE: return o->s0 > 0;
    case H_MUTANT: return o->s0 == 0 || (o->opid == pid && o->otid == tid);
    default: return o->s0 != 0;
    }
}

/* the wait on it satisfied: its side effect; 1 if it was abandoned */
static int acquire(struct obj *o, int pid, int tid)
{
    switch (o->kind) {
    case H_SEMAPHORE:
        o->s0--;
        return 0;
    case H_MUTANT: {
        int ab = (int)o->s1;
        o->s1 = 0;
        o->opid = pid;
        o->otid = tid;
        o->s0++;
        return ab;
    }
    default:
        if (!o->s1)                     /* auto reset (synchronization) */
            o->s0 = 0;
        return 0;
    }
}

/* create (open 0) or open (1) a kind's object by its OBJECT_ATTRIBUTES at arg 2;
   a new one's state s0, s1; the handle to arg 0 */
static void make(struct call *c, int kind, int open, int64_t s0, int64_t s1)
{
    uint64_t oa = arg(c, 2), uname = 0;
    uint32_t attr = 0, st = STATUS_SUCCESS;
    char name[512];
    name[0] = 0;
    if (oa && (peek(c->q.pid, oa + 0x10, &uname, 8) || peek(c->q.pid, oa + 0x18, &attr, 4))) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (uname && (st = read_oa_name(c, oa, name, sizeof name))) {
        done(c, st);
        return;
    }
    size_t nl = strlen(name);
    if (nl && name[nl - 1] == '\\')     /* (a name of length 0 under a directory: unnamed, as NT's; telnet's
                                            CreateEvent(.., "") three times: three events, not one) */
        name[0] = 0;
    struct obj *o = 0;
    if (name[0])
        for (o = objs; o; o = o->next)
            if (o->name && !strcasecmp(o->name, name))
                break;
    if (o && o->kind != kind) {
        done(c, STATUS_OBJECT_TYPE_MISMATCH);
        return;
    }
    if (open && !o) {
        done(c, name[0] ? STATUS_OBJECT_NAME_NOT_FOUND : STATUS_OBJECT_NAME_INVALID);
        return;
    }
    if (o && !open) {
        if (!(attr & OBJ_OPENIF)) {
            done(c, STATUS_OBJECT_NAME_COLLISION);
            return;
        }
        st = STATUS_OBJECT_NAME_EXISTS;
    }
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, kind, &h);
    if (!hv) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    if (!o) {
        o = calloc(1, sizeof *o);
        if (!o) {
            handle_free(c->q.pid, hv);
            done(c, STATUS_NO_MEMORY);
            return;
        }
        o->kind = kind;
        o->name = name[0] ? strdup(name) : 0;
        o->s0 = s0;
        o->s1 = s1;
        if (kind == H_MUTANT && s0) {
            o->opid = c->q.pid;
            o->otid = c->q.tid;
        }
        o->next = objs;
        objs = o;
    }
    o->refs++;
    h->o = o;
    if (verbose && o->name)
        fprintf(stderr, "not:   %s %s\n", open ? "opened" : st ? "exists:" : "made", o->name);
    done(c, poke(c->q.pid, arg(c, 0), &hv, 8) ? STATUS_ACCESS_VIOLATION : st);
}

/* NtCreateEvent(handle*, access, oa, type (0 notification: manual, 1 synchronization: auto), initial) */
void nt_create_event(struct call *c)
{
    make(c, H_EVENT, 0, (uint8_t)arg(c, 4) != 0, (uint32_t)arg(c, 3) == 0);
}

/* NtCreateMutant(handle*, access, oa, initial owner) */
void nt_create_mutant(struct call *c)
{
    make(c, H_MUTANT, 0, (uint8_t)arg(c, 3) != 0, 0);
}

/* NtCreateSemaphore(handle*, access, oa, initial, maximum) */
void nt_create_semaphore(struct call *c)
{
    int32_t n = (int32_t)arg(c, 3), max = (int32_t)arg(c, 4);
    if (max <= 0 || n < 0 || n > max) {
        done(c, STATUS_INVALID_PARAMETER);
        return;
    }
    make(c, H_SEMAPHORE, 0, n, max);
}

/* NtCreateTimer(handle*, access, oa, type (0 notification, 1 synchronization)) */
void nt_create_timer(struct call *c)
{
    make(c, H_TIMER, 0, 0, (uint32_t)arg(c, 3) == 0);
}

/* NtOpenEvent, NtOpenMutant, NtOpenSemaphore, NtOpenTimer(handle*, access, oa) */
void nt_open_event(struct call *c) { make(c, H_EVENT, 1, 0, 0); }
void nt_open_mutant(struct call *c) { make(c, H_MUTANT, 1, 0, 0); }
void nt_open_semaphore(struct call *c) { make(c, H_SEMAPHORE, 1, 0, 0); }
void nt_open_timer(struct call *c) { make(c, H_TIMER, 1, 0, 0); }

struct obj *event_named_new(const char *name, int set, int manual)
{
    struct obj *o = calloc(1, sizeof *o);
    if (!o)
        return 0;
    o->kind = H_EVENT;
    o->refs = 1;                        /* (NOT's: never let go) */
    o->name = strdup(name);
    o->s0 = set;
    o->s1 = manual;
    o->next = objs;
    objs = o;
    return o;
}

/* an unnamed event of NOT's own (a pipe's file object's: waits on the handle), referenced once */
struct obj *event_obj_new(int set, int manual)
{
    struct obj *o = calloc(1, sizeof *o);
    if (!o)
        return 0;
    o->kind = H_EVENT;
    o->refs = 1;
    o->s0 = set;
    o->s1 = manual;
    o->next = objs;
    objs = o;
    return o;
}

uint64_t event_new(int pid, int set, int manual)
{
    struct handle *h;
    struct obj *o = calloc(1, sizeof *o);
    uint64_t hv = o ? handle_new(pid, H_EVENT, &h) : 0;
    if (!hv) {
        free(o);
        return 0;
    }
    o->kind = H_EVENT;
    o->refs = 1;
    o->s0 = set;
    o->s1 = manual;
    o->next = objs;
    objs = o;
    h->o = o;
    return hv;
}

/* the signaling half of each kind (NtSignalAndWaitForSingleObject's too); 0 or an error */
static uint32_t mutant_release(struct obj *o, int pid, int tid, int32_t *prev)
{
    owner_check(o);
    if (o->s0 == 0 || o->opid != pid || o->otid != tid)
        return STATUS_MUTANT_NOT_OWNED;
    *prev = (int32_t)(1 - o->s0);       /* (NT's signal state: 1 free, below owned) */
    if (--o->s0 == 0)
        o->opid = o->otid = 0;
    return 0;
}

static uint32_t semaphore_release(struct obj *o, int32_t n, int32_t *prev)
{
    if (n <= 0)
        return STATUS_INVALID_PARAMETER;
    if (o->s0 + n > o->s1)
        return STATUS_SEMAPHORE_LIMIT_EXCEEDED;
    *prev = (int32_t)o->s0;
    o->s0 += n;
    return 0;
}

static void event_state(struct call *c, int set, int pulse)
{
    struct obj *o = obj_of(c, arg(c, 0), H_EVENT);
    if (!o) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    uint32_t prev = (uint32_t)o->s0;
    o->s0 = set;
    if (arg(c, 1))
        poke(c->q.pid, arg(c, 1), &prev, 4);
    done(c, STATUS_SUCCESS);
    if (set)
        waits_wake(0);
    if (pulse)
        o->s0 = 0;                      /* (those waiting now were released: then reset) */
}

struct obj *event_ref(int pid, uint64_t h)
{
    struct handle *x = handle_get(pid, h, H_EVENT);
    return x ? obj_get(x->o) : 0;
}

void event_obj_set(struct obj *o, int set)
{
    o->s0 = set;
    if (set)
        waits_wake(0);
}

/* NtSetEvent(handle, prev*), NtResetEvent(handle, prev*), NtClearEvent(handle), NtPulseEvent(handle, prev*) */
void nt_set_event(struct call *c) { event_state(c, 1, 0); }
void nt_reset_event(struct call *c) { event_state(c, 0, 0); }
void nt_clear_event(struct call *c) { c->q.arg[1] = 0; event_state(c, 0, 0); }
void nt_pulse_event(struct call *c) { event_state(c, 1, 1); }

/* NtReleaseMutant(handle, prev*) */
void nt_release_mutant(struct call *c)
{
    struct obj *o = obj_of(c, arg(c, 0), H_MUTANT);
    int32_t prev;
    uint32_t st = o ? mutant_release(o, c->q.pid, c->q.tid, &prev) : STATUS_INVALID_HANDLE;
    if (!st && arg(c, 1))
        poke(c->q.pid, arg(c, 1), &prev, 4);
    done(c, st);
    if (!st)
        waits_wake(0);
}

/* NtReleaseSemaphore(handle, count, prev*) */
void nt_release_semaphore(struct call *c)
{
    struct obj *o = obj_of(c, arg(c, 0), H_SEMAPHORE);
    int32_t prev;
    uint32_t st = o ? semaphore_release(o, (int32_t)arg(c, 1), &prev) : STATUS_INVALID_HANDLE;
    if (!st && arg(c, 2))
        poke(c->q.pid, arg(c, 2), &prev, 4);
    done(c, st);
    if (!st)
        waits_wake(0);
}

/* NtSetTimer(handle, due*, apc routine, apc context, resume, period (ms), prev*) */
void nt_set_timer(struct call *c)
{
    struct obj *o = obj_of(c, arg(c, 0), H_TIMER);
    int64_t t;
    if (!o) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if (peek(c->q.pid, arg(c, 1), &t, 8)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (arg(c, 6)) {
        uint8_t prev = o->s0 != 0;
        poke(c->q.pid, arg(c, 6), &prev, 1);
    }
    o->s0 = 0;
    arm(o, (now_ns(CLOCK_MONOTONIC) + rel_ns(t)) | 1);   /* (never 0: that is "not set") */
    o->period = (uint64_t)(uint32_t)arg(c, 5) * 1000000ull;
    o->routine = arg(c, 2);
    o->ctx = arg(c, 3);
    o->apid = c->q.pid;
    o->atid = c->q.tid;
    done(c, STATUS_SUCCESS);
}

/* NtCancelTimer(handle, state*) */
void nt_cancel_timer(struct call *c)
{
    struct obj *o = obj_of(c, arg(c, 0), H_TIMER);
    if (!o) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    arm(o, 0);
    if (arg(c, 1)) {
        uint8_t st = o->s0 != 0;
        poke(c->q.pid, arg(c, 1), &st, 1);
    }
    done(c, STATUS_SUCCESS);
}

/* NtQueryEvent, NtQueryMutant, NtQuerySemaphore, NtQueryTimer(handle, class 0 (basic), info, length, retlen) */
static void query(struct call *c, int kind)
{
    struct obj *o = obj_of(c, arg(c, 0), kind);
    if (!o) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if ((uint32_t)arg(c, 1) != 0) {
        done(c, STATUS_INVALID_INFO_CLASS);
        return;
    }
    uint8_t b[16] = { 0 };
    uint32_t n = 8;
    owner_check(o);
    if (kind == H_EVENT) {                      /* EventType, EventState */
        *(uint32_t *)b = !o->s1;
        *(int32_t *)(b + 4) = (int32_t)o->s0;
    } else if (kind == H_MUTANT) {              /* CurrentCount, OwnedByCaller, AbandonedState */
        *(int32_t *)b = (int32_t)(1 - o->s0);
        b[4] = o->s0 > 0 && o->opid == c->q.pid && o->otid == c->q.tid;
        b[5] = o->s1 != 0;
    } else if (kind == H_SEMAPHORE) {           /* CurrentCount, MaximumCount */
        *(int32_t *)b = (int32_t)o->s0;
        *(int32_t *)(b + 4) = (int32_t)o->s1;
    } else {                                    /* RemainingTime (100 ns), TimerState */
        uint64_t now = now_ns(CLOCK_MONOTONIC);
        *(int64_t *)b = o->deadline > now ? (int64_t)((o->deadline - now) / 100) : 0;
        b[8] = o->s0 != 0;
        n = 16;
    }
    done(c, out(c, arg(c, 2), (uint32_t)arg(c, 3), b, n, arg(c, 4)));
}

void nt_query_event(struct call *c) { query(c, H_EVENT); }
void nt_query_mutant(struct call *c) { query(c, H_MUTANT); }
void nt_query_semaphore(struct call *c) { query(c, H_SEMAPHORE); }
void nt_query_timer(struct call *c) { query(c, H_TIMER); }

/* timers due: signaled, their APCs queued, periodic ones again; 1 if any */
static int timers_fire(uint64_t now)
{
    int any = 0;
    for (struct obj *o = armed > 0 ? objs : 0; o; o = o->next) {
        if (o->kind != H_TIMER || !o->deadline || o->deadline > now)
            continue;
        o->s0 = 1;
        any = 1;
        if (o->routine) {
            uint64_t t = nt_time();
            apc_queue(o->apid, o->atid, o->routine, o->ctx, (uint32_t)t, t >> 32);
        }
        if (o->period) {
            o->deadline += o->period;
            if (o->deadline <= now)                     /* (late: no catching up) */
                o->deadline = now + o->period;
        } else {
            arm(o, 0);
        }
    }
    return any;
}

/* ---- waits ---- */

struct waiter {
    struct waiter *next;
    struct call *c;
    int keyed;                          /* 0 objects (none: a delay), 1 a keyed wait, 2 a keyed release */
    int alertable;                      /* an APC queued to the thread ends it (STATUS_USER_APC) */
    uint64_t key;
    int n, all;
    uint64_t h[MAXIMUM_WAIT_OBJECTS];
    uint64_t deadline;                  /* CLOCK_MONOTONIC ns; 0: none */
};
static struct waiter *waiters;

/* the list in arrival order: the first waiter gets a freed object first */
static void waiter_add(struct waiter *w)
{
    struct waiter **e = &waiters;
    while (*e)
        e = &(*e)->next;
    w->next = 0;
    *e = w;
}

/* 1: satisfied (and answered) */
static int try_wait(struct waiter *w)
{
    struct handle *hs[MAXIMUM_WAIT_OBJECTS];
    int pid = w->c->q.pid, tid = w->c->q.tid;
    if (w->keyed || !w->n)              /* (met by their partner, or their deadline, only) */
        return 0;
    int set[MAXIMUM_WAIT_OBJECTS];
    for (int i = 0; i < w->n; i++) {
        hs[i] = handle_get(pid, w->h[i], -1);
        if (!hs[i] || (hs[i]->kind != H_THREAD && hs[i]->kind != H_PROCESS && !hs[i]->o)) {
            if (hs[i])
                fprintf(stderr, "not: a wait on a handle of kind %d: not implemented\n", hs[i]->kind);
            done(w->c, hs[i] ? STATUS_OBJECT_TYPE_MISMATCH : STATUS_INVALID_HANDLE);
            return 1;
        }
        /* an object: signaled (for this thread); a thread: gone */
        set[i] = hs[i]->o ? ready(hs[i]->o, pid, tid)
                 : hs[i]->kind == H_PROCESS || hs[i]->x[2] ? proc_handle_signaled(hs[i])    /* (one it made) */
                 : thread_exited(hs[i]->x[3] ? (int)hs[i]->x[3] : pid, hs[i]->x[0]);
    }
    if (w->all) {
        for (int i = 0; i < w->n; i++)
            if (!set[i])
                return 0;
        int ab = 0;
        for (int i = 0; i < w->n; i++)
            if (hs[i]->o)
                ab |= acquire(hs[i]->o, pid, tid);
        done(w->c, ab ? STATUS_ABANDONED_WAIT_0 : 0);
        return 1;
    }
    for (int i = 0; i < w->n; i++)
        if (set[i]) {
            int ab = hs[i]->o && acquire(hs[i]->o, pid, tid);
            done(w->c, (ab ? STATUS_ABANDONED_WAIT_0 : 0) + (uint32_t)i);    /* STATUS_WAIT_0 + i */
            return 1;
        }
    return 0;
}

/* the waits satisfied now, every process's (objects are shared): answered.
   (pid: unused; the waits of a process that went are left to their RULSW_GONE) */
void waits_wake(int pid)
{
    (void)pid;
    for (struct waiter **p = &waiters; *p;) {
        struct waiter *w = *p;
        if (process_alive(w->c->q.pid) && !w->c->busy && try_wait(w)) {
            *p = w->next;
            free(w);
        } else {
            p = &w->next;
        }
    }
}

static void wait_on(struct call *c, int n, const uint64_t *h, int all, uint64_t timeout_p, int alertable)
{
    if (alertable && apc_pending(c->q.pid, c->q.tid)) {
        apc_deliver(c, STATUS_USER_APC);
        return;
    }
    struct waiter *w = calloc(1, sizeof *w);
    if (!w) {
        done(c, STATUS_NO_MEMORY);
        return;
    }
    w->c = c;
    w->n = n;
    w->all = all;
    w->alertable = alertable;
    memcpy(w->h, h, 8 * (size_t)n);
    int64_t t = 0;
    int has_timeout = timeout_p != 0;
    if (has_timeout && peek(c->q.pid, timeout_p, &t, 8)) {
        free(w);
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (try_wait(w)) {
        free(w);
        return;
    }
    if (has_timeout && t != INT64_MIN) {        /* (the least interval: for ever) */
        uint64_t rel = rel_ns(t);
        if (!rel) {
            free(w);
            done(c, STATUS_TIMEOUT);
            return;
        }
        w->deadline = now_ns(CLOCK_MONOTONIC) + rel;
    }
    if (verbose)
        fprintf(stderr, "not:   %d/%d waits\n", c->q.pid, c->q.tid);
    waiter_add(w);
}

/* NtWaitForSingleObject(handle, alertable, timeout*) */
void nt_wait_for_single_object(struct call *c)
{
    uint64_t h = arg(c, 0);
    wait_on(c, 1, &h, 0, arg(c, 2), (uint8_t)arg(c, 1));
}

/* NtWaitForMultipleObjects(count, handles*, type (0 all, 1 any), alertable, timeout*) */
void nt_wait_for_multiple_objects(struct call *c)
{
    uint64_t h[MAXIMUM_WAIT_OBJECTS];
    uint32_t n = (uint32_t)arg(c, 0);
    if (!n || n > MAXIMUM_WAIT_OBJECTS) {
        done(c, STATUS_INVALID_PARAMETER);
        return;
    }
    if (peek(c->q.pid, arg(c, 1), h, 8 * (size_t)n)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    wait_on(c, (int)n, h, (uint32_t)arg(c, 2) == 0, arg(c, 4), (uint8_t)arg(c, 3));
}

/* NtSignalAndWaitForSingleObject(signal, wait, alertable, timeout*) */
void nt_signal_and_wait_for_single_object(struct call *c)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), -1);
    int32_t prev;
    uint32_t st = STATUS_OBJECT_TYPE_MISMATCH;
    if (!h)
        st = STATUS_INVALID_HANDLE;
    else if (h->kind == H_EVENT) {
        h->o->s0 = 1;
        st = 0;
    } else if (h->kind == H_MUTANT)
        st = mutant_release(h->o, c->q.pid, c->q.tid, &prev);
    else if (h->kind == H_SEMAPHORE)
        st = semaphore_release(h->o, 1, &prev);
    if (st) {
        done(c, st);
        return;
    }
    waits_wake(0);
    uint64_t w = arg(c, 1);
    wait_on(c, 1, &w, 0, arg(c, 3), (uint8_t)arg(c, 2));
}

/* NtDelayExecution(alertable, interval*): a wait on nothing */
void nt_delay_execution(struct call *c)
{
    if ((uint8_t)arg(c, 0) && apc_pending(c->q.pid, c->q.tid)) {
        apc_deliver(c, STATUS_USER_APC);
        return;
    }
    struct waiter *w = calloc(1, sizeof *w);
    int64_t t = INT64_MIN;              /* (no interval, or the least one: for ever) */
    if (!w || (arg(c, 1) && peek(c->q.pid, arg(c, 1), &t, 8))) {
        free(w);
        done(c, w ? STATUS_ACCESS_VIOLATION : STATUS_NO_MEMORY);
        return;
    }
    if (t == INT64_MIN) {
        w->c = c;
        w->all = 1;
        w->alertable = (uint8_t)arg(c, 0);
        waiter_add(w);
        return;
    }
    uint64_t rel = rel_ns(t);
    if (!rel) {
        free(w);
        done(c, STATUS_SUCCESS);
        return;
    }
    w->c = c;
    w->n = 0;
    w->all = 1;                         /* (no objects: only the deadline ends it, or an APC) */
    w->alertable = (uint8_t)arg(c, 0);
    w->deadline = now_ns(CLOCK_MONOTONIC) + rel;
    waiter_add(w);
}

/* NtYieldExecution(): the caller gives up its time slice (0169: Mesa's venus spins on its ring with it). The
   thread is held in this call while NOT answers it: that round trip is the yield; STATUS_SUCCESS, as when another
   thread ran (Windows' STATUS_NO_YIELD_PERFORMED tells only that none did) */
void nt_yield_execution(struct call *c)
{
    done(c, STATUS_SUCCESS);
}

/* NtSetThreadExecutionState(NewFlags, *PreviousFlags): an app asks the system to stay awake (a player, a game:
   ES_SYSTEM_REQUIRED, ES_DISPLAY_REQUIRED, ES_CONTINUOUS). NOT does not hold the host awake (the desktop's own
   inhibit is the host's business); it keeps the last continuous state, as Windows does per thread, and answers the
   previous one. Flags beyond the known four: STATUS_INVALID_PARAMETER */
void nt_set_thread_execution_state(struct call *c)
{
    static uint32_t state = 0x80000000;         /* ES_CONTINUOUS: nothing required */
    uint32_t flags = (uint32_t)arg(c, 0), prev = state;
    if (flags & ~0x80000047u) {
        done(c, STATUS_INVALID_PARAMETER);
        return;
    }
    if (flags & 0x80000000u)
        state = flags;
    if (arg(c, 1) && poke(c->q.pid, arg(c, 1), &prev, 4)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, STATUS_SUCCESS);
}

/* a wait nothing ends (not an APC either): only the thread's end */
void wait_forever(struct call *c)
{
    struct waiter *w = calloc(1, sizeof *w);
    if (!w) {
        done(c, STATUS_NO_MEMORY);
        return;
    }
    w->c = c;
    w->all = 1;
    waiter_add(w);
}

/* ---- keyed events: H_KEYED ---- */

/* NtCreateKeyedEvent(handle*, access, oa, flags), NtOpenKeyedEvent(handle*, access, oa) */
void nt_create_keyed_event(struct call *c)
{
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_KEYED, &h);
    if (!hv) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    done(c, poke(c->q.pid, arg(c, 0), &hv, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

static uint64_t deadline_of(struct call *c, uint64_t timeout_p, int *now)
{
    int64_t t;
    *now = 0;
    if (!timeout_p || peek(c->q.pid, timeout_p, &t, 8))
        return 0;
    uint64_t rel = rel_ns(t);
    if (!rel)
        *now = 1;
    return now_ns(CLOCK_MONOTONIC) + rel;
}

/* NtWaitForKeyedEvent / NtReleaseKeyedEvent(handle, key, alertable, timeout*) */
static void keyed(struct call *c, int kind)
{
    if (arg(c, 0) && !handle_get(c->q.pid, arg(c, 0), H_KEYED)) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    uint64_t key = arg(c, 1);
    for (struct waiter **p = &waiters; *p; p = &(*p)->next) {
        struct waiter *w = *p;
        if (w->keyed == 3 - kind && w->key == key && w->c->q.pid == c->q.pid) {
            *p = w->next;
            done(w->c, STATUS_SUCCESS);
            free(w);
            done(c, STATUS_SUCCESS);
            return;
        }
    }
    int at_once;
    uint64_t deadline = deadline_of(c, arg(c, 3), &at_once);
    if (at_once) {
        done(c, STATUS_TIMEOUT);
        return;
    }
    struct waiter *w = calloc(1, sizeof *w);
    if (!w) {
        done(c, STATUS_NO_MEMORY);
        return;
    }
    w->c = c;
    w->keyed = kind;
    w->key = key;
    w->deadline = deadline;
    waiter_add(w);
}

void nt_wait_for_keyed_event(struct call *c) { keyed(c, 1); }
void nt_release_keyed_event(struct call *c) { keyed(c, 2); }

/* the poll timeout (ms) to the nearest deadline; -1: none. Expired waits answered. */
int waits_expire(void)
{
    uint64_t now = now_ns(CLOCK_MONOTONIC), next = 0;
    if (timers_fire(now))
        waits_wake(0);
    for (struct obj *o = armed > 0 ? objs : 0; o; o = o->next)
        if (o->kind == H_TIMER && o->deadline && (!next || o->deadline < next))
            next = o->deadline;
    for (struct waiter **p = &waiters; *p;) {
        struct waiter *w = *p;
        if (w->deadline && w->deadline <= now && !w->c->busy) {
            *p = w->next;
            done(w->c, w->n || w->keyed ? STATUS_TIMEOUT : STATUS_SUCCESS);
            free(w);
            continue;
        }
        if (w->deadline && (!next || w->deadline < next))
            next = w->deadline;
        p = &w->next;
    }
    if (!next)
        return -1;
    return next <= now ? 0 : (int)((next - now + 999999) / 1000000);
}

struct call *waits_take(int pid, int tid)
{
    for (struct waiter **p = &waiters; *p; p = &(*p)->next)
        if ((*p)->alertable && !(*p)->c->busy && (*p)->c->q.pid == pid && (*p)->c->q.tid == tid) {
            struct waiter *w = *p;
            struct call *c = w->c;
            *p = w->next;
            free(w);
            return c;
        }
    return 0;
}

struct call *waits_find(int pid, int tid)
{
    for (struct waiter *w = waiters; w; w = w->next)
        if (!w->c->busy && w->c->q.pid == pid && w->c->q.tid == tid)
            return w->c;
    return 0;
}

void waits_remove(struct call *c)
{
    for (struct waiter **p = &waiters; *p; p = &(*p)->next)
        if ((*p)->c == c) {
            struct waiter *w = *p;
            *p = w->next;
            free(w);
            return;
        }
}

/* a waiting thread went (RULSW_GONE): 1 if it was one of these */
int waits_gone(uint64_t tag)
{
    for (struct waiter **p = &waiters; *p; p = &(*p)->next)
        if ((*p)->c->q.tag == tag) {
            struct waiter *w = *p;
            *p = w->next;
            unask(w->c);
            thread_forget(w->c);
            free(w->c);
            free(w);
            return 1;
        }
    return 0;
}
