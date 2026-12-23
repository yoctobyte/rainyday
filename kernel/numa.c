/* Rainyday: the NUMA memory policy calls, on a machine of one node. As Linux
 * with CONFIG_NUMA on such a machine: a policy is kept per process
 * (set_mempolicy) and per region (mbind) and read back (get_mempolicy);
 * node masks are cut to the nodes there are, node 0; a mask that is left
 * empty where a node is needed is refused. Pages are never moved, there
 * being nowhere to move them: migrate_pages and move_pages report every
 * page as on node 0.
 */
#include <stdint.h>
#include "proc.h"
#include "ns.h"
#include "mm.h"
#include "cred.h"
#include "errno.h"
#include "fs.h"
#include "lib/string.h"
#include "uaccess.h"
#include "uabi.h"

#define MPOL_DEFAULT             0
#define MPOL_PREFERRED           1
#define MPOL_BIND                2
#define MPOL_INTERLEAVE          3
#define MPOL_LOCAL               4
#define MPOL_PREFERRED_MANY      5
#define MPOL_WEIGHTED_INTERLEAVE 6
#define MPOL_MAX                 7

#define MPOL_F_NUMA_BALANCING (1 << 13)
#define MPOL_F_RELATIVE_NODES (1 << 14)
#define MPOL_F_STATIC_NODES   (1 << 15)
#define MPOL_MODE_FLAGS (MPOL_F_STATIC_NODES | MPOL_F_RELATIVE_NODES | MPOL_F_NUMA_BALANCING)

#define MPOL_F_NODE         1           /* get_mempolicy's flags */
#define MPOL_F_ADDR         2
#define MPOL_F_MEMS_ALLOWED 4

#define MPOL_MF_STRICT   1              /* mbind's, move_pages's */
#define MPOL_MF_MOVE     2
#define MPOL_MF_MOVE_ALL 4

#define MAX_NUMNODES 1024               /* as Linux's x86-64 configurations */

/* a user node mask of maxnode bits: is node 0 in it? -1: a bad mask */
static int read_mask(unsigned long umask, uint64_t maxnode, int *has0, int *empty, uint64_t *low)
{
    *has0 = 0;
    *empty = 1;
    *low = 0;
    if (!umask || maxnode == 0)
        return 0;
    maxnode--;                          /* (Linux's off-by-one, kept by every libnuma) */
    if (maxnode > PAGE_SIZE * 8)
        return -EINVAL;
    if (maxnode == 0)
        return 0;
    uint64_t words = (maxnode + 63) / 64;
    uint64_t m[32];                     /* (copied in a piece at a time) */
    for (uint64_t i = 0; i < words; i++) {
        if (i % 32 == 0) {
            uint64_t k = words - i < 32 ? words - i : 32;
            if (copy_from_user(m, umask + i * 8, k * 8))
                return -EFAULT;
        }
        uint64_t w = m[i % 32];
        uint64_t first = i * 64;
        if (maxnode - first < 64)
            w &= (1ULL << (maxnode - first)) - 1;
        if (!w)
            continue;
        if (first >= MAX_NUMNODES)
            return -EINVAL;             /* a node past any there could be */
        *empty = 0;
        if (i == 0) {
            *low = w;
            *has0 = (int)(w & 1);
        }
    }
    return 0;
}

/* a mode and its mask as set_mempolicy and mbind check them: the mode, or
   an error; *nodes, the mask to keep */
static int check_policy(int mode, uint64_t umask, uint64_t maxnode, uint64_t *nodes)
{
    int flags = mode & MPOL_MODE_FLAGS;
    mode &= ~MPOL_MODE_FLAGS;
    if (mode < 0 || mode >= MPOL_MAX)
        return -EINVAL;
    if ((flags & MPOL_F_STATIC_NODES) && (flags & MPOL_F_RELATIVE_NODES))
        return -EINVAL;
    if ((flags & MPOL_F_NUMA_BALANCING) && mode != MPOL_BIND && mode != MPOL_PREFERRED_MANY)
        return -EINVAL;
    int has0, empty;
    int r = read_mask(umask, maxnode, &has0, &empty, nodes);
    if (r < 0)
        return r;
    /* a mask kept as given (static, relative) is read back so; otherwise
       it is what is left of it, node 0 */
    if (!(flags & (MPOL_F_STATIC_NODES | MPOL_F_RELATIVE_NODES)))
        *nodes = has0;
    switch (mode) {
    case MPOL_DEFAULT:
        return empty ? MPOL_DEFAULT : -EINVAL;
    case MPOL_LOCAL:
        if (!empty || flags)
            return -EINVAL;
        return MPOL_LOCAL;
    case MPOL_PREFERRED:
        if (empty) {
            if (flags & (MPOL_F_STATIC_NODES | MPOL_F_RELATIVE_NODES))
                return -EINVAL;
            return MPOL_LOCAL;          /* preferred, no node: the local one */
        }
        break;
    }
    /* the rest need a node there is (relative masks name nodes by place) */
    if (empty || (!has0 && !(flags & MPOL_F_RELATIVE_NODES)))
        return -EINVAL;
    return mode | flags;
}

long sys_set_mempolicy(int mode, uint64_t umask, uint64_t maxnode)
{
    uint64_t nodes;
    int r = check_policy(mode, umask, maxnode, &nodes);
    if (r < 0)
        return r;
    current->mpol = r;
    current->mpol_nodes = nodes;
    return 0;
}

/* a mask (nodes 0..63), maxnode bits, to the user */
static int write_mask(unsigned long umask, uint64_t maxnode, uint64_t nodes)
{
    if (!umask)
        return 0;
    if (maxnode < 1)                    /* (nr_node_ids, 1) */
        return -EINVAL;
    uint64_t bytes = ((maxnode - 1 + 63) / 64) * 8;
    if (bytes > PAGE_SIZE)
        return -EINVAL;
    if (bytes == 0)
        return 0;
    uint64_t bits = maxnode - 1;
    if (bits < 64)
        nodes &= (1ULL << bits) - 1;
    uint8_t b[256];                     /* the first word, then zeros */
    memset(b, 0, sizeof b);
    for (uint64_t i = 0; i < 8; i++)
        b[i] = (uint8_t)(nodes >> (8 * i));
    for (uint64_t done = 0; done < bytes;) {
        uint64_t k = bytes - done < sizeof b ? bytes - done : sizeof b;
        if (copy_to_user(umask + done, b, k))
            return -EFAULT;
        if (!done)
            memset(b, 0, 8);
        done += k;
    }
    return 0;
}

long sys_get_mempolicy(unsigned long upolicy, uint64_t umask, uint64_t maxnode, uint64_t addr,
                       uint64_t flags)
{
    if (flags & ~(uint64_t)(MPOL_F_NODE | MPOL_F_ADDR | MPOL_F_MEMS_ALLOWED))
        return -EINVAL;
    if (umask && maxnode < 1)
        return -EINVAL;
    int32_t policy;
    uint64_t nodes;
    if (flags & MPOL_F_MEMS_ALLOWED) {
        if (flags & (MPOL_F_NODE | MPOL_F_ADDR))
            return -EINVAL;
        policy = 0;
        nodes = 1;
    } else if (flags & MPOL_F_ADDR) {
        struct vma *v = uvm_find(current, addr);
        if (!v)
            return -EFAULT;
        if (flags & MPOL_F_NODE) {
            if (uvm_fault_wait(current, addr, 0) < 0)
                return -EFAULT;
            policy = 0;                 /* the node the page is on */
        } else {
            policy = v->mpol;
        }
        nodes = v->mpol_nodes;
    } else {
        if (addr)
            return -EINVAL;
        int m = current->mpol & ~MPOL_MODE_FLAGS;
        if (flags & MPOL_F_NODE) {
            if (m != MPOL_INTERLEAVE && m != MPOL_WEIGHTED_INTERLEAVE)
                return -EINVAL;
            policy = 0;                 /* the next node interleaving uses */
        } else {
            policy = current->mpol;
        }
        nodes = current->mpol_nodes;
    }
    int r = write_mask(umask, maxnode, nodes);
    if (r < 0)
        return r;
    if (upolicy && put_user(policy, upolicy))
        return -EFAULT;
    return 0;
}

long sys_mbind(uint64_t start, uint64_t len, int mode, uint64_t umask, uint64_t maxnode,
               unsigned flags)
{
    if (flags & ~(unsigned)(MPOL_MF_STRICT | MPOL_MF_MOVE | MPOL_MF_MOVE_ALL))
        return -EINVAL;
    if ((flags & MPOL_MF_MOVE_ALL) && !capable(CAP_SYS_NICE))
        return -EPERM;
    if (start & (PAGE_SIZE - 1))
        return -EINVAL;
    if ((mode & ~MPOL_MODE_FLAGS) == MPOL_DEFAULT && (mode & MPOL_MODE_FLAGS))
        return -EINVAL;
    uint64_t rlen = PAGE_ROUND_UP(len);
    if (rlen < len || start + rlen < start)
        return -EINVAL;
    uint64_t nodes;
    int r = check_policy(mode, umask, maxnode, &nodes);
    if (r < 0)
        return r;
    uint64_t end = start + rlen;
    if (end == start)
        return 0;
    struct proc *p = current;
    for (uint64_t va = start; va < end;) {
        struct vma *v = uvm_find(p, va);
        if (!v)
            return -EFAULT;
        va = v->end;
    }
    if (uvm_split(p, start, end) < 0)
        return -ENOMEM;
    for (struct vma *v = p->mm->vmas; v; v = v->next)
        if (v->start >= start && v->end <= end && v->start < v->end)
        {
            v->mpol = r;
            v->mpol_nodes = nodes;
        }
    return 0;
}

/* the process a pid names (0: the caller), if the caller may move its pages */
static struct proc *target(int pid, long *err)
{
    struct proc *t = pid ? proc_find_user(pid) : current;
    if (!t || t->state == P_UNUSED || t->state == P_ZOMBIE || !t->mm) {
        *err = -ESRCH;
        return 0;
    }
    if (t->mm != current->mm && !ptrace_may_access(t)) {
        *err = -EPERM;
        return 0;
    }
    return t;
}

long sys_migrate_pages(int pid, uint64_t maxnode, uint64_t uold, uint64_t unew)
{
    int o0, oe, n0, ne;
    uint64_t low;
    int r = read_mask(uold, maxnode, &o0, &oe, &low);
    if (r < 0)
        return r;
    r = read_mask(unew, maxnode, &n0, &ne, &low);
    if (r < 0)
        return r;
    long err = 0;
    struct proc *t = target(pid, &err);
    if (!t)
        return err;
    if (t->mm != current->mm && t->uid != current->uid && !capable(CAP_SYS_NICE))
        return -EPERM;
    if (!ne && !n0)
        return -EINVAL;                 /* nowhere there is to move to */
    return 0;                           /* no page left behind */
}

long sys_move_pages(int pid, uint64_t count, unsigned long upages, unsigned long unodes, unsigned long ustatus,
                    int flags)
{
    if (flags & ~(MPOL_MF_MOVE | MPOL_MF_MOVE_ALL))
        return -EINVAL;
    if ((flags & MPOL_MF_MOVE_ALL) && !capable(CAP_SYS_NICE))
        return -EPERM;
    if (count > (1UL << 28))
        return -EFAULT;
    long err = 0;
    if (!target(pid, &err))
        return err;
    /* a piece at a time: the target is looked up again after each copy
       in, and not kept across a copy (it may exit meanwhile) */
    enum { PIECE = 64 };
    int32_t nodes[PIECE], status[PIECE];
    uint64_t pages[PIECE];
    for (uint64_t i = 0; unodes && i < count; i += PIECE) {
        uint64_t k = count - i < PIECE ? count - i : PIECE;
        if (copy_from_user(nodes, unodes + i * 4, k * 4))
            return -EFAULT;
        for (uint64_t j = 0; j < k; j++) {
            if (nodes[j] < 0 || nodes[j] >= MAX_NUMNODES)
                return -EINVAL;
            if (nodes[j] != 0)
                return -ENODEV;         /* a node without memory */
        }
    }
    for (uint64_t i = 0; i < count; i += PIECE) {
        uint64_t k = count - i < PIECE ? count - i : PIECE;
        if (copy_from_user(pages, upages + i * UWORD, k * UWORD))
            return -EFAULT;
        for (uint64_t j = k; UWORD == 4 && j-- > 0;)    /* (widened in place, the last first) */
            pages[j] = get_word((const uint8_t *)pages + j * UWORD);
        struct proc *t = target(pid, &err);
        if (!t)
            return err;
        for (uint64_t j = 0; j < k; j++) {
            uint64_t va = pages[j];
            struct vma *v = uvm_find(t, va);
            if (!v)
                status[j] = -EFAULT;
            else if (!uvm_lookup(t, PAGE_ROUND_DOWN(va)))
                status[j] = -ENOENT;    /* not in memory yet */
            else
                status[j] = 0;
        }
        if (copy_to_user(ustatus + i * 4, status, k * 4))
            return -EFAULT;
    }
    return 0;
}

long sys_set_mempolicy_home_node(uint64_t start, uint64_t len, uint64_t home, uint64_t flags)
{
    if (flags || (start & (PAGE_SIZE - 1)))
        return -EINVAL;
    uint64_t rlen = PAGE_ROUND_UP(len);
    if (rlen < len || start + rlen < start)
        return -EINVAL;
    if (home >= MAX_NUMNODES || home != 0)
        return -EINVAL;                 /* not a node with memory */
    uint64_t end = start + rlen;
    if (end == start)
        return 0;
    /* the regions in order: the first without a policy, or with one
       that has no use for a home node, stops it */
    for (uint64_t va = start; va < end;) {
        struct vma *v = 0;
        for (struct vma *w = current->mm->vmas; w; w = w->next)
            if (w->start < w->end && w->end > va && w->start < end && (!v || w->start < v->start))
                v = w;
        if (!v)
            break;
        int m = v->mpol & ~MPOL_MODE_FLAGS;
        if (m == MPOL_DEFAULT)
            return -ENOENT;
        if (m != MPOL_BIND && m != MPOL_PREFERRED_MANY)
            return -EOPNOTSUPP;
        va = v->end;
    }
    return 0;
}
