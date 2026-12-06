/* Rainyday: RULSW, NT processes (rulsw.c; the unit CONFIG_RULSW; ticket
   0083). Off: no field in struct proc, no hook in the system call path:
   rulsw_on() is 0 and the compiler drops the rest; /dev/rulsw fails to
   open and PR_RULSW_ENTER is unknown. */
#ifndef RAINYDAY_RULSW_H
#define RAINYDAY_RULSW_H
#include <stdint.h>
#include "config.h"
#include "proc.h"

struct file;
struct trapframe;

#ifdef CONFIG_RULSW
static inline int rulsw_on(const struct proc *p) { return p->rulsw; }
long rulsw_syscall(struct trapframe *tf);       /* an NT process's system call: to NNT */
int rulsw_trap(struct trapframe *tf);           /* its int 0x2d (a #GP): to NNT; 0: not that */
void rulsw_interrupted(struct trapframe *tf);
static inline void rulsw_user_return(struct trapframe *tf)
{
    if (current->rulsw_intr)
        rulsw_interrupted(tf);
}
long rulsw_enter(void);                         /* prctl(PR_RULSW_ENTER) */
static inline void rulsw_exec(struct proc *p) { p->rulsw = 0; }
/* exec of a file starting with "MZ": the PE loader runs it, as a script's
   interpreter (the loader maps it and enters NT mode); else 0 */
#define RULSW_PELOAD "/usr/lib/nnt/peload"
static inline const char *rulsw_pe_interp(const char *head, long n)
{
    return n >= 2 && head[0] == 'M' && head[1] == 'Z' ? RULSW_PELOAD : 0;
}
int rulsw_open(struct file **out, int flags);
void rulsw_close(struct file *f);
long rulsw_read(struct file *f, void *buf, uint64_t n);
long rulsw_write(struct file *f, const void *buf, uint64_t n);
int rulsw_poll(struct file *f);
void rulsw_make_node(void);
#else
static inline int rulsw_on(const struct proc *p) { (void)p; return 0; }
static inline long rulsw_syscall(struct trapframe *tf) { (void)tf; return -38; }
static inline int rulsw_trap(struct trapframe *tf) { (void)tf; return 0; }
static inline void rulsw_user_return(struct trapframe *tf) { (void)tf; }
static inline long rulsw_enter(void) { return -22; }
static inline void rulsw_exec(struct proc *p) { (void)p; }
static inline const char *rulsw_pe_interp(const char *head, long n) { (void)head; (void)n; return 0; }
static inline int rulsw_open(struct file **out, int flags) { (void)out; (void)flags; return -6; }
static inline void rulsw_close(struct file *f) { (void)f; }
static inline long rulsw_read(struct file *f, void *buf, uint64_t n) { (void)f; (void)buf; (void)n; return -19; }
static inline long rulsw_write(struct file *f, const void *buf, uint64_t n) { (void)f; (void)buf; (void)n; return -19; }
static inline int rulsw_poll(struct file *f) { (void)f; return 0; }
static inline void rulsw_make_node(void) {}
#endif

/* syscall.c's: Linux call nr in the current thread's context (a delegated call) */
long syscall_run(struct trapframe *tf, uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2,
                 uint64_t a3, uint64_t a4, uint64_t a5);

#endif
