/* Magic SysRq (ticket 0062): a way in when user space is gone. From any
   keyboard (Alt+SysRq+key), the serial console (a BREAK, then the key
   within 5 s) and /proc/sysrq-trigger (root; no mask). kernel.sysrq
   (/proc/sys/kernel/sysrq) is Linux's mask for the first two: 0 none,
   1 all, else bits (8: process dumps, t and w; 128: reboot, b). Default
   176, Linux distributions' (sync, remount, reboot).
     t  each task: pid, name, state, what it sleeps on, its deadline
     w  only those in uninterruptible sleep (D)
     b  restart at once (no sync, as Linux's)
     h  (or any other key) the list
   Runs where it is raised: in the interrupt, which holds the kernel lock
   (so the table is steady); a CPU that holds the lock for ever keeps the
   interrupt from running: then SysRq cannot help. */
#include <stdint.h>
#include "proc.h"
#include "ns.h"
#include "kprintf.h"
#include "asm/setup.h"
#include "sysrq.h"

int sysrq_mask = 176;

static const char *state_name(struct proc *p)
{
    switch (p->state) {
    case P_RUNNING:  return "R (running)";
    case P_RUNNABLE: return "R (runnable)";
    case P_SLEEPING: return p->nointr ? "D (disk sleep)" : "S (sleeping)";
    case P_ZOMBIE:   return "Z (zombie)";
    case P_STOPPED:  return "T (stopped)";
    case P_EMBRYO:   return "N (new)";
    default:         return "?";
    }
}

static void tasks(int only_d)
{
    int n = 0;
    kprintf("sysrq: %s\n", only_d ? "tasks in uninterruptible sleep" : "tasks");
    kprintf("  pid   ppid  name             state           waits on            syscall  deadline\n");
    for (int i = 0; i < NPROC; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED || (only_d && !(p->state == P_SLEEPING && p->nointr)))
            continue;
        n++;
        kprintf("  %-5d %-5d %-16s %-15s", p->pid, p->parent ? p->parent->pid : 0,
                p->name, state_name(p));
        if (p->state == P_SLEEPING && p->chan)
            kprintf(" %p", p->chan);
        else
            kprintf(" %-18s", "-");
        if (p->state == P_SLEEPING)
            kprintf("  %-7ld", p->sys_nr);
        if (p->wake_tick)
            kprintf("  in %lu ms", (unsigned long)((p->wake_tick > ticks ? p->wake_tick - ticks : 0) * 1000 / HZ));
        kprintf("\n");
    }
    kprintf("sysrq: %d %s\n", n, only_d ? "blocked" : "tasks");
}

static const struct {
    char key;
    int bit;
    const char *what;
} ops[] = {
    { 'b', 128, "reboot" },
    { 't', 8, "show-task-states" },
    { 'w', 8, "show-blocked-tasks" },
};

void sysrq_handle(int key, int checked)
{
    if (key >= 'A' && key <= 'Z')
        key += 'a' - 'A';
    for (unsigned i = 0; i < sizeof ops / sizeof ops[0]; i++) {
        if (ops[i].key != key)
            continue;
        if (checked && sysrq_mask != 1 && !(sysrq_mask & ops[i].bit)) {
            kprintf("sysrq: This sysrq operation is disabled.\n");
            return;
        }
        kprintf("sysrq: %s\n", ops[i].what);
        if (key == 'b') {
            kprintf("sysrq: Resetting\n");
            machine_stop_others();
            machine_restart();
            kprintf("sysrq: the restart did not happen\n");
        } else {
            tasks(key == 'w');
        }
        return;
    }
    kprintf("sysrq: HELP : reboot(b) show-task-states(t) show-blocked-tasks(w)\n");
}

/* a keyboard's keys, as Linux key codes: Alt held, SysRq held, then a key.
   1: the key is SysRq's, not the console's (the key's release too) */
static int alt, sysrq_down, swallow[256];

static char letter(int code)
{
    static const char row1[] = "qwertyuiop", row2[] = "asdfghjkl", row3[] = "zxcvbnm";
    if (code >= 16 && code <= 25)
        return row1[code - 16];
    if (code >= 30 && code <= 38)
        return row2[code - 30];
    if (code >= 44 && code <= 50)
        return row3[code - 44];
    if (code >= 2 && code <= 10)
        return (char)('1' + code - 2);
    return code == 11 ? '0' : 0;
}

int sysrq_key(int code, int value)
{
    if (code < 0 || code > 255)
        return 0;
    if (code == 56 || code == 100)      /* KEY_LEFTALT, KEY_RIGHTALT */
        alt = value != 0;
    if (code == 99) {                   /* KEY_SYSRQ */
        sysrq_down = value != 0;
        return alt;                     /* (Alt+SysRq: not a print-screen) */
    }
    if (value == 0 && swallow[code]) {
        swallow[code] = 0;
        return 1;
    }
    if (value == 1 && alt && sysrq_down) {
        char c = letter(code);
        swallow[code] = 1;
        if (sysrq_mask != 0)
            sysrq_handle(c ? c : '?', 1);
        return 1;
    }
    return value == 2 && swallow[code];  /* (its repeats) */
}

/* the serial console: a BREAK (its NUL byte swallowed), then within 5 s
   the key. 1: the byte is SysRq's */
static uint64_t break_until[8];

int sysrq_serial(int port, int brk, char c)
{
    if (port < 0 || port >= 8)
        return 0;
    if (brk) {
        break_until[port] = ticks + 5 * HZ;
        return 1;
    }
    if (break_until[port] && ticks < break_until[port]) {
        break_until[port] = 0;
        if (sysrq_mask != 0)
            sysrq_handle(c, 1);
        return 1;
    }
    break_until[port] = 0;
    return 0;
}
