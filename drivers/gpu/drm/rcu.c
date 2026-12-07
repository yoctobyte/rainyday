/* drivers/gpu/drm: Linux's RCU for drmhost, in place of LinuxKPI's
   linux_rcu.c (same functions, same interface). Ours (ticket 0087).

   Why not LinuxKPI's: it keeps one ck_epoch record per CPU and lets a
   thread touch its CPU's record inside critical_enter(), which in a FreeBSD
   kernel keeps every other thread off that CPU. Here the kernel side has
   one "CPU" but many host threads running truly in parallel, and
   critical_enter is a per-thread count: readers on different threads
   raced on the one record (ck_epoch_begin/end, the TAILQ of readers), its
   count of active readers went wrong, and synchronize_rcu waited for ever
   (i915: its first client's ioctls never returned, the RCU cleaner spun).

   This one: per type, two reader counters and a phase. A reader's
   outermost rcu_read_lock takes the phase, counts itself in that phase's
   counter, and keeps the phase in its task (rcu_section); its outermost
   unlock counts itself out of the same counter. synchronize_rcu (one at a
   time per type) flips the phase, then waits for the old phase's counter
   to drain: a reader counted there before the flip is waited for; one that
   counts itself there after the wait looked at it started after the
   updater's changes were visible (sequentially consistent atomics), so it
   cannot see what was removed. New readers go to the new phase, so the
   wait ends. Readers may sleep (the sleepable type; and any thread here
   can be preempted); the wait yields, then sleeps a tick at a time.

   call_rcu: as LinuxKPI's, the callbacks queued per type and run by a task
   on linux_irq_work_tq after a synchronize_rcu (kfree_rcu's offsets
   below LINUX_KFREE_RCU_OFFSET_MAX freed directly); rcu_barrier drains
   that task. SRCU is the sleepable type, as LinuxKPI has it. */
#include <sys/types.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/sx.h>
#include <sys/queue.h>
#include <sys/taskqueue.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/srcu.h>
#include <linux/slab.h>
#include <linux/kernel.h>
#include <linux/compat.h>
#include <linux/llist.h>
#include <linux/irq_work.h>

struct callback_head {
    union {
        STAILQ_ENTRY(callback_head) entry;
        struct llist_node node;
    };
    rcu_callback_t func;
};
CTASSERT(sizeof(struct rcu_head) == sizeof(struct callback_head));

static struct rd_rcu {
    volatile unsigned phase;
    volatile long readers[2];
    struct sx sync;                     /* (one synchronize at a time) */
    struct llist_head cb_head;
    struct task task;
} rd_rcu[RCU_TYPE_MAX];

static void rd_rcu_cleaner(void *context, int pending);

static void rd_rcu_init(void *arg)
{
    (void)arg;
    for (int t = 0; t < RCU_TYPE_MAX; t++) {
        sx_init(&rd_rcu[t].sync, "rcu sync");
        init_llist_head(&rd_rcu[t].cb_head);
        TASK_INIT(&rd_rcu[t].task, 0, rd_rcu_cleaner, &rd_rcu[t]);
    }
}
SYSINIT(rd_rcu, SI_SUB_CPU, SI_ORDER_ANY, rd_rcu_init, NULL);

void linux_rcu_read_lock(unsigned type)
{
    struct task_struct *ts = current;
    if (++ts->rcu_recurse[type] != 1)
        return;
    struct rd_rcu *r = &rd_rcu[type];
    unsigned p = __atomic_load_n(&r->phase, __ATOMIC_SEQ_CST) & 1;
    __atomic_add_fetch(&r->readers[p], 1, __ATOMIC_SEQ_CST);
    ts->rcu_section[type] = p;
}

void linux_rcu_read_unlock(unsigned type)
{
    struct task_struct *ts = current;
    if (ts->rcu_recurse[type] <= 0)
        panic("rcu_read_unlock: not in a read section");
    if (--ts->rcu_recurse[type] != 0)
        return;
    __atomic_sub_fetch(&rd_rcu[type].readers[ts->rcu_section[type] & 1], 1, __ATOMIC_SEQ_CST);
}

bool linux_rcu_read_lock_held(unsigned type)
{
    return !__current_unallocated(curthread) && current->rcu_recurse[type] != 0;
}

void linux_synchronize_rcu(unsigned type)
{
    struct rd_rcu *r = &rd_rcu[type];
    struct task_struct *ts = __current_unallocated(curthread) ? NULL : current;
    if (ts && ts->rcu_recurse[type])
        panic("synchronize_rcu inside an RCU read section of its own type");
    sx_xlock(&r->sync);
    unsigned old = __atomic_fetch_xor(&r->phase, 1, __ATOMIC_SEQ_CST) & 1;
    for (int spins = 0; __atomic_load_n(&r->readers[old], __ATOMIC_SEQ_CST) != 0; spins++) {
        if (spins < 100)
            kern_yield(PRI_USER);
        else
            pause("rcu", 1);
    }
    sx_xunlock(&r->sync);
}

static void rd_rcu_cleaner(void *context, int pending)
{
    struct rd_rcu *r = context;
    struct callback_head *rcu;
    struct llist_node *node, *next;
    STAILQ_HEAD(, callback_head) tmp;
    (void)pending;
    STAILQ_INIT(&tmp);
    llist_for_each_safe(node, next, llist_del_all(&r->cb_head)) {
        rcu = container_of(node, struct callback_head, node);
        STAILQ_INSERT_HEAD(&tmp, rcu, entry);  /* (llist is newest first: back to order) */
    }
    linux_synchronize_rcu((unsigned)(r - rd_rcu));
    while ((rcu = STAILQ_FIRST(&tmp)) != NULL) {
        STAILQ_REMOVE_HEAD(&tmp, entry);
        uintptr_t offset = (uintptr_t)rcu->func;
        if (offset < LINUX_KFREE_RCU_OFFSET_MAX)
            kfree((char *)rcu - offset);
        else
            rcu->func((struct rcu_head *)rcu);
    }
}

void linux_rcu_barrier(unsigned type)
{
    taskqueue_drain(linux_irq_work_tq, &rd_rcu[type].task);
}

void linux_call_rcu(unsigned type, struct rcu_head *context, rcu_callback_t func)
{
    struct callback_head *rcu = (struct callback_head *)context;
    rcu->func = func;
    llist_add(&rcu->node, &rd_rcu[type].cb_head);
    taskqueue_enqueue(linux_irq_work_tq, &rd_rcu[type].task);
}

int init_srcu_struct(struct srcu_struct *srcu) { (void)srcu; return 0; }
void cleanup_srcu_struct(struct srcu_struct *srcu) { (void)srcu; }

int srcu_read_lock(struct srcu_struct *srcu)
{
    (void)srcu;
    linux_rcu_read_lock(RCU_TYPE_SLEEPABLE);
    return 0;
}

void srcu_read_unlock(struct srcu_struct *srcu, int key)
{
    (void)srcu; (void)key;
    linux_rcu_read_unlock(RCU_TYPE_SLEEPABLE);
}

void synchronize_srcu(struct srcu_struct *srcu)
{
    (void)srcu;
    linux_synchronize_rcu(RCU_TYPE_SLEEPABLE);
}

void srcu_barrier(struct srcu_struct *srcu)
{
    (void)srcu;
    linux_rcu_barrier(RCU_TYPE_SLEEPABLE);
}
