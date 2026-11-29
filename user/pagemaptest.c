/* /proc/self/pagemap's frame numbers judged at the open, as Linux's
   pagemap_open (ticket 0064): a driver with no IOMMU opens it as root,
   gives root up (drmhost as drv-gpu), and must still find its new
   buffers' addresses through that descriptor; a fresh open after the
   drop shows none (or is refused: its /proc entries are root's once it is
   not dumpable). Prints "pagemaptest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

#define FAIL(...) do { printf("pagemaptest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", errno); return 1; } while (0)

static uint64_t entry(int fd, void *va)
{
    uint64_t e = 0;
    if (pread(fd, &e, 8, (off_t)((uintptr_t)va / 4096 * 8)) != 8)
        return ~0ULL;
    return e;
}

int main(void)
{
    if (getuid() != 0) {
        printf("pagemaptest: skipped (not root)\n");
        return 0;
    }
    int early = open("/proc/self/pagemap", O_RDONLY);
    if (early < 0)
        FAIL("open as root");
    char *a = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    a[0] = 1;
    uint64_t e = entry(early, a);
    if (!(e >> 63) || !(e & ((1ULL << 55) - 1)))
        FAIL("root sees no frame (%#llx)", (unsigned long long)e);
    if (setresgid(1000, 1000, 1000) < 0 || setresuid(1000, 1000, 1000) < 0)
        FAIL("setresuid");
    char *b = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    b[0] = 1;                           /* (a buffer made after the drop) */
    e = entry(early, b);
    if (!(e >> 63) || !(e & ((1ULL << 55) - 1)))
        FAIL("the early descriptor shows no frame after the drop (%#llx)", (unsigned long long)e);
    int late = open("/proc/self/pagemap", O_RDONLY);
    if (late >= 0) {
        e = entry(late, b);
        if (!(e >> 63) || (e & ((1ULL << 55) - 1)))
            FAIL("a fresh open by the unprivileged user shows a frame (%#llx)", (unsigned long long)e);
    } else if (errno != EACCES)
        FAIL("a fresh open: not EACCES");
    printf("pagemaptest: ok (the opener's right kept; a fresh open %s)\n", late >= 0 ? "shows no frames" : "refused");
    return 0;
}
