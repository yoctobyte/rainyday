/* kprof: a sampling profiler for the kernel's own time (ticket 0082).
   Each CPU's timer interrupt, when it lands in kernel mode, records the
   interrupted instruction's address in that CPU's ring; /proc/kprof
   (root, 0600): write 1 to clear and start, 0 to stop; read: one address a
   line (16 hex digits), every CPU's samples. tools/kprof.sh turns them into
   functions with the kernel's symbols. Off: one test per tick. */
#include <stdint.h>
#include "proc.h"
#include "kprof.h"

#define KPROF_RING 8192                 /* per CPU: 80 s at HZ 100 */

static uint64_t ring[MAXCPU][KPROF_RING];
static uint32_t used[MAXCPU];
static volatile int on;

void kprof_sample(uint64_t pc)
{
    if (!on)
        return;
    int c = (int)(this_cpu - cpus);
    if (c >= 0 && c < MAXCPU && used[c] < KPROF_RING)
        ring[c][used[c]++] = pc;
}

void kprof_set(int run)
{
    if (run) {
        on = 0;
        for (int c = 0; c < MAXCPU; c++)
            used[c] = 0;
    }
    on = run;
}

/* sample k of all (CPU by CPU): 0 past the end */
uint64_t kprof_get(uint64_t k)
{
    for (int c = 0; c < MAXCPU; c++) {
        if (k < used[c])
            return ring[c][k];
        k -= used[c];
    }
    return 0;
}
