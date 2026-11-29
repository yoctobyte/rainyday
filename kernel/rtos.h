/* Rainyday: an RTOS's primitives for code written for one (rtos.c; the
   ESP32's Wi-Fi library reaches them through its OS table, ticket 0068):
   counting semaphores, recursive mutexes, message queues, event groups,
   timers. Times are kernel ticks (HZ); RTOS_FOREVER waits for ever. The
   _isr calls never block. Calls that block: from a kernel thread or a
   process in the kernel only. */
#ifndef RAINYDAY_RTOS_H
#define RAINYDAY_RTOS_H
#include <stdint.h>

#define RTOS_FOREVER 0xFFFFFFFFu

struct rtos_sem;
struct rtos_sem *rtos_sem_new(uint32_t max, uint32_t init);
void rtos_sem_free(struct rtos_sem *s);
int rtos_sem_take(struct rtos_sem *s, uint32_t ticks);       /* 1: taken; 0: timed out */
int rtos_sem_give(struct rtos_sem *s);                       /* 1; 0: already at its max */
uint32_t rtos_sem_count(struct rtos_sem *s);

struct rtos_mutex;                      /* recursive: its owner may take it again */
struct rtos_mutex *rtos_mutex_new(void);
void rtos_mutex_free(struct rtos_mutex *m);
int rtos_mutex_lock(struct rtos_mutex *m, uint32_t ticks);   /* 1; 0: timed out */
int rtos_mutex_unlock(struct rtos_mutex *m);                 /* 1; 0: not its owner */

struct rtos_queue;                      /* len items of size bytes each, copied in and out */
struct rtos_queue *rtos_queue_new(uint32_t len, uint32_t size);
void rtos_queue_free(struct rtos_queue *q);
int rtos_queue_send(struct rtos_queue *q, const void *item, uint32_t ticks, int front);   /* 1; 0: full */
int rtos_queue_send_isr(struct rtos_queue *q, const void *item, int *woke);   /* never waits; *woke: a waiter woke */
int rtos_queue_recv(struct rtos_queue *q, void *item, uint32_t ticks);         /* 1; 0: empty */
uint32_t rtos_queue_waiting(struct rtos_queue *q);

struct rtos_events;                     /* 24 bits, as FreeRTOS's */
struct rtos_events *rtos_events_new(void);
void rtos_events_free(struct rtos_events *e);
uint32_t rtos_events_set(struct rtos_events *e, uint32_t bits);     /* the bits after */
uint32_t rtos_events_clear(struct rtos_events *e, uint32_t bits);   /* the bits before */
/* until any (all: every) of bits is set or the time is up: the bits then
   (before clear_on_exit clears those asked for, when they were met) */
uint32_t rtos_events_wait(struct rtos_events *e, uint32_t bits, int clear_on_exit, int all, uint32_t ticks);

/* a timer: fn(arg) in the timer thread (not in an interrupt) after us
   microseconds (to the next tick), again each us when periodic; arm and
   disarm never block (from an interrupt too). The caller keeps the
   struct. */
struct rtos_timer {
    void (*fn)(void *);
    void *arg;
    uint64_t due, period;               /* in ticks; period 0: once */
    int armed;
    struct rtos_timer *next;
};
void rtos_timer_init(struct rtos_timer *t, void (*fn)(void *), void *arg);
void rtos_timer_arm_us(struct rtos_timer *t, uint64_t us, int periodic);
void rtos_timer_disarm(struct rtos_timer *t);
int rtos_start(void);                   /* the timer thread (once init runs); 0, or -1 */

uint32_t rtos_ms_to_ticks(uint32_t ms);  /* rounded up */
#endif
