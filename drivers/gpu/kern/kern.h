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
    struct bsd_call *call;              /* a client's ioctl this thread serves (kern/file.c), or 0 */
};
struct bsd_tdx *bsd_tdx(struct thread *td);

/* a lock word's wait: while its low 32 bits read val, at most a
   while (a lost wakeup costs only that) */
void bsd_lockwait(volatile uintptr_t *w, uintptr_t val);
void bsd_lockwake(volatile uintptr_t *w);

/* ---- the bridge's entry (kern/file.c): errnos are FreeBSD's; ua and
   uctx: the client's memory for copyin/copyout during the call ---- */
struct file;
/* memory the device can reach (kern/vm.c): DMA memory once the device is
   open, plain before; freed by bsd_dma_mem_free */
void *bsd_dma_mem(size_t len, size_t align, vm_paddr_t high, vm_paddr_t boundary);
void bsd_dma_mem_free(void *va, size_t len);
typedef int (*bsd_ua_t)(void *uctx, void *uaddr, void *kaddr, size_t len, int out);
void bsd_init(void);
void bsd_fini(void);
void bsd_dev_names(const char *prefix, void (*fn)(void *arg, const char *name), void *arg);
int bsd_dev_open(const char *name, int fflags, struct file **fpp, bsd_ua_t ua, void *uctx);
int bsd_file_ioctl(struct file *fp, unsigned long cmd, void *data, bsd_ua_t ua, void *uctx);
int bsd_file_read(struct file *fp, void *uaddr, size_t len, size_t *got, bsd_ua_t ua, void *uctx);
int bsd_file_poll(struct file *fp, int events);
void bsd_file_close(struct file *fp);
struct file *bsd_fd_take(int fd);
void bsd_set_selhook(void (*fn)(void));
/* descriptors in a client's ioctl are the client's (kern/file.c) */
struct bsd_fdhooks {
    int (*reserve)(void *uctx, int cloexec);            /* a number of the client's, or -errno (Linux's) */
    void (*fill)(void *uctx, int n, struct file *fp);   /* fp installed at n (or not: n freed) */
    void (*unreserve)(void *uctx, int n);
    struct file *(*take)(void *uctx, int n);            /* the client's n as a file here (held), or 0 */
};
void bsd_set_fdhooks(const struct bsd_fdhooks *h);
#endif
