/* Gibux: the Linux x86-64 syscall interface (the subset pxx programs use). */
#include <stdint.h>
#include "proc.h"
#include "mm.h"
#include "console.h"
#include "kprintf.h"
#include "arch/x86_64/trap.h"
#include "arch/x86_64/x86.h"

#define EPERM    1
#define EBADF    9
#define ENOMEM   12
#define EFAULT   14
#define EINVAL   22
#define ENOTTY   25
#define ENOSYS   38

#define SYS_read            0
#define SYS_write           1
#define SYS_mmap            9
#define SYS_munmap          11
#define SYS_brk             12
#define SYS_rt_sigaction    13
#define SYS_rt_sigprocmask  14
#define SYS_ioctl           16
#define SYS_writev          20
#define SYS_getpid          39
#define SYS_exit            60
#define SYS_getrlimit       97
#define SYS_getuid          102
#define SYS_getgid          104
#define SYS_geteuid         107
#define SYS_getegid         108
#define SYS_getppid         110
#define SYS_sigaltstack     131
#define SYS_arch_prctl      158
#define SYS_gettid          186
#define SYS_exit_group      231
#define SYS_prlimit64       302

#define ARCH_SET_GS 0x1001
#define ARCH_SET_FS 0x1002
#define ARCH_GET_FS 0x1003
#define ARCH_GET_GS 0x1004

#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20

/* A user range is acceptable if it lies in the lower half. Pages that are
   not mapped fault in the kernel for now; copy-in/out with fault recovery
   comes with the scheduler. */
static int user_range_ok(uint64_t va, uint64_t n)
{
    return va < USER_TOP && n <= USER_TOP - va;
}

static long sys_write(int fd, uint64_t buf, uint64_t n)
{
    if (fd != 1 && fd != 2)
        return -EBADF;
    if (!user_range_ok(buf, n))
        return -EFAULT;
    const char *s = (const char *)buf;
    for (uint64_t i = 0; i < n; i++)
        console_putc(s[i]);
    return (long)n;
}

struct iovec {
    uint64_t base, len;
};

static long sys_writev(int fd, uint64_t iov, int count)
{
    if (count < 0 || !user_range_ok(iov, (uint64_t)count * sizeof(struct iovec)))
        return -EINVAL;
    const struct iovec *v = (const struct iovec *)iov;
    long total = 0;
    for (int i = 0; i < count; i++) {
        long r = sys_write(fd, v[i].base, v[i].len);
        if (r < 0)
            return r;
        total += r;
    }
    return total;
}

static long map_user(uint64_t lo, uint64_t hi)
{
    for (uint64_t va = lo; va < hi; va += PAGE_SIZE) {
        if (vm_lookup(current->pml4, va))
            continue;
        uint64_t pa = frame_alloc();
        if (!pa || vm_map(current->pml4, va, pa, PTE_U | PTE_W) < 0)
            return -ENOMEM;
    }
    return 0;
}

static long sys_brk(uint64_t addr)
{
    struct proc *p = current;
    if (addr < p->brk_start || addr >= p->mmap_next)
        return (long)p->brk;
    if (map_user(PAGE_ROUND_UP(p->brk), PAGE_ROUND_UP(addr)) < 0)
        return (long)p->brk;
    p->brk = addr;
    return (long)addr;
}

static long sys_mmap(uint64_t addr, uint64_t len, int prot, int flags, int fd, uint64_t off)
{
    (void)prot; (void)off;
    if (!(flags & MAP_ANONYMOUS) || fd != -1)
        return -ENOSYS;                 /* no files yet */
    if (len == 0)
        return -EINVAL;
    len = PAGE_ROUND_UP(len);
    uint64_t va;
    if (flags & MAP_FIXED) {
        if ((addr & (PAGE_SIZE - 1)) || !user_range_ok(addr, len))
            return -EINVAL;
        va = addr;
    } else {
        va = current->mmap_next - len;
        current->mmap_next = va;
    }
    long r = map_user(va, va + len);
    return r < 0 ? r : (long)va;
}

struct rlimit {
    uint64_t cur, max;
};

static long sys_getrlimit(int resource, uint64_t out)
{
    if (!user_range_ok(out, sizeof(struct rlimit)))
        return -EFAULT;
    struct rlimit *r = (struct rlimit *)out;
    r->cur = r->max = ~0UL;             /* RLIM_INFINITY */
    if (resource == 3)                  /* RLIMIT_STACK */
        r->cur = USER_STACK_SIZE;
    return 0;
}

static long sys_arch_prctl(int code, uint64_t addr)
{
    switch (code) {
    case ARCH_SET_FS: wrmsr(MSR_FS_BASE, addr); return 0;
    case ARCH_SET_GS: wrmsr(MSR_GS_BASE, addr); return 0;
    case ARCH_GET_FS:
        if (!user_range_ok(addr, 8)) return -EFAULT;
        *(uint64_t *)addr = rdmsr(MSR_FS_BASE);
        return 0;
    case ARCH_GET_GS:
        if (!user_range_ok(addr, 8)) return -EFAULT;
        *(uint64_t *)addr = rdmsr(MSR_GS_BASE);
        return 0;
    }
    return -EINVAL;
}

long syscall_dispatch(struct trapframe *tf)
{
    uint64_t a0 = tf->rdi, a1 = tf->rsi, a2 = tf->rdx, a3 = tf->r10, a4 = tf->r8, a5 = tf->r9;

    switch (tf->rax) {
    case SYS_read:           return a0 == 0 ? 0 : -EBADF;    /* no input yet: EOF */
    case SYS_write:          return sys_write((int)a0, a1, a2);
    case SYS_writev:         return sys_writev((int)a0, a1, (int)a2);
    case SYS_brk:            return sys_brk(a0);
    case SYS_mmap:           return sys_mmap(a0, a1, (int)a2, (int)a3, (int)a4, a5);
    case SYS_munmap:         return 0;  /* memory is not returned yet */
    case SYS_ioctl:          return -ENOTTY;
    case SYS_getrlimit:      return sys_getrlimit((int)a0, a1);
    case SYS_prlimit64:      return a2 ? -EPERM : (a3 ? sys_getrlimit((int)a1, a3) : 0);
    case SYS_arch_prctl:     return sys_arch_prctl((int)a0, a1);
    case SYS_rt_sigaction:
    case SYS_rt_sigprocmask:
    case SYS_sigaltstack:    return 0;  /* no signals yet: accept and ignore */
    case SYS_getpid:
    case SYS_gettid:         return current->pid;
    case SYS_getppid:        return 0;
    case SYS_getuid:
    case SYS_getgid:
    case SYS_geteuid:
    case SYS_getegid:        return 0;
    case SYS_exit:
    case SYS_exit_group:     proc_exit((int)a0);
    }
    kprintf("gibux: unsupported syscall %lu (%#lx, %#lx, %#lx)\n", tf->rax, a0, a1, a2);
    return -ENOSYS;
}
