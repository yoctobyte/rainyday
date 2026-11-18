/* Rainyday: prctl. The process's own settings: its name, the signal its
   parent's exit sends it, whether it is a subreaper, no_new_privs, the
   dumpable flag, timer slack; the capability options are cred.c's. */
#include <stdint.h>
#include "uabi.h"
#include "proc.h"
#include "cred.h"
#include "errno.h"
#include "lib/string.h"

#define PR_SET_PDEATHSIG          1
#define PR_GET_PDEATHSIG          2
#define PR_GET_DUMPABLE           3
#define PR_SET_DUMPABLE           4
#define PR_SET_NAME               15
#define PR_GET_NAME               16
#define PR_GET_ENDIAN             19
#define PR_GET_SECCOMP            21
#define PR_SET_SECCOMP            22
#define PR_GET_TIMERSLACK         30
#define PR_SET_TIMERSLACK         29
#define PR_TASK_PERF_EVENTS_DISABLE 31
#define PR_TASK_PERF_EVENTS_ENABLE  32
#define PR_MCE_KILL               33
#define PR_MCE_KILL_GET           34
#define PR_SET_CHILD_SUBREAPER    36
#define PR_GET_CHILD_SUBREAPER    37
#define PR_SET_NO_NEW_PRIVS       38
#define PR_GET_NO_NEW_PRIVS       39
#define PR_GET_TID_ADDRESS        40
#define PR_SET_THP_DISABLE        41
#define PR_GET_THP_DISABLE        42
#define PR_GET_SPECULATION_CTRL   52
#define PR_SET_SPECULATION_CTRL   53
#define PR_SET_PTRACER            0x59616d61
#define PR_SET_VMA                0x53564d41

static int put_int(unsigned long va, int v)
{
    if (!uvm_range_ok(current, va, 4))
        return -EFAULT;
    *(int32_t *)va = v;
    return 0;
}

long sys_prctl(int option, unsigned long a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    struct proc *p = current;
    long r = cap_prctl(option, a2, a3, a4, a5);
    if (r != -ENOSYS)
        return r;
    switch (option) {
    case PR_SET_PDEATHSIG:
        if (a2 > NSIG)
            return -EINVAL;
        p->pdeathsig = (int)a2;
        return 0;
    case PR_GET_PDEATHSIG:
        return put_int(a2, p->pdeathsig);
    case PR_GET_DUMPABLE:
        return p->dumpable;
    case PR_SET_DUMPABLE:
        if (a2 > 1)
            return -EINVAL;
        p->dumpable = (int)a2;
        return 0;
    case PR_SET_NAME: {
        char name[16];
        size_t i = 0;
        for (; i < sizeof name - 1; i++) {
            if (!uvm_range_ok(p, a2 + i, 1))
                return -EFAULT;
            name[i] = *(const char *)(a2 + i);
            if (!name[i])
                break;
        }
        name[i < sizeof name ? i : sizeof name - 1] = 0;
        memcpy(p->name, name, sizeof name);
        return 0;
    }
    case PR_GET_NAME:
        if (!uvm_range_ok(p, a2, 16))
            return -EFAULT;
        memcpy((void *)a2, p->name, 16);
        ((char *)a2)[15] = 0;
        return 0;
    case PR_GET_SECCOMP:
        return p->seccomp_mode;
    case PR_SET_SECCOMP:
        return seccomp_prctl(a2, a3);
    case PR_GET_TIMERSLACK:
        return (long)p->timerslack;
    case PR_SET_TIMERSLACK:
        p->timerslack = a2 ? a2 : 50000;
        return 0;
    case PR_TASK_PERF_EVENTS_DISABLE:
    case PR_TASK_PERF_EVENTS_ENABLE:
        return 0;
    case PR_MCE_KILL:
        return a2 <= 1 ? 0 : -EINVAL;
    case PR_MCE_KILL_GET:
        return 2;                       /* PR_MCE_KILL_DEFAULT */
    case PR_SET_CHILD_SUBREAPER:
        proc_leader(p)->child_subreaper = a2 != 0;
        return 0;
    case PR_GET_CHILD_SUBREAPER:
        return put_int(a2, proc_leader(p)->child_subreaper);
    case PR_SET_NO_NEW_PRIVS:
        if (a2 != 1 || a3 || a4 || a5)
            return -EINVAL;
        p->no_new_privs = 1;
        return 0;
    case PR_GET_NO_NEW_PRIVS:
        if (a2 || a3 || a4 || a5)
            return -EINVAL;
        return p->no_new_privs;
    case PR_GET_TID_ADDRESS:
        if (!uvm_range_ok(p, a2, UWORD))
            return -EFAULT;
        put_word((void *)a2, p->clear_child_tid);   /* (an int **: the program's pointer) */
        return 0;
    case PR_SET_THP_DISABLE:
        if (a3 || a4 || a5)
            return -EINVAL;
        p->thp_disable = a2 != 0;
        return 0;
    case PR_GET_THP_DISABLE:
        if (a2 || a3 || a4 || a5)
            return -EINVAL;
        return p->thp_disable;
    case PR_GET_SPECULATION_CTRL:
        return a2 <= 2 ? 0 : -ENODEV;   /* PR_SPEC_NOT_AFFECTED */
    case PR_SET_SPECULATION_CTRL:
        return -ENXIO;
    case PR_SET_PTRACER:
    case PR_SET_VMA:
        return 0;
    }
    return -EINVAL;
}
