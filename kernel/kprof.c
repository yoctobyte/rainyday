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
#include "kprintf.h"

#define KPROF_SLOTS 1024

struct slot {
    int tgid, what;                     /* a syscall number; 100000 + a trap's vector; 300000 + a syscall's lock wait */
    char name[16];
    uint64_t n, ns;
};

static struct slot slots[KPROF_SLOTS];
int kprof_on;

void kprof_add(struct proc *p, int what, uint64_t ns)
{
    int tgid = p ? p->tgid : 0;
    uint32_t h = ((uint32_t)tgid * 2654435761u ^ (uint32_t)what * 40503u) % KPROF_SLOTS;
    for (int i = 0; i < KPROF_SLOTS; i++) {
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
}

void kprof_set(int run)
{
    kprof_on = 0;
    if (run)
        for (int i = 0; i < KPROF_SLOTS; i++)
            slots[i].n = 0;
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
        if (s->what >= 300000)
            ksnprintf(what, sizeof what, "lock%d", s->what - 300000);
        else if (s->what >= 100000)
            ksnprintf(what, sizeof what, "vec%d", s->what - 100000);
        else
            ksnprintf(what, sizeof what, "%d", s->what);
        return ksnprintf(b, (size_t)n, "%s %d %s %llu %llu\n", s->name[0] ? s->name : "-", s->tgid, what,
                         (unsigned long long)s->n, (unsigned long long)s->ns);
    }
    return 0;
}
