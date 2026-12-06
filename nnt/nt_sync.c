/* NNT: events and waits (ticket 0084). A wait that cannot be satisfied
   now stays pending: NNT keeps the call and does not answer, so the
   thread stays parked in the kernel (RULSW) until an event it waits for
   is set (by another thread's NtSetEvent) or its timeout passes (NNT's
   loop polls /dev/rulsw no longer than the nearest deadline). Events
   are per process for now (named ones shared between processes: later).

   Keyed events (RTL's condition variables, SRW locks, critical sections
   short of memory): a wait on a key and a release of it meet; whichever
   comes first waits for the other (within the process: keys are its
   addresses). */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "nnt.h"

#define STATUS_TIMEOUT 0x102u
#define MAXIMUM_WAIT_OBJECTS 64

static uint64_t now_ns(int clock)
{
    struct timespec ts;
    clock_gettime(clock, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* ---- events: H_EVENT, x[0] set, x[1] manual reset ---- */


/* NtCreateEvent(handle*, access, oa, type (0 notification: manual, 1 synchronization: auto), initial) */
void nt_create_event(struct call *c)
{
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_EVENT, &h);
    if (!hv) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    h->x[0] = (uint8_t)arg(c, 4) != 0;
    h->x[1] = (uint32_t)arg(c, 3) == 0;
    done(c, poke(c->q.pid, arg(c, 0), &hv, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

uint64_t event_new(int pid, int set, int manual)
{
    struct handle *h;
    uint64_t hv = handle_new(pid, H_EVENT, &h);
    if (hv) {
        h->x[0] = (uint64_t)set;
        h->x[1] = (uint64_t)manual;
    }
    return hv;
}

static void set_state(struct call *c, int set)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), H_EVENT);
    if (!h) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    uint32_t prev = (uint32_t)h->x[0];
    h->x[0] = (uint64_t)set;
    if (arg(c, 1))
        poke(c->q.pid, arg(c, 1), &prev, 4);
    int pid = c->q.pid;
    done(c, STATUS_SUCCESS);
    if (set)
        waits_wake(pid);
}

/* NtSetEvent(handle, prev*), NtResetEvent(handle, prev*), NtClearEvent(handle) */
void nt_set_event(struct call *c) { set_state(c, 1); }
void nt_reset_event(struct call *c) { set_state(c, 0); }
void nt_clear_event(struct call *c) { c->q.arg[1] = 0; set_state(c, 0); }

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

/* 1: satisfied (and answered) */
static int try_wait(struct waiter *w)
{
    struct handle *hs[MAXIMUM_WAIT_OBJECTS];
    if (w->keyed || !w->n)              /* (met by their partner, or their deadline, only) */
        return 0;
    int set[MAXIMUM_WAIT_OBJECTS];
    for (int i = 0; i < w->n; i++) {
        hs[i] = handle_get(w->c->q.pid, w->h[i], -1);
        if (!hs[i] || (hs[i]->kind != H_EVENT && hs[i]->kind != H_THREAD)) {
            if (hs[i])
                fprintf(stderr, "nnt: a wait on a handle of kind %d: not implemented\n", hs[i]->kind);
            done(w->c, hs[i] ? STATUS_OBJECT_TYPE_MISMATCH : STATUS_INVALID_HANDLE);
            return 1;
        }
        /* an event: set; a thread: gone */
        set[i] = hs[i]->kind == H_EVENT ? hs[i]->x[0] != 0 : thread_exited(w->c->q.pid, hs[i]->x[0]);
    }
    if (w->all) {
        for (int i = 0; i < w->n; i++)
            if (!set[i])
                return 0;
        for (int i = 0; i < w->n; i++)
            if (hs[i]->kind == H_EVENT && !hs[i]->x[1])
                hs[i]->x[0] = 0;
        done(w->c, 0);
        return 1;
    }
    for (int i = 0; i < w->n; i++)
        if (set[i]) {
            if (hs[i]->kind == H_EVENT && !hs[i]->x[1])
                hs[i]->x[0] = 0;
            done(w->c, (uint32_t)i);    /* STATUS_WAIT_0 + i */
            return 1;
        }
    return 0;
}

void waits_wake(int pid)
{
    for (struct waiter **p = &waiters; *p;) {
        struct waiter *w = *p;
        if (w->c->q.pid == pid && !w->c->busy && try_wait(w)) {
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
    if (has_timeout) {
        uint64_t mono = now_ns(CLOCK_MONOTONIC), rel;
        if (t == INT64_MIN)             /* (the least interval: for ever) */
            rel = ~0ull / 2;
        else if (t <= 0)                     /* relative, in 100 ns */
            rel = (uint64_t)-t * 100;
        else {                          /* absolute, NT time */
            uint64_t real = now_ns(CLOCK_REALTIME) / 100 + 116444736000000000ull;
            rel = (uint64_t)t > real ? ((uint64_t)t - real) * 100 : 0;
        }
        if (!rel) {
            free(w);
            done(c, STATUS_TIMEOUT);
            return;
        }
        w->deadline = mono + rel;
    }
    if (verbose)
        fprintf(stderr, "nnt:   %d/%d waits\n", c->q.pid, c->q.tid);
    w->next = waiters;
    waiters = w;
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
        w->next = waiters;
        waiters = w;
        return;
    }
    uint64_t rel = t <= 0 ? (uint64_t)-t * 100 : 0;
    if (t > 0) {
        uint64_t real = now_ns(CLOCK_REALTIME) / 100 + 116444736000000000ull;
        rel = (uint64_t)t > real ? ((uint64_t)t - real) * 100 : 0;
    }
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
    w->next = waiters;
    waiters = w;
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
    uint64_t rel;
    if (t <= 0)
        rel = (uint64_t)-t * 100;
    else {
        uint64_t real = now_ns(CLOCK_REALTIME) / 100 + 116444736000000000ull;
        rel = (uint64_t)t > real ? ((uint64_t)t - real) * 100 : 0;
    }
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
    w->next = waiters;
    waiters = w;
}

void nt_wait_for_keyed_event(struct call *c) { keyed(c, 1); }
void nt_release_keyed_event(struct call *c) { keyed(c, 2); }

/* the poll timeout (ms) to the nearest deadline; -1: none. Expired waits answered. */
int waits_expire(void)
{
    uint64_t now = now_ns(CLOCK_MONOTONIC), next = 0;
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
    return (int)((next - now + 999999) / 1000000);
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
