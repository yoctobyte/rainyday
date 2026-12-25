/* the cgroup memory controller (memcg.c): each page a program's memory, a
   tmpfs or the page cache takes is counted in its cgroup and those above it */
#ifndef MEMCG_H
#define MEMCG_H
#include "config.h"
#include <stdint.h>
#include <stddef.h>
struct proc;
struct memcg;
struct inode;
enum { MEMCG_ANON, MEMCG_FILE, MEMCG_SHMEM, MEMCG_KINDS };
enum { MEMCG_TRY,       /* no room: -ENOMEM, nothing else */
       MEMCG_WAIT,      /* no room: the cgroup's page cache given back; still none: -ENOMEM, and the
                           oom_kill() that follows kills in that cgroup */
       MEMCG_FORCE };   /* counted, past the limit too (memcg_room asked before) */
enum { MEMCG_F_CURRENT, MEMCG_F_PEAK, MEMCG_F_MAX, MEMCG_F_EVENTS, MEMCG_F_STAT, MEMCG_F_GROUP,
       MEMCG_F_HIGH, MEMCG_F_LOW, MEMCG_F_MIN, MEMCG_F_RECLAIM,
       MEMCG_F_SWAP_CURRENT, MEMCG_F_SWAP_PEAK, MEMCG_F_SWAP_MAX, MEMCG_F_SWAP_EVENTS };
/* cgroup.c's */
struct cgroup;
struct memcg *cgroup_memcg(struct proc *p);         /* the one p's pages are counted in; 0: none */
int cgroup_holds(struct cgroup *cg, struct proc *p);    /* p is in cg or below */
/* MEMCG: 1, or 0 where it is not built: what follows are then stubs, and
   an if (MEMCG) leaves out the rest (docs/design.md: no #if in a .c file) */
#ifdef CONFIG_MEMCG
#define MEMCG 1
int memcg_charge(struct proc *p, uint64_t pa, uint64_t n, int kind, int how);  /* the n frames from pa on */
int memcg_room(uint64_t pages);         /* room for so many more of current's: waits, killing if need be; -ENOMEM */
void memcg_uncharge(uint16_t owner, uint64_t n);    /* (pmm.c: n frames of this owner freed) */
int memcg_oom(int *done);               /* oom_kill's: current's last charge failed at a limit: *done as oom_kill's; 0: it did not */
void memcg_forget(struct proc *p);      /* that note dropped (the machine is out of memory, not the cgroup; an exit) */
int memcg_owns(struct memcg *m, uint64_t pa);       /* the frame is counted in m or below it */
void memcg_reclaim_start(void);         /* a reclaim begins (memory.events' low: once in each) */
int memcg_reclaimable(struct memcg *of, uint64_t pa, int pass);     /* reclaim for of (0: all) may take it; pass 1: below memory.low too */
int memcg_swap_charge(uint64_t pa);     /* the frame's page going out: its cgroup's swap slot counted (its owner number), -1: past memory.swap.max */
void memcg_swap_uncharge(int owner);    /* a slot memcg_swap_charge counted, let go of */
void memcg_swap_fail(uint64_t pa);      /* no swap slot for the frame's page: memory.swap.events' fail */
void memcg_high_wait(void);             /* user_return's, past a memory.high */
void memcg_exit(struct proc *p);        /* memcg_forget, and its memory.high note dropped */
struct memcg *memcg_new(struct cgroup *cg, struct memcg *parent);
void memcg_offline(struct memcg *m);    /* its controller off, or the cgroup removed: its pages the parent's */
void memcg_events(struct memcg *m, struct inode *events);
long memcg_show(struct memcg *m, int what, char *s, size_t size);
int memcg_set(struct memcg *m, int what, const char *w);
#else
#define MEMCG 0
static inline int memcg_charge(struct proc *p, uint64_t pa, uint64_t n, int kind, int how)
{
    (void)p, (void)pa, (void)n, (void)kind, (void)how;
    return 0;
}
static inline int memcg_room(uint64_t pages) { (void)pages; return 0; }
static inline void memcg_uncharge(uint16_t owner, uint64_t n) { (void)owner, (void)n; }
static inline struct memcg *memcg_new(struct cgroup *cg, struct memcg *parent) { (void)cg, (void)parent; return 0; }
static inline void memcg_offline(struct memcg *m) { (void)m; }
static inline void memcg_events(struct memcg *m, struct inode *events) { (void)m, (void)events; }
static inline long memcg_show(struct memcg *m, int what, char *s, size_t size)
{
    (void)m, (void)what, (void)s, (void)size;
    return 0;
}
static inline int memcg_set(struct memcg *m, int what, const char *w) { (void)m, (void)what, (void)w; return 0; }
static inline int memcg_oom(int *done) { (void)done; return 0; }
static inline void memcg_forget(struct proc *p) { (void)p; }
static inline int memcg_owns(struct memcg *m, uint64_t pa) { (void)m, (void)pa; return 0; }
static inline void memcg_reclaim_start(void) { }
static inline int memcg_reclaimable(struct memcg *of, uint64_t pa, int pass) { (void)pa, (void)pass; return !of; }
static inline int memcg_swap_charge(uint64_t pa) { (void)pa; return 0; }
static inline void memcg_swap_uncharge(int owner) { (void)owner; }
static inline void memcg_swap_fail(uint64_t pa) { (void)pa; }
static inline void memcg_high_wait(void) { }
static inline void memcg_exit(struct proc *p) { (void)p; }
#endif
#endif
