/* Rainyday: bpf(2), as much of it as cgroup v2's device rules need (ticket
   0202): there is no control file for them; runc, crun and systemd
   (DeviceAllow=) load a small eBPF program (BPF_PROG_TYPE_CGROUP_DEVICE)
   and attach it to the cgroup. It is asked at each open, mknod and mount of
   a device by a process in that cgroup or below, as on Linux.

   No other program type, no maps, no helper calls (EINVAL, which is what
   the probes for them take as "not here"). Only CAP_SYS_ADMIN loads.

   A program is not trusted: it runs on numbers. Its context and its stack
   are at made-up addresses, every load and store is checked against those
   two when it is made, and jumps go forward only, so it ends. What goes
   wrong says no. */
#include <stdint.h>
#include "endian.h"
#include "bpfdev.h"
#include "cgroup.h"
#include "cred.h"
#include "errno.h"
#include "fs.h"
#include "kmalloc.h"
#include "proc.h"
#include "uaccess.h"
#include "lib/string.h"

#define CMD_PROG_LOAD       5
#define CMD_PROG_ATTACH     8
#define CMD_PROG_DETACH     9
#define CMD_PROG_NEXT_ID    11
#define CMD_PROG_FD_BY_ID   13
#define CMD_OBJ_INFO        15
#define CMD_PROG_QUERY      16
#define TYPE_CGROUP_DEVICE  15
#define ATTACH_DEVICE       6           /* BPF_CGROUP_DEVICE */
#define F_OVERRIDE 1
#define F_MULTI    2
#define F_REPLACE  4
#define MAX_INSNS  4096
#define MAX_PROGS  64                   /* on one cgroup, as Linux */
#define INFO_SIZE  232

struct insn {
    uint8_t code;
    uint8_t regs;                       /* the target in the low four bits, the source above */
    int16_t off;
    int32_t imm;
};

struct prog {
    struct prog *next;
    uint32_t id, refs, uid;
    char name[16];
    int n;
    struct insn insns[];
};

struct cgdev {
    int n;
    uint32_t flags;                     /* F_OVERRIDE, F_MULTI, or 0: how the first was attached */
    struct prog *p[MAX_PROGS];
};

static struct prog *progs;              /* newest (highest id) first */
static uint32_t last_id;

static void put(struct prog *p)
{
    if (--p->refs)
        return;
    for (struct prog **pp = &progs; *pp; pp = &(*pp)->next)
        if (*pp == p) {
            *pp = p->next;
            break;
        }
    kfree(p);
}

void bpfprog_close(void *prog) { put(prog); }

/* ---- running one ---- */

#define CTX   0x100000ull               /* where the program sees its context and stack */
#define STACK 0x200000ull
#define STACK_SIZE 512

static uint8_t *at(uint64_t va, uint32_t size, uint8_t *ctx, uint8_t *stack, int write)
{
    if (!write && va >= CTX && va <= CTX + 12 - size && size <= 4)
        return ctx + (va - CTX);
    if (va >= STACK && va <= STACK + STACK_SIZE - size)
        return stack + (va - STACK);
    return 0;
}

static uint64_t swab(uint64_t v, int bits)
{
    uint64_t r = 0;
    for (int i = 0; i < bits; i += 8)
        r = r << 8 | ((v >> i) & 0xFF);
    return r;
}

/* an arithmetic operation, 32 bits wide or 64; 0: there is none such */
static int alu(uint8_t op, int wide, uint64_t *d, uint64_t s)
{
    uint64_t a = *d;
    unsigned sh = (unsigned)s & (wide ? 63 : 31);
    if (!wide)
        a = (uint32_t)a, s = (uint32_t)s;
    switch (op) {
    case 0x00: a += s; break;
    case 0x10: a -= s; break;
    case 0x20: a *= s; break;
    case 0x30: a = s ? a / s : 0; break;
    case 0x40: a |= s; break;
    case 0x50: a &= s; break;
    case 0x60: a <<= sh; break;
    case 0x70: a >>= sh; break;
    case 0x80: a = 0 - a; break;
    case 0x90: a = s ? a % s : a; break;
    case 0xA0: a ^= s; break;
    case 0xB0: a = s; break;
    case 0xC0: a = wide ? (uint64_t)((int64_t)a >> sh) : (uint32_t)((int32_t)(uint32_t)a >> sh); break;
    default: return 0;
    }
    *d = wide ? a : (uint32_t)a;
    return 1;
}

/* a jump's condition: 0, 1, or -1 (none such) */
static int taken(uint8_t op, int wide, uint64_t a, uint64_t b)
{
    int64_t x = (int64_t)a, y = (int64_t)b;
    if (!wide) {
        a = (uint32_t)a, b = (uint32_t)b;
        x = (int32_t)(uint32_t)a, y = (int32_t)(uint32_t)b;
    }
    switch (op) {
    case 0x10: return a == b;
    case 0x20: return a > b;
    case 0x30: return a >= b;
    case 0x40: return (a & b) != 0;
    case 0x50: return a != b;
    case 0x60: return x > y;
    case 0x70: return x >= y;
    case 0xA0: return a < b;
    case 0xB0: return a <= b;
    case 0xC0: return x < y;
    case 0xD0: return x <= y;
    default: return -1;
    }
}

static const uint8_t sizes[4] = { 4, 2, 1, 8 };

/* an instruction's two registers: 4-bit fields, the destination first,
   which is the low half of the byte or (big-endian) the high one */
static int dst_reg(const struct insn *i) { return CPU_BIG_ENDIAN ? i->regs >> 4 : i->regs & 15; }
static int src_reg(const struct insn *i) { return CPU_BIG_ENDIAN ? i->regs & 15 : i->regs >> 4; }

/* the low size bytes of a register, where they lie in it */
static uint8_t *low(uint64_t *r, uint32_t size) { return (uint8_t *)r + (CPU_BIG_ENDIAN ? 8 - size : 0); }

static int run(const struct prog *p, const uint32_t *context)
{
    uint64_t r[11];
    uint8_t ctx[12], stack[STACK_SIZE], *m;
    memset(r, 0, sizeof r);
    memset(stack, 0, sizeof stack);
    memcpy(ctx, context, sizeof ctx);
    r[1] = CTX;
    r[10] = STACK + STACK_SIZE;
    for (int pc = 0; pc < p->n; pc++) {
        const struct insn *i = &p->insns[pc];
        uint8_t cls = i->code & 7, op = i->code & 0xF0;
        uint64_t *d = &r[dst_reg(i)], s = r[src_reg(i)], imm = (uint64_t)(int64_t)i->imm;
        uint32_t size = sizes[(i->code >> 3) & 3];
        switch (cls) {
        case 0:                         /* a 64-bit number, in two */
            *d = (uint32_t)i->imm | (uint64_t)(uint32_t)i[1].imm << 32;
            pc++;
            break;
        case 1:
            if (!(m = at(s + (uint64_t)(int64_t)i->off, size, ctx, stack, 0)))
                return 0;
            *d = 0;
            memcpy(low(d, size), m, size);
            break;
        case 2:
        case 3:
            if (!(m = at(*d + (uint64_t)(int64_t)i->off, size, ctx, stack, 1)))
                return 0;
            memcpy(m, low(cls == 2 ? &imm : &s, size), size);
            break;
        case 4:
        case 7:
            if (op == 0xD0)
                *d = ((i->code & 8) != 0) != CPU_BIG_ENDIAN ? swab(*d, i->imm) : i->imm == 64 ? *d : *d & ((1ull << i->imm) - 1);
            else if (!alu(op, cls == 7, d, (i->code & 8) ? s : imm))
                return 0;
            break;
        default:                        /* 5, 6: jumps */
            if (op == 0x90)
                return r[0] & 1;
            if (op == 0 || taken(op, cls == 5, *d, (i->code & 8) ? s : imm) > 0)
                pc += i->off;
        }
    }
    return 0;
}

/* only what run() knows; no register but the ten; forward jumps inside it */
static int check(const struct prog *p)
{
    int n = p->n;
    for (int pc = 0; pc < n; pc++) {
        const struct insn *i = &p->insns[pc];
        uint8_t cls = i->code & 7, op = i->code & 0xF0, dst = (uint8_t)dst_reg(i), src = (uint8_t)src_reg(i);
        if (dst > 10 || src > 10)
            return -EINVAL;
        if (dst == 10 && (cls == 0 || cls == 1 || cls == 4 || cls == 7))
            return -EACCES;             /* (the frame pointer is read-only) */
        switch (cls) {
        case 0:
            if (i->code != 0x18 || src || i->off || pc + 1 >= n || i[1].code || i[1].regs || i[1].off)
                return -EINVAL;         /* (src: a map's descriptor and the like) */
            pc++;
            break;
        case 1: case 2: case 3:
            if ((i->code & 0xE0) != 0x60)
                return -EINVAL;
            break;
        case 4: case 7:
            if (i->off || op > 0xD0)
                return -EINVAL;
            if (op == 0xD0 && (cls == 7 || (i->imm != 16 && i->imm != 32 && i->imm != 64)))
                return -EINVAL;
            break;
        default:
            if (op == 0x80 || op > 0xD0 || (cls == 6 && (op == 0 || op == 0x90)))
                return -EINVAL;         /* (a call: no helpers) */
            if (op != 0x90) {
                int to = pc + 1 + i->off;
                if (i->off < 0 || to >= n || (to > 0 && p->insns[to - 1].code == 0x18))
                    return -EINVAL;
            }
        }
    }
    uint8_t end = p->insns[n - 1].code;
    return end == 0x95 ? 0 : -EINVAL;
}

/* ---- asking them ---- */

/* the programs that count for cg: its own, and its ancestors' as long as
   none was found or the ancestor's are F_MULTI (Linux's compute_effective) */
static int effective(struct cgroup *cg, struct prog **out, int max)
{
    int n = 0;
    for (; cg; cg = cgroup_parent(cg)) {
        struct cgdev *d = *cgroup_devs(cg);
        if (!d || (n && !(d->flags & F_MULTI)))
            continue;
        for (int i = 0; i < d->n; i++, n++)
            if (n < max)
                out[n] = d->p[i];
    }
    return n;
}

int cgdev_allowed(uint32_t mode, uint32_t rdev, int access)
{
    if (!progs || !current || cred_is_kernel())
        return 0;
    uint32_t ctx[3] = { (uint32_t)access << 16 | ((mode & S_IFMT) == S_IFBLK ? 1 : 2), DEV_MAJOR(rdev),
                        DEV_MINOR(rdev) };
    int n = 0;
    for (struct cgroup *cg = cgroup_current(); cg; cg = cgroup_parent(cg)) {
        struct cgdev *d = *cgroup_devs(cg);
        if (!d || (n && !(d->flags & F_MULTI)))
            continue;
        for (int i = 0; i < d->n; i++, n++)
            if (!run(d->p[i], ctx))
                return -EPERM;
    }
    return 0;
}

void cgdev_drop(struct cgdev *d)
{
    for (int i = 0; d && i < d->n; i++)
        put(d->p[i]);
    kfree(d);
}

/* ---- the call ---- */

static struct prog *prog_of(uint32_t fd)
{
    struct file *f = fd_get((long)(int)fd);
    return f && f->kind == FILE_BPF ? f->priv : 0;
}

static long prog_fd(struct prog *p)
{
    struct file *f = file_new(FILE_BPF, 2);
    if (!f)
        return -ENOMEM;
    f->priv = p;
    p->refs++;
    int fd = fd_install(f, 0, 1);       /* (close-on-exec, always) */
    if (fd < 0)
        file_close(f);
    return fd;
}

static long load(const uint8_t *a)
{
    uint32_t type, n;
    uint64_t insns;
    memcpy(&type, a, 4), memcpy(&n, a + 4, 4), memcpy(&insns, a + 8, 8);
    if (type != TYPE_CGROUP_DEVICE || (uint64_t)(unsigned long)insns != insns)
        return -EINVAL;
    if (!n || n > MAX_INSNS)
        return -E2BIG;
    struct prog *p = kzalloc(sizeof *p + (uint64_t)n * sizeof p->insns[0]);
    if (!p)
        return -ENOMEM;
    p->n = (int)n;
    memcpy(p->name, a + 48, 15);
    if (copy_from_user(p->insns, (unsigned long)insns, (uint64_t)n * sizeof p->insns[0])) {
        kfree(p);
        return -EFAULT;
    }
    int r = check(p);
    if (r < 0) {
        kfree(p);
        return r;
    }
    p->id = ++last_id;
    p->uid = current->uid;
    p->refs = 1;
    p->next = progs;
    progs = p;
    long fd = prog_fd(p);
    put(p);
    return fd;
}

/* may programs be put on cg, with what is on those above it? */
static int allowed_here(struct cgroup *cg)
{
    while ((cg = cgroup_parent(cg))) {
        struct cgdev *d = *cgroup_devs(cg);
        if (d && d->n)
            return d->flags != 0;
    }
    return 1;
}

static long attach(const uint32_t *a)
{
    struct prog *p = prog_of(a[1]), *old = 0;
    struct cgroup *cg = cgroup_of_fd((long)(int)a[0]);
    uint32_t flags = a[3], kind = flags & (F_OVERRIDE | F_MULTI);
    if (a[2] != ATTACH_DEVICE || (flags & ~7u) || kind == (F_OVERRIDE | F_MULTI) ||
        ((flags & F_REPLACE) && !(flags & F_MULTI)))
        return -EINVAL;
    if (!p || !cg)
        return -EBADF;
    if ((flags & F_REPLACE) && !(old = prog_of(a[4])))
        return -EBADF;
    struct cgdev **slot = cgroup_devs(cg), *d = *slot;
    if (!allowed_here(cg) || (d && d->n && d->flags != kind))
        return -EPERM;
    int at = d ? d->n : 0;
    if (!(flags & F_MULTI)) {
        at = 0;                         /* (one only: the new for the old) */
    } else {
        for (int i = 0; d && i < d->n; i++)
            if (d->p[i] == p && p != old)
                return -EINVAL;
        if (old) {
            for (at = 0; d && at < d->n && d->p[at] != old; at++)
                ;
            if (!d || at == d->n)
                return -ENOENT;
        }
    }
    if (at == MAX_PROGS)
        return -E2BIG;
    if (!d && !(d = *slot = kzalloc(sizeof *d)))
        return -ENOMEM;
    p->refs++;
    if (at < d->n)
        put(d->p[at]);
    else
        d->n++;
    d->p[at] = p;
    d->flags = kind;
    return 0;
}

static long detach(const uint32_t *a)
{
    struct cgroup *cg = cgroup_of_fd((long)(int)a[0]);
    if (a[2] != ATTACH_DEVICE || a[3])
        return -EINVAL;
    if (!cg)
        return -EBADF;
    struct cgdev *d = *cgroup_devs(cg);
    struct prog *p = prog_of(a[1]);
    int at = 0;
    if (!d || !d->n)
        return -ENOENT;
    if (d->flags & F_MULTI) {
        if (!p)
            return -EINVAL;
        while (at < d->n && d->p[at] != p)
            at++;
        if (at == d->n)
            return -ENOENT;
    }
    p = d->p[at];
    memmove(&d->p[at], &d->p[at + 1], (size_t)(d->n - at - 1) * sizeof d->p[0]);
    if (--d->n == 0) {
        *cgroup_devs(cg) = 0;
        kfree(d);
    }
    put(p);
    return 0;
}

static long query(uint32_t *a, unsigned long uattr)
{
    struct cgroup *cg = cgroup_of_fd((long)(int)a[0]);
    uint64_t ids;
    memcpy(&ids, a + 4, 8);
    if (a[1] != ATTACH_DEVICE || (a[2] & ~1u))
        return -EINVAL;
    if (!cg)
        return -EBADF;
    struct cgdev *d = *cgroup_devs(cg);
    struct prog **all = kmalloc(MAX_PROGS * sizeof *all);
    if (!all)
        return -ENOMEM;
    int n = d ? d->n : 0;
    if (a[2])
        n = effective(cg, all, MAX_PROGS);
    else if (d)
        memcpy(all, d->p, (size_t)n * sizeof *all);
    uint32_t list[MAX_PROGS], flags = d && !a[2] ? d->flags : 0, total = (uint32_t)n;
    uint32_t give = total < MAX_PROGS ? total : MAX_PROGS;
    for (uint32_t i = 0; i < give; i++)
        list[i] = all[i]->id;
    kfree(all);
    long r = 0;
    if (ids && a[6] && give) {
        if (a[6] < total)
            r = -ENOSPC;
        if (copy_to_user((unsigned long)ids, list, 4ul * (a[6] < give ? a[6] : give)))
            return -EFAULT;
    }
    return put_user(flags, uattr + 12) || put_user(total, uattr + 24) ? -EFAULT : r;
}

static long info(const uint32_t *a, unsigned long uattr)
{
    struct prog *p = prog_of(a[0]);
    uint32_t len = a[1] < INFO_SIZE ? a[1] : INFO_SIZE;
    uint64_t out, to, tag = 0xcbf29ce484222325ull;
    uint8_t b[INFO_SIZE];
    memcpy(&out, a + 2, 8);
    if (!p)
        return -EBADF;
    memset(b, 0, sizeof b);
    if (copy_from_user(b, (unsigned long)out, len))
        return -EFAULT;
    uint32_t want, bytes = (uint32_t)p->n * 8, type = TYPE_CGROUP_DEVICE;
    memcpy(&want, b + 20, 4), memcpy(&to, b + 32, 8);
    for (uint32_t i = 0; i < bytes; i++)
        tag = (tag ^ ((const uint8_t *)p->insns)[i]) * 0x100000001b3ull;
    if (want && to && copy_to_user((unsigned long)to, p->insns, want < bytes ? want : bytes))
        return -EFAULT;
    memset(b, 0, sizeof b);
    memcpy(b, &type, 4), memcpy(b + 4, &p->id, 4), memcpy(b + 8, &tag, 8), memcpy(b + 20, &bytes, 4);
    memcpy(b + 32, &to, 8), memcpy(b + 48, &p->uid, 4), memcpy(b + 64, p->name, 16);
    if (copy_to_user((unsigned long)out, b, len) || put_user(len, uattr + 4))
        return -EFAULT;
    return 0;
}

long sys_bpf(int cmd, unsigned long attr, unsigned size)
{
    union { uint8_t b[128]; uint32_t w[32]; uint64_t align; } a;
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (size > 4096)
        return -E2BIG;
    memset(&a, 0, sizeof a);
    if (copy_from_user(&a, attr, size < sizeof a ? size : sizeof a))
        return -EFAULT;
    switch (cmd) {
    case CMD_PROG_LOAD:   return load(a.b);
    case CMD_PROG_ATTACH: return attach(a.w);
    case CMD_PROG_DETACH: return detach(a.w);
    case CMD_PROG_QUERY:  return query(a.w, attr);
    case CMD_OBJ_INFO:    return info(a.w, attr);
    case CMD_PROG_FD_BY_ID:
        for (struct prog *p = progs; p; p = p->next)
            if (p->id == a.w[0])
                return prog_fd(p);
        return -ENOENT;
    case CMD_PROG_NEXT_ID: {
        uint32_t next = 0;
        for (struct prog *p = progs; p && p->id > a.w[0]; p = p->next)
            next = p->id;
        return next ? put_user(next, attr + 4) ? -EFAULT : 0 : -ENOENT;
    }
    default:
        return -EINVAL;                 /* (maps, links, BTF: not here) */
    }
}
