/* pxx -O2 vs gcc -O2: reduced from the Rainyday kernel's syscall path
   (fd_get, acct_kernel, syscall_run). Each case is a noinline function
   called N times; time per call printed. */
#include <stdio.h>
#include <stdint.h>
#include <time.h>

#define NOINLINE __attribute__((noinline))
#define N 200000000L

struct file { long pad; int flags; };
struct proc { uint64_t stime, since; };
struct cpu { uint64_t a, b, sys_ns, c, d; };
struct cpu cpus[4];
static struct file files[2] = { { 0, 0 }, { 0, 0x200000 } };
volatile long sink;

unsigned long tick_src(void);          /* case 1: another object's function */

/* case 2/3: locals and a boolean (fd_get): f && (f->flags & O_PATH) ? 0 : f */
NOINLINE struct file *raw(long fd) { return fd >= 0 && fd < 2 ? &files[fd] : 0; }
NOINLINE struct file *fd_get(long fd)
{
    struct file *f = raw(fd);
    return f && (f->flags & 0x200000) ? 0 : f;
}

/* case 4: a tiny static helper (this_cpu's index) */
static int cpu_index(void) { return (int)(sink & 3); }
NOINLINE void acct(struct proc *p)
{
    uint64_t now = tick_src(), d = now - p->since;
    p->stime += d;
    cpus[cpu_index()].sys_ns += d;
    p->since = now;
}

/* case 5: a call in tail position with 8 arguments (syscall_run) */
NOINLINE long dispatch(long a, long b, long c, long d, long e, long f, long g, long h)
{
    return a + b + c + d + e + f + g + h;
}
NOINLINE long run(long a, long b, long c, long d, long e, long f, long g, long h)
{
    return dispatch(a, b, c, d, e, f, g, h);
}

/* case 6: a loop with locals (pipe_read's ring copy) */
NOINLINE long ring_copy(unsigned char *dst, const unsigned char *ring, unsigned head, unsigned n)
{
    long s = 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned char c = ring[(head + i) & 4095];
        dst[i] = c;
        s += c;
    }
    return s;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

int main(void)
{
    static unsigned char ring[4096], dst[256];
    struct proc p = { 0, 0 };
    double t;
    t = now(); for (long i = 0; i < N; i++) sink += (long)tick_src();
    printf("1 cross-object call      %6.2f ns\n", (now() - t) / N * 1e9);
    t = now(); for (long i = 0; i < N; i++) sink += (long)fd_get(i & 1);
    printf("2 fd_get (locals, bool)  %6.2f ns\n", (now() - t) / N * 1e9);
    t = now(); for (long i = 0; i < N; i++) acct(&p);
    printf("3 acct (helper, call)    %6.2f ns\n", (now() - t) / N * 1e9);
    t = now(); for (long i = 0; i < N; i++) sink += run(i, 1, 2, 3, 4, 5, 6, 7);
    printf("4 tail call, 8 args      %6.2f ns\n", (now() - t) / N * 1e9);
    t = now(); for (long i = 0; i < N / 100; i++) sink += ring_copy(dst, ring, (unsigned)i, 80);
    printf("5 ring copy, 80 bytes    %6.2f ns\n", (now() - t) / (N / 100) * 1e9);
    return 0;
}
