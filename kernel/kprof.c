/* kprof: where the kernel's time goes (ticket 0082). The kernel runs with
   interrupts off except when idle, so a timer's samples would only ever
   see the idle loop; instead each syscall's own CPU time (its thread's
   accounted time from entry to return: waiting for the big lock included,
   sleeping not) is added up by process and syscall number, and each
   trap's and device interrupt's handling time by vector. /proc/kprof (root, 0600):
   write 1 to clear and start, 0 to stop; read: one line each,
   "name tgid what count ns", what a syscall number, vecN (a trap or
   interrupt from that process's user mode, or from idle: "-"), or lockN
   (syscall N's wait for the big lock at entry: within N's own time).
   tools/kprof.sh sorts and names them. Off: one test per call.
   Called with the big lock held (both ends of a syscall, the interrupt
   path), so the table needs no lock of its own. */
#include <stdint.h>
#include "proc.h"
#include "kprof.h"
#include "config.h"
#include "kprintf.h"
uint64_t clock_ns(void);

#define KPROF_SLOTS CONFIG_KPROF_SLOTS     /* the profile's (Makefile default 1024) */

struct slot {
    int tgid, what;                     /* a syscall number; 100000 + a trap's vector; 300000 + a syscall's lock wait */
    char name[16];
    uint64_t n, ns;
};

static struct slot slots[KPROF_SLOTS];
static struct slot lost;                /* what found no place (said in the report's last line) */
#define PROBES 16                       /* looked at for a place: a full table searched whole at every event made
                                           the machine twice as slow as it was, after some 24 processes (0223) */
int kprof_on;

/* the big lock's holding, in pieces: each piece is added to what held it
   (a syscall, a trap, the scheduler) when the next begins or the lock is
   let go. Only the holder calls it, so one set of variables does */
static uint64_t hold_t0;
static int hold_what;
static struct proc *hold_p;

void kprof_hold(struct proc *p, int what)
{
    if (!kprof_on) {
        hold_what = 0;
        return;
    }
    uint64_t now = clock_ns();
    if (hold_what)
        kprof_add(hold_p, hold_what, now - hold_t0);
    hold_what = what;
    hold_p = p;
    hold_t0 = now;
}

void kprof_add(struct proc *p, int what, uint64_t ns)
{
    int tgid = p ? p->tgid : 0;
    uint32_t h = ((uint32_t)tgid * 2654435761u ^ (uint32_t)what * 40503u) % KPROF_SLOTS;
    for (int i = 0; i < PROBES; i++) {
        struct slot *s = &slots[(h + (uint32_t)i) % KPROF_SLOTS];
        if (s->n && (s->tgid != tgid || s->what != what))
            continue;
        if (!s->n) {
            s->tgid = tgid;
            s->what = what;
            for (int k = 0; k < 15; k++)
                s->name[k] = p ? p->name[k] : "-"[k < 1 ? k : 1];
            s->name[15] = 0;
        }
        s->n++;
        s->ns += ns;
        return;
    }
    lost.n++;
    lost.ns += ns;
}

void kprof_set(int run)
{
    kprof_on = 0;
    hold_what = 0;
    if (run)
        for (int i = 0; i < KPROF_SLOTS; i++)
            slots[i].n = 0;
    if (run)
        lost.n = lost.ns = 0;
    kprof_on = run;
}

/* line k of the report (0: past the end) into b */
int kprof_line(int k, char *b, int n)
{
    for (int i = 0; i < KPROF_SLOTS; i++) {
        struct slot *s = &slots[i];
        if (!s->n || k--)
            continue;
        char what[16];
        if (s->what & KPROF_WAKE)
            ksnprintf(what, sizeof what, "wake%x", s->what & 0x3FFFFFF);
        else if (s->what >= KPROF_HOLD_SCHED)
            ksnprintf(what, sizeof what, "sched");
        else if (s->what >= KPROF_HOLD_TRAP)
            ksnprintf(what, sizeof what, "hvec%d", s->what - KPROF_HOLD_TRAP);
        else if (s->what >= KPROF_HOLD_SYS)
            ksnprintf(what, sizeof what, "hold%d", s->what - KPROF_HOLD_SYS);
        else if (s->what >= 300000)
            ksnprintf(what, sizeof what, "lock%d", s->what - 300000);
        else if (s->what >= 100000)
            ksnprintf(what, sizeof what, "vec%d", s->what - 100000);
        else
            ksnprintf(what, sizeof what, "%d", s->what);
        return ksnprintf(b, (size_t)n, "%s %d %s %llu %llu\n", s->name[0] ? s->name : "-", s->tgid, what,
                         (unsigned long long)s->n, (unsigned long long)s->ns);
    }
    if (lost.n && k == 0)
        return ksnprintf(b, (size_t)n, "- 0 lost %llu %llu\n", (unsigned long long)lost.n, (unsigned long long)lost.ns);
    return 0;
}
