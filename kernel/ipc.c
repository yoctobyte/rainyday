/* Rainyday: System V IPC. Shared memory segments, semaphore sets and message
   queues, found by key (IPC_PRIVATE: always a new one) and named by an id
   that carries a sequence number, so a stale id fails once its slot is
   reused. The structures user space sees (ipc64_perm, shmid64_ds,
   semid64_ds, msqid64_ds) are laid out as Linux's for x86-64.

   A segment is an anonymous RAM inode, attached as a shared file mapping:
   fork shares it, exec and exit detach it. The table holds the inode until
   IPC_RMID; the mappings hold it until the last detaches, and then its
   pages go. Semaphores keep per-process undo records (SEM_UNDO), applied
   when the process exits. Blocked semop, msgsnd and msgrcv wait on one
   channel that every change wakes; a removed set or queue wakes them with
   EIDRM. */
#include <stdint.h>
#include "uabi.h"
#include "endian.h"
#include "asm/mman.h"
#include "proc.h"
#include "fs.h"
#include "cred.h"
#include "errno.h"
#include "kmalloc.h"
#include "kprintf.h"
#include "lib/string.h"
#include "mm.h"
#include "asm/clock.h"
#include "ns.h"

extern uint64_t boot_epoch;

#define IPC_PRIVATE 0
#define IPC_CREAT   01000
#define IPC_EXCL    02000
#define IPC_NOWAIT  04000
#define IPC_RMID    0
#define IPC_SET     1
#define IPC_STAT    2
#define IPC_INFO    3
#define IPC_64      0x100

#define SHM_RDONLY  010000
#define SHM_RND     020000
#define SHM_REMAP   040000
#define SHM_EXEC    0100000
#define SHM_LOCK    11
#define SHM_UNLOCK  12
#define SHM_STAT    13
#define SHM_INFO    14
#define SHM_STAT_ANY 15
#define SHM_DEST    01000               /* in the mode: removed, still attached */

#define GETPID  11
#define GETVAL  12
#define GETALL  13
#define GETNCNT 14
#define GETZCNT 15
#define SETVAL  16
#define SETALL  17
#define SEM_STAT 18
#define SEM_INFO 19
#define SEM_STAT_ANY 20
#define SEM_UNDO 0x1000

#define MSG_STAT 11
#define MSG_INFO 12
#define MSG_STAT_ANY 13
#define MSG_NOERROR 010000
#define MSG_EXCEPT  020000
#define MSG_COPY    040000

#define NSHM   64
#define NSEM   64
#define NMSQ   32
#define SEMMSL 250                      /* semaphores in a set */
#define SEMOPM 64                       /* operations in one semop */
#define SEMVMX 32767
#define MSGMAX 8192                     /* one message */
#define MSGMNB 16384                    /* a queue, by default */
#define SHMMAX 0x7FFFFFFFFFFFF000ULL

struct kperm {
    int used;
    int32_t key;
    uint32_t uid, gid, cuid, cgid;
    uint32_t mode;                      /* the low 9 bits; SHM_DEST */
    uint16_t seq;
    uint64_t gen;                       /* which object this is, never reused (seq wraps) */
};

struct shm {
    struct kperm p;
    struct inode *ip;                   /* 0 once removed (the mappings hold it) */
    struct inode *keep;                 /* the inode, while anyone might attach */
    uint64_t size;
    int64_t atime, dtime, ctime;
    int cpid, lpid;
};

struct ksem {
    int32_t val;
    int pid;
    int ncnt, zcnt;
};

struct semset {
    struct kperm p;
    int nsems;
    struct ksem *sems;
    int64_t otime, ctime;
};

struct msg {
    struct msg *next;
    int64_t type;
    uint64_t len;
    char text[];
};

struct msq {
    struct kperm p;
    struct msg *head, *tail;
    uint64_t cbytes, qnum, qbytes;
    int64_t stime, rtime, ctime;
    int lspid, lrpid;
};

/* SEM_UNDO: what to give back when the process goes */
struct undo {
    struct undo *next;
    int tgid;
    int semid;
    int nsems;
    int16_t adj[];
};

/* what one IPC namespace holds (ns.c makes and ends them) */
struct ipc_space {
    struct shm shms[NSHM];
    struct semset sems[NSEM];
    struct msq msqs[NMSQ];
    struct undo *undos;
    uint64_t lim[6];                    /* shmmax, shmmni, shmall, msgmax, msgmnb, msgmni as set ... */
    uint8_t lim_set;                    /* ... by root, a bit each (else the defaults: IPC_LIM) */
};
static struct ipc_space first_space;    /* the first namespace's */

/* the limits' defaults and largest values (the tables' sizes) */
enum { L_SHMMAX, L_SHMMNI, L_SHMALL, L_MSGMAX, L_MSGMNB, L_MSGMNI };
static const uint64_t lim_default[6] = { SHMMAX, NSHM, SHMMAX / PAGE_SIZE, MSGMAX, MSGMNB, NMSQ };
static const uint64_t lim_top[6] = { SHMMAX, NSHM, SHMMAX / PAGE_SIZE, MSGMAX, 0x7FFFFFFF, NMSQ };

/* the current process's IPC namespace's */
static struct ipc_space *ipc(void)
{
    struct ipc_space *sp = ns_of(current, NS_IPC)->ipc.space;
    return sp ? sp : &first_space;
}

/* a limit in this IPC namespace (/proc/sys/kernel/shmmax ...) */
static uint64_t lim(int k)
{
    struct ipc_space *sp = ipc();
    return (sp->lim_set >> k) & 1 ? sp->lim[k] : lim_default[k];
}
static int ipc_chan;                    /* every change wakes this */

static int64_t wall(void)
{
    int64_t sec, ns;                    /* (the realtime clock's seconds: boot_epoch alone lost its
                                           part second, a time() could be a second ahead: shmctl01) */
    clock_read_host(0, &sec, &ns);
    return sec;
}

static int pid_of(void)
{
    return current->tgid;
}

/* ---- the common part: keys, ids, permissions ---- */

/* (seq runs 1..0x3FFF, the id's part 0..: a namespace's first object is
   id 0, as Linux's; LTP's msgctl06 takes a first id for an index) */
static int make_id(struct kperm *p, int index, int n)
{
    return ((int)p->seq - 1) * n + index;
}

/* does the caller have want (4 read, 2 write) */
static int allowed(struct kperm *p, uint32_t want)
{
    if (capable(CAP_IPC_OWNER))
        return 1;
    uint32_t m = p->mode;
    uint32_t euid = current->euid;
    if (euid == p->uid || euid == p->cuid)
        m >>= 6;
    else if (in_group(p->gid) || in_group(p->cgid))
        m >>= 3;
    return (m & want & 7) == (want & 7);
}

/* the access a get asks for (flag's permission bits), as Linux checks it */
static int get_allowed(struct kperm *p, int flag)
{
    uint32_t want = ((uint32_t)flag >> 6 | (uint32_t)flag >> 3 | (uint32_t)flag) & 7;
    return allowed(p, want);
}

static int owner(struct kperm *p)
{
    return capable(CAP_SYS_ADMIN) || current->euid == p->uid || current->euid == p->cuid;
}

/* a sleeper keeps gen, not seq: seq is 14 bits, and 16,383 removes and
   creates in the slot while it sleeps would make a new set look like its
   old one (the audit's: zcnt/ncnt written into the freed sems) */
static uint64_t ipc_gen;

static void perm_init(struct kperm *p, int32_t key, int flag)
{
    uint16_t seq = p->seq + 1;
    memset(p, 0, sizeof *p);
    p->used = 1;
    p->seq = seq & 0x3FFF ? seq : 1;
    p->gen = ++ipc_gen;
    p->key = key;
    p->uid = p->cuid = current->euid;
    p->gid = p->cgid = current->egid;
    p->mode = (uint32_t)flag & 0777;
}

struct ipc_perm_k {
    int32_t key;
    uint32_t uid, gid, cuid, cgid;
    uint32_t mode;                      /* (16 bits and padding on some: alike, little-endian) */
    uint16_t seq, pad2;
    uint64_t unused1, unused2;
};
_Static_assert(UWORD == 4 || sizeof(struct ipc_perm_k) == 48, "ipc64_perm");

static void perm_out(struct kperm *p, struct ipc_perm_k *o)
{
    memset(o, 0, sizeof *o);
    o->key = p->key;
    o->uid = p->uid;
    o->gid = p->gid;
    o->cuid = p->cuid;
    o->cgid = p->cgid;
    o->mode = p->mode & 0xFFFF;
    o->seq = p->seq - 1;               /* (as the id has it) */
}

/* the 32-bit programs' ipc64_perm, nine words (what perm_set reads is where it
   is above); a time is two, its high half after the low */
static __attribute__((unused)) uint32_t *perm32(uint32_t *w, struct kperm *p)
{
    struct ipc_perm_k o;
    perm_out(p, &o);
    memcpy(w, &o, 28);
    w[7] = w[8] = 0;
    return w + 9;
}

static __attribute__((unused)) uint32_t *time32(uint32_t *w, int64_t t)
{
    w[CPU_BIG_ENDIAN] = (uint32_t)t;
    w[!CPU_BIG_ENDIAN] = (uint32_t)((uint64_t)t >> 32);
    return w + 2;
}

/* IPC_SET: owner, group and the permission bits */
static void perm_set(struct kperm *p, const struct ipc_perm_k *in)
{
    p->uid = in->uid;
    p->gid = in->gid;
    p->mode = (p->mode & ~0777u) | (in->mode & 0777);
}

/* ---- shared memory ---- */

static int shm_nattch(struct shm *s);

/* a removed segment nobody has attached any more: its slot is free */
static void shm_sweep(void)
{
    for (int i = 0; i < NSHM; i++)
        if (ipc()->shms[i].p.used && (ipc()->shms[i].p.mode & SHM_DEST) && !shm_nattch(&ipc()->shms[i]))
            ipc()->shms[i].p.used = 0;
}

static struct shm *shm_get(int id)
{
    shm_sweep();
    int i = id < 0 ? -1 : id % NSHM;
    if (i < 0 || !ipc()->shms[i].p.used || ipc()->shms[i].p.seq != id / NSHM + 1)
        return 0;
    return &ipc()->shms[i];
}

/* attachments: the regions mapping it, one per address space */
static int shm_nattch(struct shm *s)
{
    int n = 0;
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED || !p->mm)
            continue;
        int seen = 0;
        for (int j = 0; j < i && !seen; j++)
            seen = procs[j].state != P_UNUSED && procs[j].mm == p->mm;
        if (seen)
            continue;
        for (struct vma *v = p->mm->vmas; v; v = v->next)
            if (v->ip == s->keep && v->off == 0)
                n++;
    }
    return n;
}

long sys_shmget(int32_t key, uint64_t size, int flag)
{
    shm_sweep();
    if (key != IPC_PRIVATE)
        for (int i = 0; i < NSHM; i++) {
            struct shm *s = &ipc()->shms[i];
            if (!s->p.used || s->p.key != key || (s->p.mode & SHM_DEST))
                continue;
            if ((flag & IPC_CREAT) && (flag & IPC_EXCL))
                return -EEXIST;
            if (!get_allowed(&s->p, flag))
                return -EACCES;
            if (size > s->size)
                return -EINVAL;
            return make_id(&s->p, i, NSHM);
        }
    if (key != IPC_PRIVATE && !(flag & IPC_CREAT))
        return -ENOENT;
    if (size < 1 || size > lim(L_SHMMAX))
        return -EINVAL;
    {                                   /* shmmni segments, shmall pages in all (ENOSPC, as Linux) */
        uint64_t segs = 0, pages = 0;
        for (int i = 0; i < NSHM; i++)
            if (ipc()->shms[i].p.used)
                segs++, pages += PAGE_ROUND_UP(ipc()->shms[i].size) / PAGE_SIZE;
        if (segs >= lim(L_SHMMNI) || pages + PAGE_ROUND_UP(size) / PAGE_SIZE > lim(L_SHMALL))
            return -ENOSPC;
    }
    for (int i = 0; i < NSHM; i++) {
        struct shm *s = &ipc()->shms[i];
        if (s->p.used)
            continue;
        char name[32];
        ksnprintf(name, sizeof name, "/SYSV%08x", (uint32_t)key);
        struct inode *ip = fs_anon_file((uint32_t)flag & 0777, name);
        if (!ip)
            return -ENOMEM;
        int r = fs_truncate(ip, size);
        if (r < 0) {
            inode_reclaim(ip);
            return r;
        }
        ip->uid = current->euid;
        ip->gid = current->egid;
        perm_init(&s->p, key, flag);
        s->ip = s->keep = ip;
        inode_hold(ip);
        s->size = size;
        s->atime = s->dtime = 0;
        s->ctime = wall();
        s->cpid = pid_of();
        s->lpid = 0;
        return make_id(&s->p, i, NSHM);
    }
    return -ENOSPC;
}

long sys_shmat(int id, uint64_t addr, int flag)
{
    struct shm *s = shm_get(id);
    if (!s)
        return -EINVAL;
    if (!allowed(&s->p, (flag & SHM_RDONLY) ? 4 : 6))
        return -EACCES;
#ifdef ARCH_SHMLBA
    uint64_t lba = ARCH_SHMLBA;
#else
    uint64_t lba = PAGE_SIZE;
#endif
    if (lba < (colour_mask + 1ULL) * PAGE_SIZE)
        lba = (colour_mask + 1ULL) * PAGE_SIZE;         /* (where a file's first page may be: mm.h) */
    if (addr & (lba - 1)) {
        if (!(flag & SHM_RND))
            return -EINVAL;
        addr &= ~(lba - 1);
    }
    int prot = PROT_READ | ((flag & SHM_RDONLY) ? 0 : PROT_WRITE) | ((flag & SHM_EXEC) ? PROT_EXEC : 0);
    int mflags = MAP_SHARED;
    uint64_t len = PAGE_ROUND_UP(s->size);
    if (addr) {
        if (addr >= USER_TOP || len > USER_TOP - addr)
            return -EINVAL;
        /* one look at the regions, not one per page: a segment of 2^47
           bytes was 2^35 lookups under the lock (ticket 0055) */
        if (!(flag & SHM_REMAP) && uvm_overlap(current, addr, addr + len))
            return -EINVAL;
        mflags |= MAP_FIXED;
    } else if (flag & SHM_REMAP) {
        return -EINVAL;
    }
    long va = map_region(addr, len, prot, mflags, s->keep, 0);
    if (va >= 0 && (flag & SHM_RDONLY))
        uvm_find(current, (uint64_t)va)->flags |= VMA_NOWRITE;   /* (mprotect may not add it) */
    if (va >= 0) {
        s->atime = wall();
        s->lpid = pid_of();
    }
    return va;
}

long sys_shmdt(uint64_t addr)
{
    struct vma *v = uvm_find(current, addr);
    if (!v || v->start != addr || v->off != 0 || !v->ip)
        return -EINVAL;
    for (int i = 0; i < NSHM; i++) {
        struct shm *s = &ipc()->shms[i];
        if (s->p.used && s->keep == v->ip) {
            uvm_remove(current, addr, addr + PAGE_ROUND_UP(s->size));
            s->dtime = wall();
            s->lpid = pid_of();
            shm_sweep();
            return 0;
        }
    }
    return -EINVAL;
}

struct shmid_ds_k {
    struct ipc_perm_k perm;
#ifdef ARCH_PPC_ABI                     /* (powerpc's order) */
    int64_t atime, dtime, ctime;
    uint64_t segsz;
#else
    uint64_t segsz;
    int64_t atime, dtime, ctime;
#endif
    int32_t cpid, lpid;
    uint64_t nattch;
    uint64_t unused4, unused5;
};
_Static_assert(UWORD == 4 || sizeof(struct shmid_ds_k) == 112, "shmid64_ds");

static long shm_stat(struct shm *s, int index, void *buf, int by_index)
{
    struct shmid_ds_k o;
    memset(&o, 0, sizeof o);
    perm_out(&s->p, &o.perm);
    o.segsz = s->size;
    o.atime = s->atime;
    o.dtime = s->dtime;
    o.ctime = s->ctime;
    o.cpid = pid_vnr(s->cpid);
    o.lpid = pid_vnr(s->lpid);
    o.nattch = (uint64_t)shm_nattch(s);
#ifdef USER_ILP32
    uint32_t *w = perm32(buf, &s->p);
    *w++ = (uint32_t)o.segsz;
#ifdef ARCH_IPC_HIGH_LAST               /* (MIPS: the times' upper parts at the end, here 16 bits each) */
    w[0] = (uint32_t)o.atime, w[1] = (uint32_t)o.dtime, w[2] = (uint32_t)o.ctime;
    w[3] = (uint32_t)o.cpid, w[4] = (uint32_t)o.lpid, w[5] = (uint32_t)o.nattch;
    uint16_t high[4] = { (uint16_t)(o.atime >> 32), (uint16_t)(o.dtime >> 32), (uint16_t)(o.ctime >> 32), 0 };
    memcpy(w + 6, high, 8);
    _Static_assert(SHMID_SIZE == (9 + 1 + 8) * 4, "shmid64_ds");
#else
    w = time32(time32(time32(w, o.atime), o.dtime), o.ctime);
    w[0] = (uint32_t)o.cpid, w[1] = (uint32_t)o.lpid, w[2] = (uint32_t)o.nattch, w[3] = w[4] = 0;
    _Static_assert(SHMID_SIZE == (9 + 1 + 6 + 5) * 4, "shmid64_ds");
#endif
#else
    memcpy(buf, &o, sizeof o);
#endif
    return by_index ? make_id(&s->p, index, NSHM) : 0;
}

/* longs, the program's; what does not fit one: its largest */
static void put_longs(void *buf, const uint64_t *v, int n)
{
    for (int i = 0; i < n; i++)
        put_word((char *)buf + i * UWORD, UWORD == 4 && v[i] > 0xFFFFFFFF ? 0xFFFFFFFF : v[i]);
}

/* /proc/sys/kernel/shmmax .. msgmni written (root: the file's mode):
   this IPC namespace's limit, at most what the tables hold; read too */
long ipc_sysctl_rw(int which, uint64_t off, void *buf, uint64_t n, int write)
{
    if (which < 0 || which > 5)
        return -EINVAL;
    char text[32];
    if (write) {
        const char *t = buf;
        uint64_t i = 0, v = 0, digits;
        while (i < n && (t[i] == ' ' || t[i] == '\t'))
            i++;
        digits = i;
        while (i < n && t[i] >= '0' && t[i] <= '9' && v <= 0xFFFFFFFFFFFFFFFull)
            v = v * 10 + (uint64_t)(t[i++] - '0');
        if (off || i == digits)
            return -EINVAL;
        while (i < n && (t[i] == ' ' || t[i] == '\t' || t[i] == '\n'))
            i++;
        if (i < n || v > lim_top[which])
            return -EINVAL;             /* (more than the tables hold: not taken) */
        struct ipc_space *sp = ipc();
        sp->lim[which] = v;
        sp->lim_set |= (uint8_t)(1u << which);
        return (long)n;
    }
    long len = ipc_sysctl(which, text, sizeof text);
    if (off >= (uint64_t)len)
        return 0;
    uint64_t k = (uint64_t)len - off < n ? (uint64_t)len - off : n;
    memcpy(buf, text + off, k);
    return (long)k;
}

/* /proc/sysvipc/shm (0), msg (1), sem (2): the objects of the reader's
   IPC namespace, in Linux's columns (ipcs reads them; LTP compares) */
#define IPC_APPEND(...) do { if (len < (long)n) len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__); } while (0)
long ipc_proc(int which, char *buf, size_t n)
{
    long len = 0;
    struct ipc_space *sp = ipc();
    if (which == 0) {
        shm_sweep();
        IPC_APPEND("       key      shmid perms                  size  cpid  lpid nattch   uid   gid  cuid  cgid"
                   "      atime      dtime      ctime                   rss                  swap\n");
        for (int i = 0; i < NSHM; i++) {
            struct shm *s = &sp->shms[i];
            if (!s->p.used)
                continue;
            uint64_t pages = PAGE_ROUND_UP(s->size) / PAGE_SIZE;
            IPC_APPEND("%10d %10d  %4o %21llu %5d %5d  %5d %5u %5u %5u %5u %10lld %10lld %10lld %21llu %21llu\n",
                       s->p.key, make_id(&s->p, i, NSHM), s->p.mode & 01777, (unsigned long long)s->size,
                       pid_vnr(s->cpid), pid_vnr(s->lpid), shm_nattch(s), s->p.uid, s->p.gid, s->p.cuid, s->p.cgid,
                       (long long)s->atime, (long long)s->dtime, (long long)s->ctime,
                       (unsigned long long)pages * PAGE_SIZE, 0ull);
        }
    } else if (which == 1) {
        IPC_APPEND("       key      msqid perms      cbytes       qnum lspid lrpid   uid   gid  cuid  cgid"
                   "      stime      rtime      ctime\n");
        for (int i = 0; i < NMSQ; i++) {
            struct msq *q = &sp->msqs[i];
            if (!q->p.used)
                continue;
            IPC_APPEND("%10d %10d  %4o  %10llu %10llu %5d %5d %5u %5u %5u %5u %10lld %10lld %10lld\n",
                       q->p.key, make_id(&q->p, i, NMSQ), q->p.mode & 0777, (unsigned long long)q->cbytes,
                       (unsigned long long)q->qnum, pid_vnr(q->lspid), pid_vnr(q->lrpid), q->p.uid, q->p.gid,
                       q->p.cuid, q->p.cgid, (long long)q->stime, (long long)q->rtime, (long long)q->ctime);
        }
    } else {
        IPC_APPEND("       key      semid perms      nsems   uid   gid  cuid  cgid      otime      ctime\n");
        for (int i = 0; i < NSEM; i++) {
            struct semset *e = &sp->sems[i];
            if (!e->p.used)
                continue;
            IPC_APPEND("%10d %10d  %4o %10d %5u %5u %5u %5u %10lld %10lld\n",
                       e->p.key, make_id(&e->p, i, NSEM), e->p.mode & 0777, e->nsems, e->p.uid, e->p.gid,
                       e->p.cuid, e->p.cgid, (long long)e->otime, (long long)e->ctime);
        }
    }
    return len;
}

/* /proc/sys/kernel/shmmax (0), shmmni, shmall, msgmax, msgmnb, msgmni,
   sem (6): the limits, read only (fixed here), as IPC_INFO tells them */
long ipc_sysctl(int which, char *buf, size_t n)
{
    uint64_t top = UWORD == 4 ? 0xFFFFFFFFull : ~0ull;
    uint64_t v[6];
    for (int k = 0; k < 6; k++)
        v[k] = lim(k);
    if (which == 6)
        return ksnprintf(buf, n, "%d\t%d\t%d\t%d\n", SEMMSL, NSEM * SEMMSL, SEMOPM, NSEM);
    if (which < 0 || which > 5)
        return 0;
    return ksnprintf(buf, n, "%llu\n", (unsigned long long)(v[which] > top ? top : v[which]));
}

/* buf checked by the caller for SHMID_SIZE bytes */
long sys_shmctl(int id, int cmd, void *buf)
{
    cmd &= ~IPC_64;
    if (cmd == IPC_INFO) {
        uint64_t info[9] = { lim(L_SHMMAX), 1, lim(L_SHMMNI), NSHM, lim(L_SHMALL), 0, 0, 0, 0 };
        put_longs(buf, info, 9);
        int top = 0;
        for (int i = 0; i < NSHM; i++)
            if (ipc()->shms[i].p.used)
                top = i;
        return top;
    }
    if (cmd == SHM_INFO) {
        uint64_t info[6] = { 0 };       /* used_ids (an int, padded), tot, rss, swp .. */
        int top = 0;
        shm_sweep();
        for (int i = 0; i < NSHM; i++)
            if (ipc()->shms[i].p.used) {
                info[0]++;
                info[1] += PAGE_ROUND_UP(ipc()->shms[i].size) / PAGE_SIZE;
                info[2] += PAGE_ROUND_UP(ipc()->shms[i].size) / PAGE_SIZE;
                top = i;
            }
        put_longs(buf, info, 6);
        return top;
    }
    if (cmd == SHM_STAT || cmd == SHM_STAT_ANY) {
        shm_sweep();
        if (id < 0 || id >= NSHM || !ipc()->shms[id].p.used)
            return -EINVAL;
        if (cmd == SHM_STAT && !allowed(&ipc()->shms[id].p, 4))
            return -EACCES;
        return shm_stat(&ipc()->shms[id], id, buf, 1);
    }
    struct shm *s = shm_get(id);
    if (!s)
        return -EINVAL;
    switch (cmd) {
    case IPC_STAT:
        if (!allowed(&s->p, 4))
            return -EACCES;
        return shm_stat(s, 0, buf, 0);
    case IPC_SET:
        if (!owner(&s->p))
            return -EPERM;
        perm_set(&s->p, buf);
        s->ctime = wall();
        return 0;
    case IPC_RMID:
        if (!owner(&s->p))
            return -EPERM;
        if (s->p.mode & SHM_DEST)
            return 0;
        s->p.mode |= SHM_DEST;
        s->p.key = IPC_PRIVATE;
        inode_drop(s->keep);            /* the pages go with the last mapping */
        s->ip = 0;
        shm_sweep();
        return 0;
    case SHM_LOCK:
    case SHM_UNLOCK:
        if (!capable(CAP_IPC_LOCK))
            return -EPERM;              /* (its pages are never swapped here anyway) */
        if (cmd == SHM_LOCK)
            s->p.mode |= 02000;         /* SHM_LOCKED, told by IPC_STAT as Linux's (shmctl07) */
        else
            s->p.mode &= ~02000u;
        return 0;
    }
    return -EINVAL;
}

/* ---- semaphores ---- */

static struct semset *sem_get(int id)
{
    int i = id < 0 ? -1 : id % NSEM;
    if (i < 0 || !ipc()->sems[i].p.used || ipc()->sems[i].p.seq != id / NSEM + 1)
        return 0;
    return &ipc()->sems[i];
}

/* the undo records of a set go when it does */
static void undo_forget(int semid)
{
    for (struct undo **pp = &ipc()->undos; *pp;) {
        struct undo *u = *pp;
        if (u->semid == semid) {
            *pp = u->next;
            kfree(u);
        } else {
            pp = &u->next;
        }
    }
}

/* SETVAL and SETALL start the adjustments of a semaphore over */
static void undo_clear(int semid, int num)
{
    for (struct undo *u = ipc()->undos; u; u = u->next)
        if (u->semid == semid) {
            if (num < 0)
                memset(u->adj, 0, (size_t)u->nsems * sizeof u->adj[0]);
            else
                u->adj[num] = 0;
        }
}

static struct undo *undo_for(int semid, int nsems)
{
    for (struct undo *u = ipc()->undos; u; u = u->next)
        if (u->semid == semid && u->tgid == current->tgid)
            return u;
    struct undo *u = kzalloc(sizeof *u + (size_t)nsems * sizeof u->adj[0]);
    if (!u)
        return 0;
    u->tgid = current->tgid;
    u->semid = semid;
    u->nsems = nsems;
    u->next = ipc()->undos;
    ipc()->undos = u;
    return u;
}

long sys_semget(int32_t key, int nsems, int flag)
{
    if (key != IPC_PRIVATE)
        for (int i = 0; i < NSEM; i++) {
            struct semset *s = &ipc()->sems[i];
            if (!s->p.used || s->p.key != key)
                continue;
            if ((flag & IPC_CREAT) && (flag & IPC_EXCL))
                return -EEXIST;
            if (!get_allowed(&s->p, flag))
                return -EACCES;
            if (nsems > s->nsems)
                return -EINVAL;
            return make_id(&s->p, i, NSEM);
        }
    if (key != IPC_PRIVATE && !(flag & IPC_CREAT))
        return -ENOENT;
    if (nsems <= 0 || nsems > SEMMSL)
        return -EINVAL;
    for (int i = 0; i < NSEM; i++) {
        struct semset *s = &ipc()->sems[i];
        if (s->p.used)
            continue;
        struct ksem *k = kzalloc((size_t)nsems * sizeof *k);
        if (!k)
            return -ENOMEM;
        perm_init(&s->p, key, flag);
        s->nsems = nsems;
        s->sems = k;
        s->otime = 0;
        s->ctime = wall();
        return make_id(&s->p, i, NSEM);
    }
    return -ENOSPC;
}

struct sembuf_k {
    uint16_t num;
    int16_t op;
    int16_t flg;
};

static uint64_t ticks_of(const int64_t *ts)    /* a timeout: rounded up, one more */
{
    return (uint64_t)ts[0] * HZ + ((uint64_t)ts[1] + 1000000000 / HZ - 1) / (1000000000 / HZ) + 1;
}

/* the operations, all or none; ops and timeout are in kernel memory */
long sys_semtimedop(int id, const struct sembuf_k *ops, int nops, const int64_t *timeout)
{
    if (nops <= 0 || nops > SEMOPM)
        return nops <= 0 ? -EINVAL : -E2BIG;
    if (timeout && (timeout[0] < 0 || timeout[1] < 0 || timeout[1] >= 1000000000))
        return -EINVAL;
    struct semset *s = sem_get(id);
    if (!s)
        return -EINVAL;
    int alter = 0, undo = 0;
    for (int i = 0; i < nops; i++) {
        if (ops[i].num >= s->nsems)
            return -EFBIG;
        if (ops[i].op)
            alter = 1;
        if (ops[i].flg & SEM_UNDO)
            undo = 1;
    }
    if (!allowed(&s->p, alter ? 2 : 4))
        return -EACCES;
    uint64_t gen = s->p.gen;
    uint64_t deadline = timeout ? ticks + ticks_of(timeout) : 0;
    for (;;) {
        /* would every operation go through? */
        int block = -1, zero = 0;
        int32_t vals[SEMOPM];
        for (int i = 0; i < nops && block < 0; i++) {
            struct ksem *k = &s->sems[ops[i].num];
            int32_t v = k->val;
            for (int j = 0; j < i; j++)         /* earlier operations on the same one */
                if (ops[j].num == ops[i].num)
                    v = vals[j];
            if (ops[i].op == 0) {
                if (v != 0) {
                    block = i;
                    zero = 1;
                }
            } else if (ops[i].op < 0 && v + ops[i].op < 0) {
                block = i;
            } else if (v + ops[i].op > SEMVMX) {
                return -ERANGE;
            }
            vals[i] = v + ops[i].op;
        }
        if (block < 0) {
            struct undo *u = undo ? undo_for(id, s->nsems) : 0;
            if (undo && !u)
                return -ENOMEM;
            for (int i = 0; i < nops; i++) {
                struct ksem *k = &s->sems[ops[i].num];
                k->val += ops[i].op;
                k->pid = pid_of();
                if ((ops[i].flg & SEM_UNDO) && ops[i].op)
                    u->adj[ops[i].num] -= ops[i].op;
            }
            s->otime = wall();
            wakeup(&ipc_chan);
            return 0;
        }
        if (ops[block].flg & IPC_NOWAIT)
            return -EAGAIN;
        if (timeout && deadline_passed(deadline))
            return -EAGAIN;
        struct ksem *k = &s->sems[ops[block].num];
        if (zero)
            k->zcnt++;
        else
            k->ncnt++;
        int r = sleep_until(&ipc_chan, deadline);
        if (!s->p.used || s->p.gen != gen)
            return -EIDRM;
        if (zero)
            k->zcnt--;
        else
            k->ncnt--;
        if (r < 0)
            return -EINTR;
    }
}

struct semid_ds_k {
    struct ipc_perm_k perm;
    int64_t otime;
#if !defined ARCH_GENERIC_STAT && !defined ARCH_PPC_ABI
    uint64_t unused1;                   /* (x86's alone) */
#endif
    int64_t ctime;
#if !defined ARCH_GENERIC_STAT && !defined ARCH_PPC_ABI
    uint64_t unused2;
#endif
    uint64_t nsems;
    uint64_t unused3, unused4;
};
#if defined ARCH_GENERIC_STAT || defined ARCH_PPC_ABI
_Static_assert(UWORD == 4 || sizeof(struct semid_ds_k) == 88, "semid64_ds");
#else
_Static_assert(UWORD == 4 || sizeof(struct semid_ds_k) == 104, "semid64_ds");
#endif

static void sem_stat(struct semset *s, void *buf)
{
    struct semid_ds_k o;
    memset(&o, 0, sizeof o);
    perm_out(&s->p, &o.perm);
    o.otime = s->otime;
    o.ctime = s->ctime;
    o.nsems = (uint64_t)s->nsems;
#ifdef ARCH_IPC_HIGH_LAST
    uint32_t *w = perm32(buf, &s->p);
    w[0] = (uint32_t)o.otime, w[1] = (uint32_t)o.ctime, w[2] = (uint32_t)o.nsems;
    w[3] = (uint32_t)(o.otime >> 32), w[4] = (uint32_t)(o.ctime >> 32);
#elif defined USER_ILP32
    uint32_t *w = time32(time32(perm32(buf, &s->p), o.otime), o.ctime);
    w[0] = (uint32_t)o.nsems, w[1] = w[2] = 0;
#else
    memcpy(buf, &o, sizeof o);
#endif
}

/* the size of what arg points at, for the caller to check (0: a value) */
long semctl_argsize(int id, int cmd)
{
    cmd &= ~IPC_64;
    switch (cmd) {
    case IPC_STAT: case SEM_STAT: case SEM_STAT_ANY: case IPC_SET:
#ifdef ARCH_IPC_HIGH_LAST
        return 56;
#endif
        return UWORD == 4 ? 64 : sizeof(struct semid_ds_k);
    case IPC_INFO: case SEM_INFO:
        return 40;
    case GETALL: case SETALL: {
        struct semset *s = sem_get(id);
        return s ? s->nsems * 2 : 0;
    }
    }
    return 0;
}

long sys_semctl(int id, int num, int cmd, unsigned long arg)
{
    cmd &= ~IPC_64;
    void *buf = (void *)arg;
    if (cmd == IPC_INFO || cmd == SEM_INFO) {
        /* struct seminfo: semmap, semmni, semmns, semmnu, semmsl, semopm, semume, semusz, semvmx, semaem */
        int32_t info[10] = { 0, NSEM, NSEM * SEMMSL, NSEM * SEMMSL, SEMMSL, SEMOPM, SEMOPM, 0, SEMVMX, SEMVMX };
        int top = 0, used = 0, total = 0;
        for (int i = 0; i < NSEM; i++)
            if (ipc()->sems[i].p.used) {
                top = i;
                used++;
                total += ipc()->sems[i].nsems;
            }
        if (cmd == SEM_INFO) {
            info[7] = used;             /* semusz */
            info[9] = total;            /* semaem */
        }
        memcpy(buf, info, sizeof info);
        return top;
    }
    if (cmd == SEM_STAT || cmd == SEM_STAT_ANY) {
        if (id < 0 || id >= NSEM || !ipc()->sems[id].p.used)
            return -EINVAL;
        if (cmd == SEM_STAT && !allowed(&ipc()->sems[id].p, 4))
            return -EACCES;
        sem_stat(&ipc()->sems[id], buf);
        return make_id(&ipc()->sems[id].p, id, NSEM);
    }
    struct semset *s = sem_get(id);
    if (!s)
        return -EINVAL;
    switch (cmd) {
    case IPC_STAT:
        if (!allowed(&s->p, 4))
            return -EACCES;
        sem_stat(s, buf);
        return 0;
    case IPC_SET:
        if (!owner(&s->p))
            return -EPERM;
        perm_set(&s->p, buf);
        s->ctime = wall();
        return 0;
    case IPC_RMID:
        if (!owner(&s->p))
            return -EPERM;
        s->p.used = 0;
        kfree(s->sems);
        s->sems = 0;
        undo_forget(id);
        wakeup(&ipc_chan);              /* the waiters: EIDRM */
        return 0;
    case GETALL:
        if (!allowed(&s->p, 4))
            return -EACCES;
        for (int i = 0; i < s->nsems; i++)
            ((uint16_t *)buf)[i] = (uint16_t)s->sems[i].val;
        return 0;
    case SETALL:
        if (!allowed(&s->p, 2))
            return -EACCES;
        for (int i = 0; i < s->nsems; i++)
            if (((uint16_t *)buf)[i] > SEMVMX)
                return -ERANGE;
        for (int i = 0; i < s->nsems; i++) {
            s->sems[i].val = ((uint16_t *)buf)[i];
            s->sems[i].pid = pid_of();
        }
        undo_clear(id, -1);
        s->ctime = wall();
        wakeup(&ipc_chan);
        return 0;
    }
    if (num < 0 || num >= s->nsems)
        return -EINVAL;
    struct ksem *k = &s->sems[num];
    switch (cmd) {
    case GETVAL:  return allowed(&s->p, 4) ? k->val : -EACCES;
    case GETPID:  return allowed(&s->p, 4) ? pid_vnr(k->pid) : -EACCES;
    case GETNCNT: return allowed(&s->p, 4) ? k->ncnt : -EACCES;
    case GETZCNT: return allowed(&s->p, 4) ? k->zcnt : -EACCES;
    case SETVAL: {
        int v = (int)(int32_t)(CPU_BIG_ENDIAN && UWORD == 8 ? arg >> 32 : arg);     /* (a union, by value: its first bytes) */
        if (!allowed(&s->p, 2))
            return -EACCES;
        if (v < 0 || v > SEMVMX)
            return -ERANGE;
        k->val = v;
        k->pid = pid_of();
        undo_clear(id, num);
        s->ctime = wall();
        wakeup(&ipc_chan);
        return 0;
    }
    }
    return -EINVAL;
}

/* a process goes: its SEM_UNDO adjustments are made, as far as they can */
void ipc_exit(int tgid)
{
    int changed = 0;
    for (struct undo **pp = &ipc()->undos; *pp;) {
        struct undo *u = *pp;
        if (u->tgid != tgid) {
            pp = &u->next;
            continue;
        }
        struct semset *s = sem_get(u->semid);
        if (s)
            for (int i = 0; i < u->nsems && i < s->nsems; i++)
                if (u->adj[i]) {
                    int32_t v = s->sems[i].val + u->adj[i];
                    s->sems[i].val = v < 0 ? 0 : v > SEMVMX ? SEMVMX : v;
                    s->sems[i].pid = tgid;
                    changed = 1;
                }
        *pp = u->next;
        kfree(u);
    }
    if (changed)
        wakeup(&ipc_chan);
}

/* ---- message queues ---- */

static struct msq *msq_get(int id)
{
    int i = id < 0 ? -1 : id % NMSQ;
    if (i < 0 || !ipc()->msqs[i].p.used || ipc()->msqs[i].p.seq != id / NMSQ + 1)
        return 0;
    return &ipc()->msqs[i];
}

long sys_msgget(int32_t key, int flag)
{
    if (key != IPC_PRIVATE)
        for (int i = 0; i < NMSQ; i++) {
            struct msq *q = &ipc()->msqs[i];
            if (!q->p.used || q->p.key != key)
                continue;
            if ((flag & IPC_CREAT) && (flag & IPC_EXCL))
                return -EEXIST;
            if (!get_allowed(&q->p, flag))
                return -EACCES;
            return make_id(&q->p, i, NMSQ);
        }
    if (key != IPC_PRIVATE && !(flag & IPC_CREAT))
        return -ENOENT;
    uint64_t queues = 0;
    for (int i = 0; i < NMSQ; i++)
        queues += ipc()->msqs[i].p.used != 0;
    if (queues >= lim(L_MSGMNI))
        return -ENOSPC;                 /* (msgmni, as Linux's) */
    for (int i = 0; i < NMSQ; i++) {
        struct msq *q = &ipc()->msqs[i];
        if (q->p.used)
            continue;
        perm_init(&q->p, key, flag);
        q->head = q->tail = 0;
        q->cbytes = q->qnum = 0;
        q->qbytes = lim(L_MSGMNB);
        q->stime = q->rtime = 0;
        q->ctime = wall();
        q->lspid = q->lrpid = 0;
        return make_id(&q->p, i, NMSQ);
    }
    return -ENOSPC;
}

/* msgp: a long type, then the text (checked by the caller) */
long sys_msgsnd(int id, const void *msgp, uint64_t size, int flag)
{
    struct msq *q = msq_get(id);
    if (!q)
        return -EINVAL;
    if (size > lim(L_MSGMAX))
        return -EINVAL;
    int64_t type = *(const int64_t *)msgp;
    if (type < 1)
        return -EINVAL;
    if (!allowed(&q->p, 2))
        return -EACCES;
    uint64_t gen = q->p.gen;
    while (q->cbytes + size > q->qbytes || q->qnum + 1 > q->qbytes) {
        if (flag & IPC_NOWAIT)
            return -EAGAIN;
        int r = sleep_until(&ipc_chan, 0);
        if (!q->p.used || q->p.gen != gen)
            return -EIDRM;
        if (r < 0)
            return -EINTR;
    }
    struct msg *m = kmalloc(sizeof *m + size);
    if (!m)
        return -ENOMEM;
    m->next = 0;
    m->type = type;
    m->len = size;
    memcpy(m->text, (const char *)msgp + 8, size);
    if (q->tail)
        q->tail->next = m;
    else
        q->head = m;
    q->tail = m;
    q->cbytes += size;
    q->qnum++;
    q->stime = wall();
    q->lspid = pid_of();
    wakeup(&ipc_chan);
    return 0;
}

/* the message msgrcv would take, and the link to it */
static struct msg **msg_pick(struct msq *q, int64_t type, int flag)
{
    struct msg **best = 0;
    for (struct msg **pp = &q->head; *pp; pp = &(*pp)->next) {
        struct msg *m = *pp;
        if (type == 0)
            return pp;
        if (type > 0) {
            if ((flag & MSG_EXCEPT) ? m->type != type : m->type == type)
                return pp;
        } else if (m->type <= -type && (!best || m->type < (*best)->type)) {
            best = pp;
        }
    }
    return best;
}

long sys_msgrcv(int id, void *msgp, uint64_t size, int64_t type, int flag)
{
    if ((int64_t)size < 0)
        return -EINVAL;
    if (flag & MSG_COPY)
        return -ENOSYS;                 /* checkpoint/restore's: not here */
    struct msq *q = msq_get(id);
    if (!q)
        return -EINVAL;
    if (!allowed(&q->p, 4))
        return -EACCES;
    uint64_t gen = q->p.gen;
    for (;;) {
        struct msg **pp = msg_pick(q, type, flag);
        if (pp) {
            struct msg *m = *pp;
            if (m->len > size && !(flag & MSG_NOERROR))
                return -E2BIG;
            uint64_t n = m->len < size ? m->len : size;
            *(int64_t *)msgp = m->type;
            memcpy((char *)msgp + 8, m->text, n);
            *pp = m->next;
            if (q->tail == m) {
                q->tail = 0;
                for (struct msg *t = q->head; t; t = t->next)
                    q->tail = t;
            }
            q->cbytes -= m->len;
            q->qnum--;
            q->rtime = wall();
            q->lrpid = pid_of();
            kfree(m);
            wakeup(&ipc_chan);
            return (long)n;
        }
        if (flag & IPC_NOWAIT)
            return -ENOMSG;
        int r = sleep_until(&ipc_chan, 0);
        if (!q->p.used || q->p.gen != gen)
            return -EIDRM;
        if (r < 0)
            return -EINTR;
    }
}

struct msqid_ds_k {
    struct ipc_perm_k perm;
    int64_t stime, rtime, ctime;
    uint64_t cbytes, qnum, qbytes;
    int32_t lspid, lrpid;
    uint64_t unused4, unused5;
};
_Static_assert(UWORD == 4 || sizeof(struct msqid_ds_k) == 120, "msqid64_ds");

static void msq_stat(struct msq *q, void *buf)
{
    struct msqid_ds_k o;
    memset(&o, 0, sizeof o);
    perm_out(&q->p, &o.perm);
    o.stime = q->stime;
    o.rtime = q->rtime;
    o.ctime = q->ctime;
    o.cbytes = q->cbytes;
    o.qnum = q->qnum;
    o.qbytes = q->qbytes;
    o.lspid = pid_vnr(q->lspid);
    o.lrpid = pid_vnr(q->lrpid);
#ifdef USER_ILP32
    uint32_t *w = time32(time32(time32(perm32(buf, &q->p), o.stime), o.rtime), o.ctime);
    w[0] = (uint32_t)o.cbytes, w[1] = (uint32_t)o.qnum, w[2] = (uint32_t)o.qbytes;
    w[3] = (uint32_t)o.lspid, w[4] = (uint32_t)o.lrpid, w[5] = w[6] = 0;
    _Static_assert(MSQID_SIZE == (9 + 6 + 7) * 4, "msqid64_ds");
#else
    memcpy(buf, &o, sizeof o);
#endif
}

/* buf checked by the caller for MSQID_SIZE bytes */
long sys_msgctl(int id, int cmd, void *buf)
{
    cmd &= ~IPC_64;
    if (cmd == IPC_INFO || cmd == MSG_INFO) {
        int32_t info[8] = { 0, 0, (int32_t)lim(L_MSGMAX), (int32_t)lim(L_MSGMNB), (int32_t)lim(L_MSGMNI), 0, 0, 0 };
        int top = 0;
        for (int i = 0; i < NMSQ; i++)
            if (ipc()->msqs[i].p.used) {
                top = i;
                if (cmd == MSG_INFO) {
                    info[0]++;                          /* msgpool: queues in use */
                    info[1] += (int32_t)ipc()->msqs[i].qnum;   /* msgmap: messages */
                    info[6] += (int32_t)ipc()->msqs[i].cbytes; /* msgtql: bytes */
                }
            }
        memcpy(buf, info, sizeof info);
        return top;
    }
    if (cmd == MSG_STAT || cmd == MSG_STAT_ANY) {
        if (id < 0 || id >= NMSQ || !ipc()->msqs[id].p.used)
            return -EINVAL;
        if (cmd == MSG_STAT && !allowed(&ipc()->msqs[id].p, 4))
            return -EACCES;
        msq_stat(&ipc()->msqs[id], buf);
        return make_id(&ipc()->msqs[id].p, id, NMSQ);
    }
    struct msq *q = msq_get(id);
    if (!q)
        return -EINVAL;
    switch (cmd) {
    case IPC_STAT:
        if (!allowed(&q->p, 4))
            return -EACCES;
        msq_stat(q, buf);
        return 0;
    case IPC_SET: {
        if (!owner(&q->p))
            return -EPERM;
        uint64_t qbytes = UWORD == 4 ? ((const uint32_t *)buf)[17] : ((struct msqid_ds_k *)buf)->qbytes;
        if (qbytes > lim(L_MSGMNB) && qbytes > q->qbytes && !capable(CAP_SYS_RESOURCE))
            return -EPERM;
        perm_set(&q->p, buf);
        q->qbytes = qbytes;
        q->ctime = wall();
        wakeup(&ipc_chan);
        return 0;
    }
    case IPC_RMID:
        if (!owner(&q->p))
            return -EPERM;
        for (struct msg *m = q->head, *nx; m; m = nx) {
            nx = m->next;
            kfree(m);
        }
        q->head = q->tail = 0;
        q->p.used = 0;
        wakeup(&ipc_chan);
        return 0;
    }
    return -EINVAL;
}

/* ---- namespaces ---- */

struct ipc_space *ipc_space_new(void)
{
    return kzalloc(sizeof(struct ipc_space));
}

/* an IPC namespace ends (nobody is in it): everything in it goes, as by
   IPC_RMID; a segment still mapped somewhere stays until it is detached */
void ipc_space_free(struct ipc_space *sp)
{
    for (int i = 0; i < NSHM; i++)
        if (sp->shms[i].p.used && !(sp->shms[i].p.mode & SHM_DEST))
            inode_drop(sp->shms[i].keep);
    for (int i = 0; i < NSEM; i++)
        if (sp->sems[i].p.used)
            kfree(sp->sems[i].sems);
    for (int i = 0; i < NMSQ; i++)
        for (struct msg *m = sp->msqs[i].head, *nx; m; m = nx) {
            nx = m->next;
            kfree(m);
        }
    for (struct undo *u = sp->undos, *nx; u; u = nx) {
        nx = u->next;
        kfree(u);
    }
    kfree(sp);
}
