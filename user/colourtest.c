/* Rainyday: a page mapped at addresses that a virtually indexed cache keeps
   in different places (kernel/mm.h's colours; MIPS, or with cachecolours=8
   on the command line there): what one mapping writes the others see, a
   mapping that cannot be so is refused or a copy, and the kernel has never
   said that it mapped a frame at an address of another colour. Emulated
   caches do not differ, so there the last is the test. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/klog.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define PG 4096
#define N 16
static int fails, refused, shared;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); fails++; } } while (0)

static int fill_is(const volatile uint8_t *p, uint8_t v)
{
    for (int i = 0; i < PG; i += 31)
        if (p[i] != v)
            return 0;
    return 1;
}

int main(void)
{
    int fd = memfd_create("colours", 0);
    static uint8_t page[PG];
    for (int i = 0; i < N; i++) {
        memset(page, i + 1, PG);
        CHECK(pwrite(fd, page, PG, i * PG) == PG, "pwrite");
    }
    uint8_t *room = mmap(0, 64 * PG, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint8_t *all = mmap(0, N * PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(room != MAP_FAILED && all != MAP_FAILED, "mmap");

    for (int i = 0; i < N; i++) {
        /* where the kernel likes, hinted or not: always, and the same memory */
        uint8_t *p = mmap(i & 1 ? room - (i + 70) * PG : 0, PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, i * PG);
        CHECK(p != MAP_FAILED, "page %d: %s", i, strerror(errno));
        if (p == MAP_FAILED)
            continue;
        CHECK(fill_is(p, i + 1), "page %d", i);
        memset(p, 0x40 + i, PG);
        CHECK(fill_is(all + i * PG, 0x40 + i), "page %d: the other mapping", i);
        CHECK(pread(fd, page, PG, i * PG) == PG && fill_is(page, 0x40 + i), "page %d: read()", i);
        memset(page, i + 1, PG);
        CHECK(pwrite(fd, page, PG, i * PG) == PG && fill_is(p, i + 1), "page %d: after write()", i);
        munmap(p, PG);

        /* the file's page 3 at each of 16 addresses in a row: private, a view or a copy */
        uint8_t *at = room + i * PG;
        p = mmap(at, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED, fd, 3 * PG);
        CHECK(p == at && fill_is(p, 4), "private at %d", i);
        p[5] = 99;
        CHECK(p[5] == 99 && all[3 * PG + 5] == 4, "private at %d, written", i);
        /* shared: one memory, or not at all */
        p = mmap(at, PG, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 3 * PG);
        if (p == MAP_FAILED) {
            CHECK(errno == EINVAL, "shared at %d: %s", i, strerror(errno));
            refused++;
        } else {
            shared++;
            p[7] = i + 100;
            CHECK(all[3 * PG + 7] == i + 100, "shared at %d", i);
            all[3 * PG + 7] = 4;
            CHECK(p[7] == 4, "shared at %d, back", i);
        }
        mmap(at, PG, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);

        /* shared with a child, at each address */
        p = mmap(at, 2 * PG, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        CHECK(p == at && fill_is(p, 0) && fill_is(p + PG, 0), "shared anonymous at %d", i);
        pid_t c = fork();
        if (c == 0) {
            memset(p, 7, 2 * PG);
            _exit(0);
        }
        waitpid(c, 0, 0);
        CHECK(fill_is(p, 7) && fill_is(p + PG, 7), "the child's writes at %d", i);
        munmap(p, 2 * PG);

        /* (the room whole again: what the kernel places lies outside it) */
        mmap(room, 64 * PG, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);

        /* moved: a page written, one only read, one never touched */
        p = mmap(0, 3 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        memset(p, i + 1, PG);
        CHECK(p[PG] == 0, "zeros");
        uint8_t *q = mremap(p, 3 * PG, 3 * PG, MREMAP_MAYMOVE | MREMAP_FIXED, room + (32 + i) * PG);
        CHECK(q == room + (32 + i) * PG, "mremap to %d: %s", i, strerror(errno));
        if (q == MAP_FAILED)
            continue;
        CHECK(fill_is(q, i + 1) && fill_is(q + PG, 0) && fill_is(q + 2 * PG, 0), "moved to %d", i);
        memset(q + PG, 8, 2 * PG);
        CHECK(fill_is(q, i + 1) && fill_is(q + PG, 8) && fill_is(q + 2 * PG, 8), "moved to %d, written", i);
        q = mremap(q, 3 * PG, 40 * PG, MREMAP_MAYMOVE);
        CHECK(q != MAP_FAILED && fill_is(q, i + 1) && fill_is(q + 2 * PG, 8) && fill_is(q + 39 * PG, 0), "grown from %d", i);
        munmap(q, 40 * PG);
        /* a shared one grown elsewhere is still the file's */
        p = mmap(0, PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (i % 8) * PG);
        q = mremap(p, PG, 8 * PG, MREMAP_MAYMOVE);
        CHECK(q != MAP_FAILED, "a shared one grown: %s", strerror(errno));
        if (q != MAP_FAILED) {
            q[2 * PG + 9] = 77;
            CHECK(all[(i % 8 + 2) * PG + 9] == 77, "a shared one grown, page %d", i);
            all[(i % 8 + 2) * PG + 9] = i % 8 + 3;
            munmap(q, 8 * PG);
        }
    }
    CHECK(shared >= N / 8, "no fixed shared mapping");

    static char log[1 << 18];
    int n = klogctl(3, log, sizeof log - 1);
    CHECK(n > 0, "the kernel's log: %s", strerror(errno));
    log[n > 0 ? n : 0] = 0;
    char *bad = strstr(log, "of another colour");
    CHECK(!bad, "the kernel: %.60s", bad ? bad : "");
    printf("fixed shared mappings: %d had, %d refused\n", shared, refused);
    puts(fails ? "colourtest: FAIL" : "colourtest: ok");
    return fails != 0;
}
