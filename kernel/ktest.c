/* Rainyday: the kernel's own self-tests, at boot (ktest=NAME on the
   command line), once init runs: kernel threads (ticket 0068), and the
   primitives built on them. Each prints "ktest: NAME ok" or what failed. */
#include <stdint.h>
#include "ktest.h"
#include "proc.h"
#include "errno.h"
#include "kprintf.h"
#include "lib/string.h"

static const char *which;

void ktest_param(const char *name)
{
    which = name;
}

/* two threads hand a count back and forth by sleep and wakeup */
static volatile int turn, rounds_a, rounds_b;
static struct proc *ta, *tb;

static void ping(void *arg)
{
    int me = (int)(unsigned long)arg;
    for (int i = 0; i < 100; i++) {
        while (turn != me)
            sleep_nointr((void *)&turn);
        if (me == 0)
            rounds_a++;
        else
            rounds_b++;
        turn = !me;
        wakeup((void *)&turn);
    }
    if (me == 1) {
        int killed = signal_send(ta, SIGKILL);
        kprintf("ktest: kthread %s (%d and %d rounds, a signal: %d)\n",
                rounds_a == 100 && rounds_b == 100 && killed == -ESRCH ? "ok" : "FAILED", rounds_a, rounds_b,
                killed);
    }
}

void ktest_start(void)
{
    if (!which)
        return;
    if (strcmp(which, "kthread") == 0) {
        ta = kthread_create(ping, (void *)0, "ktest-a", 0);
        tb = kthread_create(ping, (void *)1, "ktest-b", 10);
        if (!ta || !tb)
            kprintf("ktest: kthread FAILED (not made)\n");
        return;
    }
    kprintf("ktest: no test %s\n", which);
}
