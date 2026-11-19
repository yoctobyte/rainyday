/* Rainyday: a bad user pointer is EFAULT, never a kill (ticket 0024).
   The kernel reads and writes user memory only through its copy routines,
   which turn a fault into EFAULT: a buffer that is not mapped, mapped
   read-only (for a result), PROT_NONE, or a kernel address. Each syscall
   family converted so far is called with each kind of bad pointer; the
   process must live and get EFAULT. Prints "efaulttest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static int bad;
static void *ro, *none, *unmapped;
static void *const kernel = (void *)0xffffffff80100000UL;

/* expect r == -1 && errno == EFAULT */
static void want(const char *what, const char *kind, long r)
{
    if (r != -1 || errno != EFAULT) {
        printf("efaulttest: FAIL %s with a %s buffer: %ld (errno %d)\n", what, kind, r, errno);
        bad = 1;
    }
}

/* each kind of bad buffer for a result */
#define OUT(what, call)                                         \
    do {                                                        \
        void *b;                                                \
        b = ro;       want(what, "read-only", (call));          \
        b = none;     want(what, "PROT_NONE", (call));          \
        b = unmapped; want(what, "unmapped", (call));           \
        b = kernel;   want(what, "kernel", (call));             \
    } while (0)

int main(void)
{
    long pg = sysconf(_SC_PAGESIZE);
    ro = mmap(0, pg, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    none = mmap(0, pg, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    unmapped = mmap(0, pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    munmap(unmapped, pg);

    OUT("uname", syscall(SYS_uname, b));
    OUT("clock_gettime", syscall(SYS_clock_gettime, CLOCK_MONOTONIC, b));

    if (bad)
        return 1;
    printf("efaulttest: ok\n");
    return 0;
}
