/* Rainyday, the 32-bit ports with Linux's oldest numbers (i386, ARM): the
   calls that only programs from before Linux 2.4 make, and glibc's
   getcontext on i386: 16-bit user and group ids, signal masks of one word,
   and i386's nice, stime, signal, select by a block. Each onto the call
   that came after it. Not here: the first stat (oldstat) and uname,
   readdir. */
#include <stdint.h>
#include "asm/trap.h"
#include "asm/unistd.h"
#include "../../cred.h"
#include "../../errno.h"
#include "../../fs.h"
#include "../../kmalloc.h"
#include "../../lib/string.h"
#include "../../ns.h"
#include "../../proc.h"
#include "../../rulsw.h"
#include "../../uaccess.h"
#include "old32.h"

/* a 16-bit id in, and out: -1 stays none, one too large is the overflow id */
static uint32_t wide(uint64_t id) { return (uint16_t)id == 0xFFFF ? 0xFFFFFFFFu : (uint16_t)id; }
static uint16_t narrow(uint32_t id) { return id > 0xFFFF ? 65534 : (uint16_t)id; }

#define SA_ONESHOT 0x80000000u
#define SA_NOMASK  0x40000000u

/* room for a structure the newer call takes, below the program's stack
   pointer (as syscall.c's ilp32_time) */
static uint64_t below(struct trapframe *tf, unsigned n)
{
    return (tf_sp(tf) & ~(uint64_t)15) - 128 - n;
}

/* the actions are {handler, mask, flags, restorer} here, {handler, flags, restorer, mask[2]} there */
static long action(struct trapframe *tf, uint64_t sig, const uint32_t *act, uint32_t old[4], int want)
{
    uint64_t at = below(tf, 40);
    uint32_t k[5];
    if (act) {
        k[0] = act[0], k[1] = act[2], k[2] = act[3], k[3] = act[1], k[4] = 0;
        if (copy_to_user(at, k, sizeof k))
            return -EFAULT;
    }
    long r = syscall_run(tf, __NR_rt_sigaction, sig, act ? at : 0, want ? at + 20 : 0, 8, 0, 0);
    if (r < 0 || !want)
        return r;
    if (copy_from_user(k, at + 20, sizeof k))
        return -EFAULT;
    old[0] = k[0], old[1] = k[3], old[2] = k[1], old[3] = k[2];
    return 0;
}

static long groups(int set, int n, uint64_t list)
{
    struct proc *p = current;
    if (!set) {
        int ng = p->ngroups;
        if (n == 0)
            return ng;
        if (n < ng)
            return -EINVAL;
        uint16_t *g = kmalloc((size_t)(ng ? ng : 1) * 2);
        if (!g)
            return -ENOMEM;
        for (int i = 0; i < ng; i++)
            g[i] = narrow(userns_show(1, p->groups[i]));
        long r = copy_to_user(list, g, (uint64_t)ng * 2) ? -EFAULT : ng;
        kfree(g);
        return r;
    }
    if (!has_cap(p, CAP_SETGID) || !userns_may_setgroups(p))
        return -EPERM;
    if (n < 0 || n > NGROUPS)
        return -EINVAL;
    uint16_t *g = kmalloc((size_t)(n ? n : 1) * 2);
    uint32_t *w = groups_new(n);
    if (!g || !w) {
        kfree(g);
        groups_drop(w);
        return -ENOMEM;
    }
    long r = copy_from_user(g, list, (uint64_t)n * 2) ? -EFAULT : 0;
    for (int i = 0; i < n && !r; i++) {
        w[i] = wide(g[i]);
        if (!userns_id_mapped(p, 1, w[i]))
            r = -EINVAL;
    }
    kfree(g);
    if (r) {
        groups_drop(w);
        return r;
    }
    groups_install(p, w, n);
    return 0;
}

static long ids(int group, uint64_t a, uint64_t b, uint64_t c)
{
    struct proc *p = current;
    uint16_t r = narrow(userns_show(group, group ? p->gid : p->uid)), e = narrow(userns_show(group, group ? p->egid : p->euid)),
             s = narrow(userns_show(group, group ? p->sgid : p->suid));
    return put_user(r, a) || put_user(e, b) || put_user(s, c) ? -EFAULT : 0;
}

long old32_call(struct trapframe *tf, uint64_t nr)
{
    struct proc *p = current;
    uint64_t a = tf_arg(tf, 0), b = tf_arg(tf, 1), c = tf_arg(tf, 2);
    uint32_t w[4], o[4];
#define RUN(n, x, y, z) syscall_run(tf, n, x, y, z, 0, 0, 0)
    switch (nr) {
    case 16:  return RUN(__NR_lchown, a, wide(b), wide(c));
    case 182: return RUN(__NR_chown, a, wide(b), wide(c));
    case 95:  return RUN(__NR_fchown, a, wide(b), wide(c));
    case 23:  return RUN(__NR_setuid, wide(a), 0, 0);
    case 46:  return RUN(__NR_setgid, wide(a), 0, 0);
    case 24:  return narrow(userns_show(0, p->uid));
    case 49:  return narrow(userns_show(0, p->euid));
    case 47:  return narrow(userns_show(1, p->gid));
    case 50:  return narrow(userns_show(1, p->egid));
    case 70:  return RUN(__NR_setreuid, wide(a), wide(b), 0);
    case 71:  return RUN(__NR_setregid, wide(a), wide(b), 0);
    case 164: return RUN(__NR_setresuid, wide(a), wide(b), wide(c));
    case 170: return RUN(__NR_setresgid, wide(a), wide(b), wide(c));
    case 165: return ids(0, a, b, c);
    case 171: return ids(1, a, b, c);
    case 138: return RUN(__NR_setfsuid, wide(a), 0, 0);
    case 139: return RUN(__NR_setfsgid, wide(a), 0, 0);
    case 80:  return groups(0, (int)a, b);
    case 81:  return groups(1, (int)a, b);
    case 55:                            /* fcntl: with struct flock of 32 bits only */
        return b >= 12 && b <= 14 ? -EINVAL : RUN(__NR_fcntl, a, b, c);
    case __NR_nice: {
        int n = (int)a < -40 ? -40 : (int)a > 40 ? 40 : (int)a;
        long now = RUN(__NR_getpriority, 0, 0, 0);     /* (20 - nice) */
        n += 20 - (int)now;
        n = n < -20 ? -20 : n > 19 ? 19 : n;
        long r = RUN(__NR_setpriority, 0, 0, (uint64_t)(int64_t)n);
        return r == -EACCES ? -EPERM : r;
    }
    case __NR_sigaction: {              /* (sig, act, old) */
        if ((b && copy_from_user(w, b, 16)))
            return -EFAULT;
        long r = action(tf, a, b ? w : 0, o, c != 0);
        return r < 0 || !c ? r : copy_to_user(c, o, 16) ? -EFAULT : 0;
    }
    case __NR_sigsuspend: {             /* (-, -, mask) */
        uint32_t m[2] = { (uint32_t)c, 0 };
        uint64_t at = below(tf, 8);
        return copy_to_user(at, m, 8) ? -EFAULT : RUN(__NR_rt_sigsuspend, at, 8, 0);
    }
    case __NR_sigpending: {
        uint64_t at = below(tf, 8);
        long r = RUN(__NR_rt_sigpending, at, 8, 0);
        return r < 0 ? r : copy_from_user(w, at, 4) || copy_to_user(a, w, 4) ? -EFAULT : 0;
    }
    case __NR_sigprocmask: {            /* (how, set, old): the first 32 signals; the others stay */
        uint64_t had = p->sig_blocked, at = below(tf, 8);
        if (b) {
            if (copy_from_user(w, b, 4))
                return -EFAULT;
            w[1] = a == 2 ? (uint32_t)(had >> 32) : 0;
            long r = copy_to_user(at, w, 8) ? -EFAULT : syscall_run(tf, __NR_rt_sigprocmask, a, at, 0, 8, 0, 0);
            if (r < 0)
                return r;
        }
        w[0] = (uint32_t)had;
        return c && copy_to_user(c, w, 4) ? -EFAULT : 0;
    }
#ifdef __i386__
    case 25: {                          /* stime */
        int32_t s;
        int64_t ts[2] = { 0, 0 };
        uint64_t at = below(tf, 16);
        if (get_user(s, a))
            return -EFAULT;
        ts[0] = s;
        return copy_to_user(at, ts, 16) ? -EFAULT : RUN(__NR_clock_settime, 0, at, 0);
    }
    case 48: {                          /* signal: its handler for once */
        w[0] = (uint32_t)b, w[1] = 0, w[2] = SA_ONESHOT | SA_NOMASK, w[3] = 0;
        long r = action(tf, a, w, o, 1);
        return r < 0 ? r : (long)(int32_t)o[0];
    }
    case 68:                            /* sgetmask, ssetmask */
        return (long)(int32_t)p->sig_blocked;
    case 69: {
        uint32_t had = (uint32_t)p->sig_blocked, m[2] = { (uint32_t)a, 0 };
        uint64_t at = below(tf, 8);
        long r = copy_to_user(at, m, 8) ? -EFAULT : syscall_run(tf, __NR_rt_sigprocmask, 2, at, 0, 8, 0, 0);
        return r < 0 ? r : (long)(int32_t)had;
    }
    case 76: {                          /* getrlimit, from when 2 GiB was no limit at all */
        uint64_t l[2], at = below(tf, 16);
        long r = RUN(__NR_getrlimit, a, at, 0);
        if (r < 0 || copy_from_user(l, at, 16))
            return r < 0 ? r : -EFAULT;
        for (int i = 0; i < 2; i++)
            w[i] = l[i] > 0x7FFFFFFF ? 0x7FFFFFFF : (uint32_t)l[i];
        return copy_to_user(b, w, 8) ? -EFAULT : 0;
    }
    case 82: {                          /* select: its five arguments in memory */
        uint32_t s[5];
        int32_t tv[2];
        int64_t t[2];
        uint64_t at = below(tf, 16);
        if (copy_from_user(s, a, sizeof s) || (s[4] && copy_from_user(tv, s[4], 8)))
            return -EFAULT;
        if (s[4]) {
            t[0] = tv[0], t[1] = tv[1];
            if (copy_to_user(at, t, 16))
                return -EFAULT;
        }
        long r = syscall_run(tf, __NR_select, s[0], s[1], s[2], s[3], s[4] ? at : 0, 0);
        if (s[4] && !copy_from_user(t, at, 16)) {
            tv[0] = (int32_t)t[0], tv[1] = (int32_t)t[1];
            (void)copy_to_user(s[4], tv, 8);    /* (what is left; none told: as Linux) */
        }
        return r;
    }
#endif
    }
    return -ENOSYS;
}
