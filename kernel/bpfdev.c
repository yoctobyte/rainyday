/* Rainyday: bpf(2), as much of it as cgroup v2's rules without a control
   file need (ticket 0206). Device programs (BPF_PROG_TYPE_CGROUP_DEVICE:
   runc, crun, systemd's DeviceAllow=): asked at each open, mknod and mount
   of a device by a process in that cgroup or below. Packet programs
   (BPF_PROG_TYPE_CGROUP_SKB: systemd's IPAddressAllow=/Deny=,
   IPAccounting=): asked for each IP packet a socket made in that cgroup
   sends (its egress ones; no: EPERM) or gets (ingress; no: dropped).

   Maps: arrays and longest-prefix tries (looked up one entry after the
   other: such lists are short). Helpers: map_lookup_elem, and for packets
   skb_load_bytes. Other program types, maps and helpers: EINVAL, which is
   what the probes for them take as "not here". Only CAP_SYS_ADMIN calls it.

   A program is not trusted: it runs on numbers. Its context, its stack,
   its maps and their values are at made-up addresses, every load and store
   is checked against those when it is made, and jumps go forward only, so
   it ends. What goes wrong (a field of the context not here, too) says no. */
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
#include "net/net.h"
#include "lib/string.h"

#define CMD_MAP_CREATE      0
#define CMD_MAP_LOOKUP      1
#define CMD_MAP_UPDATE      2
#define CMD_MAP_DELETE      3
#define CMD_MAP_NEXT_KEY    4
#define CMD_PROG_LOAD       5
#define CMD_PROG_ATTACH     8
#define CMD_PROG_DETACH     9
#define CMD_PROG_NEXT_ID    11
#define CMD_PROG_FD_BY_ID   13
#define CMD_OBJ_INFO        15
#define CMD_PROG_QUERY      16
#define TYPE_CGROUP_SKB     8
#define TYPE_CGROUP_DEVICE  15
#define ATTACH_INGRESS      0           /* BPF_CGROUP_INET_INGRESS, _EGRESS, BPF_CGROUP_DEVICE */
#define ATTACH_EGRESS       1
#define ATTACH_DEVICE       6
#define MAP_ARRAY           2
#define MAP_LPM             11
#define MAP_SPACE           (4u << 20)  /* the most one map may take */
#define PROG_MAPS           64          /* the most a program may use, as Linux */
#define HELP_LOOKUP         1
#define HELP_LOAD_BYTES     26
#define F_OVERRIDE 1
#define F_MULTI    2
#define F_REPLACE  4
#define MAX_INSNS  4096
#define MAX_PROGS  64                   /* on one cgroup, as Linux */
#define INFO_SIZE  232
#define MAP_INFO_SIZE 40

struct insn {
    uint8_t code;
    uint8_t regs;                       /* the target in the low four bits, the source above */
    int16_t off;
    int32_t imm;
};

struct map {
    int is_map;                         /* 1 (a descriptor's priv: this or a program) */
    uint32_t id, refs, type, ksize, vsize, stride, max, flags;
    char name[16];
    uint8_t *keys, *used;               /* (a trie's; an array has neither) */
    uint8_t *vals;                      /* each stride bytes on: vsize, rounded up to eight */
};

struct prog {
    int is_map;                         /* 0 */
    uint32_t type;
    struct prog *next;
    struct map **maps;                  /* what its loads of a map name, by number */
    int nmaps;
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
static uint32_t last_id, last_map;
int cgskb_on;                           /* packet programs attached: 0, and nobody asks */

static void map_put(struct map *m)
{
    if (--m->refs)
        return;
    kfree(m->keys);
    kfree(m->used);
    kfree(m->vals);
    kfree(m);
}

static void put(struct prog *p)
{
    if (--p->refs)
        return;
    for (struct prog **pp = &progs; *pp; pp = &(*pp)->next)
        if (*pp == p) {
            *pp = p->next;
            break;
        }
    for (int i = 0; i < p->nmaps; i++)
        map_put(p->maps[i]);
    kfree(p->maps);
    kfree(p);
}

int bpf_is_map(const void *x) { return *(const int *)x; }

void bpfprog_close(void *x)
{
    if (bpf_is_map(x))
        map_put(x);
    else
        put(x);
}

/* ---- maps ---- */

/* the first n bits the same */
static int bits_same(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    return !memcmp(a, b, n / 8) && (n % 8 == 0 || !((a[n / 8] ^ b[n / 8]) >> (8 - n % 8)));
}

/* the entry for a key: its number or -1. A trie's: the longest prefix that
   holds the key's (exact: that very prefix) */
static int64_t map_find(const struct map *m, const uint8_t *key, int exact)
{
    uint32_t k, len;
    memcpy(&k, key, 4);
    if (m->type == MAP_ARRAY)
        return k < m->max ? (int64_t)k : -1;
    int64_t best = -1;
    uint32_t best_len = 0;
    for (uint32_t i = 0; i < m->max; i++) {
        if (!m->used[i])
            continue;
        const uint8_t *e = m->keys + (uint64_t)i * m->ksize;
        memcpy(&len, e, 4);
        if ((exact ? len != k : len > k) || (best >= 0 && len <= best_len) || !bits_same(e + 4, key + 4, len))
            continue;
        best = i, best_len = len;
    }
    return best;
}

/* ---- running one ---- */

#define CTX   0x100000ull               /* where the program sees its context and stack */
#define STACK 0x200000ull
#define STACK_SIZE 512
#define MAPS  0x300000ull               /* its maps: this and their number */
#define VALUES 40                       /* a map's values: (number + 1) << 40 on */
#define CTX_WORDS 11

/* what a program runs on */
struct env {
    const struct prog *p;
    uint32_t ctx[CTX_WORDS];            /* struct bpf_cgroup_dev_ctx, or struct __sk_buff's beginning, */
    uint32_t words;                     /* and which of its words are there (a bit each) */
    const uint8_t *pkt;                 /* the packet, from its IP header on */
    size_t len;
    uint8_t stack[STACK_SIZE];
};

static uint8_t *at(struct env *e, uint64_t va, uint32_t size, int write)
{
    if (va >= STACK && va <= STACK + STACK_SIZE - size)
        return e->stack + (va - STACK);
    if (va >= CTX && va < CTX + sizeof e->ctx) {
        uint32_t off = (uint32_t)(va - CTX);
        return write || off % 4 + size > 4 || !(e->words >> off / 4 & 1) ? 0 : (uint8_t *)e->ctx + off;
    }
    uint64_t k = va >> VALUES, off = va & ((1ull << VALUES) - 1);
    if (!k || k > (uint64_t)e->p->nmaps)
        return 0;
    const struct map *m = e->p->maps[k - 1];
    if (off >= (uint64_t)m->max * m->stride || (uint32_t)off % m->stride + size > m->vsize)
        return 0;
    return m->vals + off;
}

/* a helper's answer in r[0]; 0: it may not be called so */
static int help(struct env *e, int which, uint64_t *r)
{
    if (which == HELP_LOOKUP) {
        uint64_t k = r[1] - MAPS;
        if (r[1] < MAPS || k >= (uint64_t)e->p->nmaps)
            return 0;
        const struct map *m = e->p->maps[k];
        const uint8_t *key = at(e, r[2], m->ksize, 0);
        if (!key)
            return 0;
        int64_t i = map_find(m, key, 0);
        r[0] = i < 0 ? 0 : ((k + 1) << VALUES) + (uint64_t)i * m->stride;
    } else {                            /* skb_load_bytes(ctx, offset, to, n) */
        uint32_t n = (uint32_t)r[4], off = (uint32_t)r[2];
        uint8_t *to = n && n <= STACK_SIZE ? at(e, r[3], n, 1) : 0;
        if (r[1] != CTX || !to)
            return 0;
        int in = off <= e->len && n <= e->len - off;
        if (in)
            memcpy(to, e->pkt + off, n);
        else
            memset(to, 0, n);
        r[0] = in ? 0 : (uint64_t)-(int64_t)EFAULT;
    }
    r[1] = r[2] = r[3] = r[4] = r[5] = 0;
    return 1;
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

static int run(const struct prog *p, struct env *e)
{
    uint64_t r[11];
    uint8_t *m;
    memset(r, 0, sizeof r);
    memset(e->stack, 0, sizeof e->stack);
    e->p = p;
    r[1] = CTX;
    r[10] = STACK + STACK_SIZE;
    for (int pc = 0; pc < p->n; pc++) {
        const struct insn *i = &p->insns[pc];
        uint8_t cls = i->code & 7, op = i->code & 0xF0;
        uint64_t *d = &r[dst_reg(i)], s = r[src_reg(i)], imm = (uint64_t)(int64_t)i->imm;
        uint32_t size = sizes[(i->code >> 3) & 3];
        switch (cls) {
        case 0:                         /* a 64-bit number, in two */
            *d = src_reg(i) ? MAPS + (uint32_t)i->imm : (uint32_t)i->imm | (uint64_t)(uint32_t)i[1].imm << 32;
            pc++;
            break;
        case 1:
            if (!(m = at(e, s + (uint64_t)(int64_t)i->off, size, 0)))
                return 0;
            *d = 0;
            memcpy(low(d, size), m, size);
            break;
        case 2:
        case 3:
            if (!(m = at(e, *d + (uint64_t)(int64_t)i->off, size, 1)))
                return 0;
            if ((i->code & 0xE0) == 0xC0) {     /* added to what is there (under the big lock: at once) */
                uint64_t v = 0;
                memcpy(low(&v, size), m, size);
                s += v;
            }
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
            if (op == 0x80) {
                if (!help(e, i->imm, r))
                    return 0;
                break;
            }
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
            if (i->code != 0x18 || src > 1 || i->off || pc + 1 >= n || i[1].code || i[1].regs || i[1].off ||
                (src && i[1].imm))
                return -EINVAL;         /* (src 1: a map's descriptor; more: into its value and the like) */
            pc++;
            break;
        case 1: case 2: case 3:
            if ((i->code & 0xE0) != 0x60 &&
                !(cls == 3 && (i->code & 0xE7) == 0xC3 && !i->imm && (i->code & 0x18) != 0x08 && (i->code & 0x18) != 0x10))
                return -EINVAL;         /* (the other: an atomic add of 4 or 8 bytes) */
            break;
        case 4: case 7:
            if (i->off || op > 0xD0)
                return -EINVAL;
            if (op == 0xD0 && (cls == 7 || (i->imm != 16 && i->imm != 32 && i->imm != 64)))
                return -EINVAL;
            break;
        default:
            if (op == 0x80 && i->code == 0x85 && !dst && !src && !i->off &&
                (i->imm == HELP_LOOKUP || (i->imm == HELP_LOAD_BYTES && p->type == TYPE_CGROUP_SKB)))
                break;
            if (op == 0x80 || op > 0xD0 || (cls == 6 && (op == 0 || op == 0x90)))
                return -EINVAL;         /* (a call of any other helper) */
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
static int effective(struct cgroup *cg, int slot, struct prog **out, int max)
{
    int n = 0;
    for (; cg; cg = cgroup_parent(cg)) {
        struct cgdev *d = cgroup_progs(cg)[slot];
        if (!d || (n && !(d->flags & F_MULTI)))
            continue;
        for (int i = 0; i < d->n; i++, n++)
            if (n < max)
                out[n] = d->p[i];
    }
    return n;
}

/* do all that count for cg say yes? */
static int all_allow(struct cgroup *cg, int slot, struct env *e)
{
    int n = 0;
    for (; cg; cg = cgroup_parent(cg)) {
        struct cgdev *d = cgroup_progs(cg)[slot];
        if (!d || (n && !(d->flags & F_MULTI)))
            continue;
        for (int i = 0; i < d->n; i++, n++)
            if (!run(d->p[i], e))
                return 0;
    }
    return 1;
}

int cgdev_allowed(uint32_t mode, uint32_t rdev, int access)
{
    if (!progs || !current || cred_is_kernel())
        return 0;
    struct env e;
    e.words = 7;
    e.ctx[0] = (uint32_t)access << 16 | ((mode & S_IFMT) == S_IFBLK ? 1 : 2);
    e.ctx[1] = DEV_MAJOR(rdev);
    e.ctx[2] = DEV_MINOR(rdev);
    return all_allow(cgroup_current(), SLOT_DEVICE, &e) ? 0 : -EPERM;
}

int cgskb_allowed(struct cgroup *cg, int egress, const uint8_t *pkt, size_t len, int ifindex)
{
    if (!cg)
        return 1;
    struct env e;
    memset(e.ctx, 0, sizeof e.ctx);
    e.words = 1 << 0 | 1 << 2 | 1 << 4 | 1 << 9 | 1 << 10;
    e.ctx[0] = (uint32_t)len;           /* len, mark, protocol (as in the frame), ingress_ifindex, ifindex */
    e.ctx[2] = egress ? net_tx_mark : 0;
    e.ctx[4] = htons((pkt[0] >> 4) == 6 ? ETH_P_IPV6 : ETH_P_IP);
    e.ctx[9] = egress ? 0 : (uint32_t)ifindex;
    e.ctx[10] = (uint32_t)ifindex;
    e.pkt = pkt;
    e.len = len;
    return all_allow(cg, egress ? SLOT_EGRESS : SLOT_INGRESS, &e);
}

void cgdev_drop(struct cgdev **all)
{
    for (int slot = 0; slot < CGROUP_SLOTS; slot++) {
        struct cgdev *d = all[slot];
        for (int i = 0; d && i < d->n; i++) {
            cgskb_on -= slot != SLOT_DEVICE;
            put(d->p[i]);
        }
        kfree(d);
        all[slot] = 0;
    }
}

/* ---- the call ---- */

static struct prog *prog_of(uint32_t fd)
{
    struct file *f = fd_get((long)(int)fd);
    return f && f->kind == FILE_BPF && !bpf_is_map(f->priv) ? f->priv : 0;
}

static struct map *map_of(uint32_t fd)
{
    struct file *f = fd_get((long)(int)fd);
    return f && f->kind == FILE_BPF && bpf_is_map(f->priv) ? f->priv : 0;
}

static long map_create(const uint32_t *a)
{
    uint32_t type = a[0], ksize = a[1], vsize = a[2], max = a[3];
    if ((type != MAP_ARRAY && type != MAP_LPM) || !max || !vsize || a[5])
        return -EINVAL;
    if (type == MAP_ARRAY ? ksize != 4 || a[4] : ksize < 5 || ksize > 4 + 256 || a[4] != 1)
        return -EINVAL;                 /* (a trie: BPF_F_NO_PREALLOC, as Linux asks; no other flag here) */
    if (vsize > MAP_SPACE || (uint64_t)max * (((vsize + 7) & ~7u) + (type == MAP_LPM ? ksize + 1 : 0)) > MAP_SPACE)
        return -E2BIG;
    struct map *m = kzalloc(sizeof *m);
    if (!m)
        return -ENOMEM;
    m->is_map = 1;
    m->refs = 1;
    m->type = type, m->ksize = ksize, m->vsize = vsize, m->max = max, m->flags = a[4];
    m->stride = (vsize + 7) & ~7u;
    memcpy(m->name, a + 7, 15);
    m->vals = kzalloc((uint64_t)max * m->stride);
    if (type == MAP_LPM) {
        m->keys = kzalloc((uint64_t)max * ksize);
        m->used = kzalloc(max);
    }
    struct file *f = m->vals && (type == MAP_ARRAY || (m->keys && m->used)) ? file_new(FILE_BPF, 2) : 0;
    if (!f) {
        map_put(m);
        return -ENOMEM;
    }
    m->id = ++last_map;
    f->priv = m;
    int fd = fd_install(f, 0, 1);
    if (fd < 0)
        file_close(f);
    return fd;
}

/* a program's own reads and writes of a map's entries */
static long map_op(int cmd, const uint32_t *a)
{
    struct map *m = map_of(a[0]);
    uint64_t ukey, uval, flags;
    uint8_t key[4 + 256];
    uint32_t len;
    memcpy(&ukey, a + 2, 8), memcpy(&uval, a + 4, 8), memcpy(&flags, a + 6, 8);
    if (!m)
        return -EBADF;
    if (cmd == CMD_MAP_NEXT_KEY) {      /* (flags: not one of its fields) */
        int64_t i = -1;
        if (ukey) {
            if (copy_from_user(key, (unsigned long)ukey, m->ksize))
                return -EFAULT;
            i = map_find(m, key, 1);
        }
        for (i++; i < (int64_t)m->max && m->used && !m->used[i]; i++)
            ;
        if (i >= (int64_t)m->max)
            return -ENOENT;
        len = (uint32_t)i;
        return copy_to_user((unsigned long)uval, m->used ? m->keys + (uint64_t)i * m->ksize : (uint8_t *)&len, m->ksize) ? -EFAULT : 0;
    }
    if (copy_from_user(key, (unsigned long)ukey, m->ksize))
        return -EFAULT;
    memcpy(&len, key, 4);
    if (m->type == MAP_LPM && len > (m->ksize - 4) * 8)
        return cmd == CMD_MAP_LOOKUP ? -ENOENT : -EINVAL;
    int64_t i = map_find(m, key, cmd != CMD_MAP_LOOKUP);
    if (cmd == CMD_MAP_LOOKUP) {
        if (flags)
            return -EINVAL;
        return i < 0 ? -ENOENT : copy_to_user((unsigned long)uval, m->vals + (uint64_t)i * m->stride, m->vsize) ? -EFAULT : 0;
    }
    if (cmd == CMD_MAP_DELETE) {
        if (m->type == MAP_ARRAY)
            return -EINVAL;
        if (i < 0)
            return -ENOENT;
        m->used[i] = 0;
        return 0;
    }
    if (flags > 2)
        return -EINVAL;
    if (m->type == MAP_ARRAY && i < 0)
        return -E2BIG;
    if (flags == 1 && i >= 0)
        return -EEXIST;                 /* (BPF_NOEXIST) */
    if (flags == 2 && i < 0)
        return -ENOENT;                 /* (BPF_EXIST) */
    uint8_t *v = kmalloc(m->vsize);     /* (whole or not at all) */
    if (!v)
        return -ENOMEM;
    long r = copy_from_user(v, (unsigned long)uval, m->vsize) ? -EFAULT : 0;
    if (!r && i < 0) {
        for (i = 0; i < (int64_t)m->max && m->used[i]; i++)
            ;
        if (i == (int64_t)m->max)
            r = -ENOSPC;
        else
            memcpy(m->keys + (uint64_t)i * m->ksize, key, m->ksize), m->used[i] = 1;
    }
    if (!r)
        memcpy(m->vals + (uint64_t)i * m->stride, v, m->vsize);
    kfree(v);
    return r;
}

/* the maps its instructions name by descriptor: held, and named by number */
static int take_maps(struct prog *p)
{
    for (int pc = 0; pc < p->n; pc++) {
        struct insn *i = &p->insns[pc];
        if (i->code != 0x18)
            continue;
        pc++;
        if (!src_reg(i))
            continue;
        struct map *m = map_of((uint32_t)i->imm);
        if (!m)
            return -EBADF;
        if (!p->maps && !(p->maps = kzalloc(PROG_MAPS * sizeof *p->maps)))
            return -ENOMEM;
        int k = 0;
        while (k < p->nmaps && p->maps[k] != m)
            k++;
        if (k == PROG_MAPS)
            return -E2BIG;
        if (k == p->nmaps) {
            p->maps[p->nmaps++] = m;
            m->refs++;
        }
        i->imm = k;
    }
    return 0;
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
    uint32_t expected;                  /* (expected_attach_type) */
    memcpy(&expected, a + 68, 4);
    if ((type != TYPE_CGROUP_DEVICE && type != TYPE_CGROUP_SKB) || (uint64_t)(unsigned long)insns != insns ||
        (type == TYPE_CGROUP_SKB && expected > ATTACH_EGRESS))
        return -EINVAL;
    if (!n || n > MAX_INSNS)
        return -E2BIG;
    struct prog *p = kzalloc(sizeof *p + (uint64_t)n * sizeof p->insns[0]);
    if (!p)
        return -ENOMEM;
    p->n = (int)n;
    p->type = type;
    p->refs = 1;
    memcpy(p->name, a + 48, 15);
    if (copy_from_user(p->insns, (unsigned long)insns, (uint64_t)n * sizeof p->insns[0])) {
        kfree(p);
        return -EFAULT;
    }
    int r = check(p);
    if (r == 0)
        r = take_maps(p);
    if (r < 0) {
        put(p);                         /* (not on the list yet: put looks for it there in vain) */
        return r;
    }
    p->id = ++last_id;
    p->uid = current->uid;
    p->next = progs;
    progs = p;
    long fd = prog_fd(p);
    put(p);
    return fd;
}

/* may programs be put on cg, with what is on those above it? */
static int allowed_here(struct cgroup *cg, int slot)
{
    while ((cg = cgroup_parent(cg))) {
        struct cgdev *d = cgroup_progs(cg)[slot];
        if (d && d->n)
            return d->flags != 0;
    }
    return 1;
}

/* where an attach type's programs are kept, -1: not one of ours */
static int slot_of(uint32_t type)
{
    return type == ATTACH_DEVICE ? SLOT_DEVICE : type == ATTACH_INGRESS ? SLOT_INGRESS : type == ATTACH_EGRESS ? SLOT_EGRESS : -1;
}

static long attach(const uint32_t *a)
{
    struct prog *p = prog_of(a[1]), *old = 0;
    struct cgroup *cg = cgroup_of_fd((long)(int)a[0]);
    uint32_t flags = a[3], kind = flags & (F_OVERRIDE | F_MULTI);
    int slot = slot_of(a[2]);
    if (slot < 0 || (flags & ~7u) || kind == (F_OVERRIDE | F_MULTI) ||
        ((flags & F_REPLACE) && !(flags & F_MULTI)))
        return -EINVAL;
    if (!p || !cg)
        return -EBADF;
    if ((p->type == TYPE_CGROUP_DEVICE) != (slot == SLOT_DEVICE))
        return -EINVAL;
    if ((flags & F_REPLACE) && !(old = prog_of(a[4])))
        return -EBADF;
    struct cgdev **where = &cgroup_progs(cg)[slot], *d = *where;
    if (!allowed_here(cg, slot) || (d && d->n && d->flags != kind))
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
    if (!d && !(d = *where = kzalloc(sizeof *d)))
        return -ENOMEM;
    p->refs++;
    if (at < d->n) {
        put(d->p[at]);
    } else {
        d->n++;
        cgskb_on += slot != SLOT_DEVICE;
    }
    d->p[at] = p;
    d->flags = kind;
    return 0;
}

static long detach(const uint32_t *a)
{
    struct cgroup *cg = cgroup_of_fd((long)(int)a[0]);
    int slot = slot_of(a[2]);
    if (slot < 0 || a[3])
        return -EINVAL;
    if (!cg)
        return -EBADF;
    struct cgdev *d = cgroup_progs(cg)[slot];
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
    cgskb_on -= slot != SLOT_DEVICE;
    if (--d->n == 0) {
        cgroup_progs(cg)[slot] = 0;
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
    int slot = slot_of(a[1]);
    if (slot < 0 || (a[2] & ~1u))
        return -EINVAL;
    if (!cg)
        return -EBADF;
    struct cgdev *d = cgroup_progs(cg)[slot];
    struct prog **all = kmalloc(MAX_PROGS * sizeof *all);
    if (!all)
        return -ENOMEM;
    int n = d ? d->n : 0;
    if (a[2])
        n = effective(cg, slot, all, MAX_PROGS);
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
    struct map *m = map_of(a[0]);
    if (m) {
        uint32_t w[MAP_INFO_SIZE / 4] = { m->type, m->id, m->ksize, m->vsize, m->max, m->flags };
        memcpy(w + 6, m->name, 16);
        len = a[1] < sizeof w ? a[1] : sizeof w;
        return copy_to_user((unsigned long)out, w, len) || put_user(len, uattr + 4) ? -EFAULT : 0;
    }
    if (!p)
        return -EBADF;
    memset(b, 0, sizeof b);
    if (copy_from_user(b, (unsigned long)out, len))
        return -EFAULT;
    uint32_t want, bytes = (uint32_t)p->n * 8, type = p->type;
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
    case CMD_MAP_CREATE:  return map_create(a.w);
    case CMD_MAP_LOOKUP:
    case CMD_MAP_UPDATE:
    case CMD_MAP_DELETE:
    case CMD_MAP_NEXT_KEY: return map_op(cmd, a.w);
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
        return -EINVAL;                 /* (links, BTF, pinning: not here) */
    }
}
