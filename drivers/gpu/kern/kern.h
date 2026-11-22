/* drivers/gpu/kern: shared between the kernel side's own files */
#ifndef RAINYDAY_GPU_KERN_H
#define RAINYDAY_GPU_KERN_H
struct thread;

/* ours, after each struct thread */
struct bsd_tdx {
    void (*fn)(void *);                 /* a kthread's */
    void *arg;
    int started;
    volatile int exited;
    volatile int wake;                  /* sleepq: bumped to wake it (a futex word) */
    void *wchan;                        /* what it sleeps on, or 0 */
    struct thread *qnext;               /* the sleep queue's list */
    int queue;
    int timedout;
    long long deadline;                 /* sleepq_set_timeout: ns, or 0 */
    /* user memory (copyin, copyout): the client's this thread serves, or
       none (EFAULT). out: kernel to user. 0 or an errno */
    int (*uaccess)(void *uctx, void *uaddr, void *kaddr, size_t len, int out);
    void *uctx;
};
struct bsd_tdx *bsd_tdx(struct thread *td);

/* a lock word's wait: while its low 32 bits read val, at most a
   while (a lost wakeup costs only that) */
void bsd_lockwait(volatile uintptr_t *w, uintptr_t val);
void bsd_lockwake(volatile uintptr_t *w);
#endif
