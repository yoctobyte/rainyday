/* Rainyday: an RTOS's primitives (rtos.h), on the kernel's sleep and
   wakeup. Kernel code runs with interrupts masked under the big lock
   (handlers run while the kernel idles or a program runs), so on one CPU
   these need no lock of their own against an interrupt handler: the
   ESP32-S3's Wi-Fi runs on one. A wait with a time limit sleeps to its
   deadline tick and looks again. */
#include <stdint.h>
#include "rtos.h"
#include "proc.h"
#include "kmalloc.h"
#include "kprintf.h"
#include "lib/string.h"

uint32_t rtos_ms_to_ticks(uint32_t ms)
{
    return (uint32_t)(((uint64_t)ms * HZ + 999) / 1000);
}

/* wait on chan until cond(arg) holds or tmo ticks pass (RTOS_FOREVER: no
   limit; 0: look once); 1: it holds */
static int wait_for(void *chan, int (*cond)(void *), void *arg, uint32_t tmo)
{
    uint64_t until = tmo == RTOS_FOREVER ? 0 : ticks + tmo;
    for (;;) {
        if (cond(arg))
            return 1;
        if (tmo == 0 || (until && ticks >= until))
            return 0;
        if (until)
            sleep_nointr_until(chan, until);
        else
            sleep_nointr(chan);
    }
}

/* ---- semaphores ---- */
struct rtos_sem { uint32_t count, max; };

struct rtos_sem *rtos_sem_new(uint32_t max, uint32_t init)
{
    struct rtos_sem *s = kzalloc(sizeof *s);
    if (s) {
        s->max = max ? max : 1;
        s->count = init > s->max ? s->max : init;
    }
    return s;
}

void rtos_sem_free(struct rtos_sem *s)
{
    kfree(s);
}

static int sem_has(void *a)
{
    return ((struct rtos_sem *)a)->count > 0;
}

int rtos_sem_take(struct rtos_sem *s, uint32_t t)
{
    if (!wait_for(s, sem_has, s, t))
        return 0;
    s->count--;
    return 1;
}

int rtos_sem_give(struct rtos_sem *s)
{
    if (s->count >= s->max)
        return 0;
    s->count++;
    wakeup(s);
    return 1;
}

uint32_t rtos_sem_count(struct rtos_sem *s)
{
    return s->count;
}

/* ---- recursive mutexes ---- */
struct rtos_mutex { struct proc *owner; uint32_t depth; };

struct rtos_mutex *rtos_mutex_new(void)
{
    return kzalloc(sizeof(struct rtos_mutex));
}

void rtos_mutex_free(struct rtos_mutex *m)
{
    kfree(m);
}

static int mutex_free_for_me(void *a)
{
    struct rtos_mutex *m = a;
    return !m->owner || m->owner == current;
}

int rtos_mutex_lock(struct rtos_mutex *m, uint32_t t)
{
    struct proc *me = current;
    if (!wait_for(m, mutex_free_for_me, m, t))
        return 0;
    m->owner = me;
    m->depth++;
    return 1;
}

int rtos_mutex_unlock(struct rtos_mutex *m)
{
    if (m->owner != current || !m->depth)
        return 0;
    if (--m->depth == 0) {
        m->owner = 0;
        wakeup(m);
    }
    return 1;
}

/* ---- queues ---- */
struct rtos_queue {
    uint32_t len, size, head, count;
    int recv_waiting;                   /* (for _isr's "a waiter woke") */
    uint8_t *buf;
};

struct rtos_queue *rtos_queue_new(uint32_t len, uint32_t size)
{
    if (!len || !size)
        return 0;
    struct rtos_queue *q = kzalloc(sizeof *q);
    if (!q)
        return 0;
    q->buf = kmalloc((size_t)len * size);
    if (!q->buf) {
        kfree(q);
        return 0;
    }
    q->len = len;
    q->size = size;
    return q;
}

void rtos_queue_free(struct rtos_queue *q)
{
    if (q) {
        kfree(q->buf);
        kfree(q);
    }
}

static void put(struct rtos_queue *q, const void *item, int front)
{
    uint32_t at;
    if (front) {
        q->head = (q->head + q->len - 1) % q->len;
        at = q->head;
    } else
        at = (q->head + q->count) % q->len;
    memcpy(q->buf + (size_t)at * q->size, item, q->size);
    q->count++;
}

static int queue_room(void *a)
{
    struct rtos_queue *q = a;
    return q->count < q->len;
}

static int queue_has(void *a)
{
    return ((struct rtos_queue *)a)->count > 0;
}

int rtos_queue_send(struct rtos_queue *q, const void *item, uint32_t t, int front)
{
    if (!wait_for(&q->len, queue_room, q, t))
        return 0;
    put(q, item, front);
    wakeup(&q->count);
    return 1;
}

int rtos_queue_send_isr(struct rtos_queue *q, const void *item, int *woke)
{
    if (q->count >= q->len)
        return 0;
    put(q, item, 0);
    if (woke && q->recv_waiting)
        *woke = 1;
    wakeup(&q->count);
    return 1;
}

int rtos_queue_recv(struct rtos_queue *q, void *item, uint32_t t)
{
    q->recv_waiting++;
    int ok = wait_for(&q->count, queue_has, q, t);
    q->recv_waiting--;
    if (!ok)
        return 0;
    memcpy(item, q->buf + (size_t)q->head * q->size, q->size);
    q->head = (q->head + 1) % q->len;
    q->count--;
    wakeup(&q->len);
    return 1;
}

uint32_t rtos_queue_waiting(struct rtos_queue *q)
{
    return q->count;
}

/* ---- event groups ---- */
struct rtos_events { uint32_t bits; };

struct rtos_events *rtos_events_new(void)
{
    return kzalloc(sizeof(struct rtos_events));
}

void rtos_events_free(struct rtos_events *e)
{
    kfree(e);
}

uint32_t rtos_events_set(struct rtos_events *e, uint32_t bits)
{
    e->bits |= bits & 0xFFFFFFu;
    wakeup(e);
    return e->bits;
}

uint32_t rtos_events_clear(struct rtos_events *e, uint32_t bits)
{
    uint32_t before = e->bits;
    e->bits &= ~bits;
    return before;
}

struct ev_want { struct rtos_events *e; uint32_t bits; int all; };

static int events_met(void *a)
{
    struct ev_want *w = a;
    return w->all ? (w->e->bits & w->bits) == w->bits : (w->e->bits & w->bits) != 0;
}

uint32_t rtos_events_wait(struct rtos_events *e, uint32_t bits, int clear_on_exit, int all, uint32_t t)
{
    struct ev_want w = { e, bits, all };
    int met = wait_for(e, events_met, &w, t);
    uint32_t got = e->bits;
    if (met && clear_on_exit)
        e->bits &= ~bits;
    return got;
}

/* ---- timers: a list kept in order of due tick, run by one thread ---- */
static struct rtos_timer *timers;
static struct proc *timer_thread;
static int timer_chan;

static void unlink_timer(struct rtos_timer *t)
{
    for (struct rtos_timer **pp = &timers; *pp; pp = &(*pp)->next)
        if (*pp == t) {
            *pp = t->next;
            break;
        }
    t->armed = 0;
}

static void link_timer(struct rtos_timer *t)
{
    struct rtos_timer **pp = &timers;
    while (*pp && (*pp)->due <= t->due)
        pp = &(*pp)->next;
    t->next = *pp;
    *pp = t;
    t->armed = 1;
}

void rtos_timer_init(struct rtos_timer *t, void (*fn)(void *), void *arg)
{
    memset(t, 0, sizeof *t);
    t->fn = fn;
    t->arg = arg;
}

void rtos_timer_arm_us(struct rtos_timer *t, uint64_t us, int periodic)
{
    if (t->armed)
        unlink_timer(t);
    uint64_t k = (us * HZ + 999999) / 1000000;
    if (!k)
        k = 1;
    t->due = ticks + k;
    t->period = periodic ? k : 0;
    link_timer(t);
    wakeup(&timer_chan);
}

void rtos_timer_disarm(struct rtos_timer *t)
{
    if (t->armed)
        unlink_timer(t);
}

static void timer_main(void *arg)
{
    (void)arg;
    for (;;) {
        while (timers && timers->due <= ticks) {
            struct rtos_timer *t = timers;
            unlink_timer(t);
            if (t->period) {
                t->due += t->period;
                link_timer(t);
            }
            t->fn(t->arg);
        }
        if (timers)
            sleep_nointr_until(&timer_chan, timers->due);
        else
            sleep_nointr(&timer_chan);
    }
}

int rtos_start(void)
{
    if (timer_thread)
        return 0;
    timer_thread = kthread_create(timer_main, 0, "rtos-timer", 23);
    return timer_thread ? 0 : -1;
}
