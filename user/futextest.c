/* Rainyday: futexes. Waits and wakes, bitsets, timeouts; shared futexes
   between processes, also through two different mappings of one memfd;
   WAKE_OP; requeue; priority-inheritance mutexes (contended, trylock, a
   dead owner of a robust one); the PI calls' errors; futex_waitv and the
   futex2 calls. Prints "futextest: ok". */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef SYS_futex_waitv
#define SYS_futex_waitv 449
#endif
#define SYS_futex_wake2 454
#define SYS_futex_wait2 455
#define SYS_futex_requeue2 456
#ifndef FUTEX2_SIZE_U32
#define FUTEX2_SIZE_U32 0x02
#define FUTEX2_PRIVATE 128
struct futex_waitv { uint64_t val, uaddr; uint32_t flags, __reserved; };
#endif

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("futextest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static long fx(void *u, int op, uint32_t val, void *ts, void *u2, uint32_t v3)
{
    return syscall(SYS_futex, u, op, val, ts, u2, v3);
}

static uint32_t f1, f2;
static volatile int done;

static void *waiter(void *arg)
{
    uint32_t *f = arg;
    long r = fx(f, FUTEX_WAIT_PRIVATE, 0, 0, 0, 0);
    __atomic_add_fetch(&done, 1, __ATOMIC_SEQ_CST);
    return (void *)r;
}

/* all asleep: this process's other threads, or a child; a busy host may
   take them long (without /proc: a while) */
static int asleep(const char *stat)
{
    char b[300];
    int fd = open(stat, O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, b, sizeof b - 1) : -1;
    if (fd >= 0)
        close(fd);
    b[n > 0 ? n : 0] = 0;
    char *e = strrchr(b, ')');
    return !e || e[2] == 'S';           /* (gone: nothing to wait for) */
}

static void wait_asleep(pid_t child)
{
    usleep(50000);
    if (access("/proc/self/task", F_OK) < 0)
        usleep(300000);
    for (int i = 0, in_row = 0; i < 1000 && in_row < 2; i++) {
        char f[64];
        int all = 1;
        snprintf(f, sizeof f, "/proc/%d/stat", (int)child);
        if (child)
            all = asleep(f);
        DIR *d = child ? 0 : opendir("/proc/self/task");
        for (struct dirent *t; d && (t = readdir(d)); )
            if (t->d_name[0] != '.' && atoi(t->d_name) != (int)gettid()) {
                snprintf(f, sizeof f, "/proc/self/task/%.20s/stat", t->d_name);
                all &= asleep(f);
            }
        if (d)
            closedir(d);
        in_row = all ? in_row + 1 : 0;
        usleep(5000);
    }
}

static void wait_sleepers(void)
{
    wait_asleep(0);
}

static pthread_mutex_t pim;
static long counter;

static void *pi_worker(void *arg)
{
    (void)arg;
    for (int i = 0; i < 2000; i++) {
        pthread_mutex_lock(&pim);
        long c = counter;
        if (i % 100 == 0)
            sched_yield();
        counter = c + 1;
        pthread_mutex_unlock(&pim);
    }
    return 0;
}

static pthread_mutex_t *rpim;

static void *die_holding(void *arg)
{
    (void)arg;
    pthread_mutex_lock(rpim);
    return 0;
}

/* the calls newer than 64-bit time take its struct timespec everywhere */
static const void *wide(const struct timespec *t)
{
    static int64_t w[2];
    w[0] = t->tv_sec, w[1] = t->tv_nsec;
    return w;
}

static struct futex_waitv wv[2];
static volatile long waitv_r = -99;

static void *waitv_thread(void *arg)
{
    (void)arg;
    waitv_r = syscall(SYS_futex_waitv, wv, 2, 0, 0, CLOCK_MONOTONIC);
    return 0;
}

/* n of them on their way out, and a moment for one too many; on a busy
   host the first alone may take long */
static void woke(int n)
{
    for (int i = 0; i < 500 && __atomic_load_n(&done, __ATOMIC_ACQUIRE) < n; i++)
        usleep(10000);
    usleep(10000);
}

int main(void)
{
    /* the basics */
    f1 = 1;
    check("eagain", fx(&f1, FUTEX_WAIT_PRIVATE, 0, 0, 0, 0) == -1 && errno == EAGAIN);
    struct timespec rel = { 0, 20000000 };
    check("timeout", fx(&f1, FUTEX_WAIT_PRIVATE, 1, &rel, 0, 0) == -1 && errno == ETIMEDOUT);
    check("wake none", fx(&f1, FUTEX_WAKE_PRIVATE, 1, 0, 0, 0) == 0);
    check("bitset 0", fx(&f1, FUTEX_WAIT_BITSET_PRIVATE, 1, 0, 0, 0) == -1 && errno == EINVAL);
    struct timespec abs;
    clock_gettime(CLOCK_MONOTONIC, &abs);
    abs.tv_nsec += 20000000;
    if (abs.tv_nsec >= 1000000000)
        abs.tv_sec++, abs.tv_nsec -= 1000000000;
    check("abs timeout", fx(&f1, FUTEX_WAIT_BITSET_PRIVATE, 1, &abs, 0, ~0u) == -1 && errno == ETIMEDOUT);

    /* two waiters, woken one by one */
    f1 = 0;
    pthread_t a, b;
    pthread_create(&a, 0, waiter, &f1);
    pthread_create(&b, 0, waiter, &f1);
    wait_sleepers();
    check("wake one", fx(&f1, FUTEX_WAKE_PRIVATE, 1, 0, 0, 0) == 1);
    woke(1);
    check("one woke", done == 1);
    check("wake rest", fx(&f1, FUTEX_WAKE_PRIVATE, 10, 0, 0, 0) == 1);
    pthread_join(a, 0);
    pthread_join(b, 0);

    /* requeue: one woken, one moved to f2, then woken there */
    done = 0;
    f1 = 0, f2 = 0;
    pthread_create(&a, 0, waiter, &f1);
    pthread_create(&b, 0, waiter, &f1);
    wait_sleepers();
    check("cmp_requeue eagain", fx(&f1, FUTEX_CMP_REQUEUE_PRIVATE, 1, (void *)1L, &f2, 7) == -1 &&
                                errno == EAGAIN);
    check("cmp_requeue", fx(&f1, FUTEX_CMP_REQUEUE_PRIVATE, 1, (void *)1L, &f2, 0) == 2);
    woke(1);
    check("one of them woke", done == 1);
    long on1 = fx(&f1, FUTEX_WAKE_PRIVATE, 1, 0, 0, 0), on2 = fx(&f2, FUTEX_WAKE_PRIVATE, 1, 0, 0, 0);
    check("requeued", on1 == 0 && on2 == 1);
    pthread_join(a, 0);
    pthread_join(b, 0);

    /* requeue onto the same futex (glibc's broadcast passes INT_MAX): each
       waiter counted once and left where it is, the call returns (it once
       went round its own list for ever, the big lock held) */
    done = 0;
    f1 = 0;
    pthread_create(&a, 0, waiter, &f1);
    pthread_create(&b, 0, waiter, &f1);
    wait_sleepers();
    check("requeue onto itself: both counted once", fx(&f1, FUTEX_CMP_REQUEUE_PRIVATE, 0, (void *)(long)0x7fffffff, &f1, 0) == 2);
    check("requeue onto itself: still waiting there", done == 0 && fx(&f1, FUTEX_WAKE_PRIVATE, 2, 0, 0, 0) == 2);
    pthread_join(a, 0);
    pthread_join(b, 0);
    check("shared requeue onto itself", fx(&f1, FUTEX_CMP_REQUEUE, 0, (void *)(long)0x7fffffff, &f1, 0) == 0);

    /* WAKE_OP: *f2 = 5 (it was 0, so == 0 holds): both woken */
    done = 0;
    f1 = 0, f2 = 0;
    pthread_create(&a, 0, waiter, &f1);
    pthread_create(&b, 0, waiter, &f2);
    wait_sleepers();
    uint32_t op = FUTEX_OP(FUTEX_OP_SET, 5, FUTEX_OP_CMP_EQ, 0);
    check("wake_op", fx(&f1, FUTEX_WAKE_OP_PRIVATE, 1, (void *)1L, &f2, op) == 2 && f2 == 5);
    pthread_join(a, 0);
    pthread_join(b, 0);

    /* shared: across processes, and across two mappings of one memfd */
    int mfd = memfd_create("fx", 0);
    check("memfd", mfd >= 0 && ftruncate(mfd, 4096) == 0);
    uint32_t *m1 = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
    *m1 = 0;
    pid_t pid = fork();
    if (pid == 0) {
        struct timespec lim = { 20, 0 };
        long r = fx(m1, FUTEX_WAIT, 0, &lim, 0, 0);
        _exit(r == 0 ? 0 : 1);
    }
    wait_asleep(pid);
    uint32_t *m2 = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
    check("second mapping", m2 != MAP_FAILED && m2 != m1);
    *m2 = 1;
    check("shared wake", fx(m2, FUTEX_WAKE, 1, 0, 0, 0) == 1);
    int st;
    check("shared waiter", waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    check("private misses", fx(m2, FUTEX_WAKE_PRIVATE, 1, 0, 0, 0) == 0);

    /* priority inheritance */
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
    pthread_mutexattr_setprotocol(&ma, PTHREAD_PRIO_INHERIT);
    pthread_mutex_init(&pim, &ma);
    pthread_t w[4];
    for (int i = 0; i < 4; i++)
        pthread_create(&w[i], 0, pi_worker, 0);
    for (int i = 0; i < 4; i++)
        pthread_join(w[i], 0);
    check("pi counter", counter == 8000);
    pthread_mutex_lock(&pim);
    pthread_create(&a, 0, (void *(*)(void *))pthread_mutex_trylock, &pim);
    void *tr;
    pthread_join(a, &tr);
    check("pi trylock busy", (long)tr == EBUSY);
    pthread_mutex_unlock(&pim);

    rpim = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    pthread_mutexattr_setrobust(&ma, PTHREAD_MUTEX_ROBUST);
    pthread_mutexattr_setpshared(&ma, PTHREAD_PROCESS_SHARED);
    pthread_mutex_init(rpim, &ma);
    pthread_create(&a, 0, die_holding, 0);
    pthread_join(a, 0);
    int r = pthread_mutex_lock(rpim);
    check("pi owner died", r == EOWNERDEAD);
    if (r == EOWNERDEAD) {
        pthread_mutex_consistent(rpim);
        pthread_mutex_unlock(rpim);
    }
    pid = fork();
    if (pid == 0) {
        pthread_mutex_lock(rpim);
        usleep(100000);                 /* the parent blocks on it, then we die */
        _exit(0);
    }
    usleep(30000);
    r = pthread_mutex_lock(rpim);
    check("pi owner died, waiting", r == EOWNERDEAD);
    waitpid(pid, 0, 0);
    if (r == EOWNERDEAD) {
        pthread_mutex_consistent(rpim);
        pthread_mutex_unlock(rpim);
    }

    /* the PI calls' errors */
    uint32_t pw = 0;
    check("lock_pi free", fx(&pw, FUTEX_LOCK_PI_PRIVATE, 0, 0, 0, 0) == 0 &&
                          (pw & FUTEX_TID_MASK) == (uint32_t)gettid());
    check("lock_pi again", fx(&pw, FUTEX_LOCK_PI_PRIVATE, 0, 0, 0, 0) == -1 && errno == EDEADLK);
    check("trylock_pi own", fx(&pw, FUTEX_TRYLOCK_PI_PRIVATE, 0, 0, 0, 0) == -1 && errno == EDEADLK);
    check("unlock_pi", fx(&pw, FUTEX_UNLOCK_PI_PRIVATE, 0, 0, 0, 0) == 0 && pw == 0);
    check("unlock_pi not owner", fx(&pw, FUTEX_UNLOCK_PI_PRIVATE, 0, 0, 0, 0) == -1 && errno == EPERM);
    pw = 0x3FFFFFF0;                    /* nobody */
    check("lock_pi dead owner", fx(&pw, FUTEX_LOCK_PI_PRIVATE, 0, 0, 0, 0) == -1 && errno == ESRCH);

    /* futex_waitv */
    f1 = 0, f2 = 0;
    wv[0] = (struct futex_waitv){ 0, (uintptr_t)&f1, FUTEX2_SIZE_U32 | FUTEX2_PRIVATE, 0 };
    wv[1] = (struct futex_waitv){ 0, (uintptr_t)&f2, FUTEX2_SIZE_U32 | FUTEX2_PRIVATE, 0 };
    pthread_create(&a, 0, waitv_thread, 0);
    wait_sleepers();
    check("waitv wake", fx(&f2, FUTEX_WAKE_PRIVATE, 1, 0, 0, 0) == 1);
    pthread_join(a, 0);
    check("waitv index", waitv_r == 1);
    f1 = 3;
    check("waitv eagain", syscall(SYS_futex_waitv, wv, 2, 0, 0, CLOCK_MONOTONIC) == -1 && errno == EAGAIN);
    f1 = 0;
    wv[0].flags = 3;                    /* 64-bit: not supported */
    check("waitv size", syscall(SYS_futex_waitv, wv, 2, 0, 0, CLOCK_MONOTONIC) == -1 && errno == EINVAL);
    wv[0].flags = FUTEX2_SIZE_U32 | FUTEX2_PRIVATE;
    check("waitv none", syscall(SYS_futex_waitv, wv, 0, 0, 0, CLOCK_MONOTONIC) == -1 && errno == EINVAL);
    clock_gettime(CLOCK_MONOTONIC, &abs);
    abs.tv_nsec += 20000000;
    if (abs.tv_nsec >= 1000000000)
        abs.tv_sec++, abs.tv_nsec -= 1000000000;
    check("waitv timeout", syscall(SYS_futex_waitv, wv, 2, 0, wide(&abs), CLOCK_MONOTONIC) == -1 &&
                           errno == ETIMEDOUT);
    check("waitv bad clock", syscall(SYS_futex_waitv, wv, 2, 0, wide(&abs), CLOCK_PROCESS_CPUTIME_ID) == -1 &&
                             errno == EINVAL);

    /* futex2: wake, wait, requeue */
    clock_gettime(CLOCK_MONOTONIC, &abs);
    abs.tv_nsec += 20000000;
    if (abs.tv_nsec >= 1000000000)
        abs.tv_sec++, abs.tv_nsec -= 1000000000;
    check("futex2 wait", syscall(SYS_futex_wait2, &f1, 0, 0xFFFFFFFFUL, FUTEX2_SIZE_U32 | FUTEX2_PRIVATE, wide(&abs),
                                 CLOCK_MONOTONIC) == -1 && errno == ETIMEDOUT);
    check("futex2 wake", syscall(SYS_futex_wake2, &f1, 0xFFFFFFFFUL, 1, FUTEX2_SIZE_U32 | FUTEX2_PRIVATE) == 0);
    check("futex2 bad", syscall(SYS_futex_wake2, &f1, 0xFFFFFFFFUL, 1, 0) == -1 && errno == EINVAL);
    done = 0;
    pthread_create(&a, 0, waiter, &f1);
    wait_sleepers();
    struct futex_waitv rq[2] = { { 0, (uintptr_t)&f1, FUTEX2_SIZE_U32 | FUTEX2_PRIVATE, 0 },
                                 { 0, (uintptr_t)&f2, FUTEX2_SIZE_U32 | FUTEX2_PRIVATE, 0 } };
    check("futex2 requeue", syscall(SYS_futex_requeue2, rq, 0, 0, 1) == 1);
    check("futex2 requeued", syscall(SYS_futex_wake2, &f2, 0xFFFFFFFFUL, 1, FUTEX2_SIZE_U32 | FUTEX2_PRIVATE) == 1);
    pthread_join(a, 0);

    if (!bad)
        printf("futextest: ok\n");
    return bad;
}
