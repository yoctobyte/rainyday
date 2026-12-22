/* Rainyday: mincore over a large region that is mapped but never touched
   (ticket 0059). It used to look up every page under the big lock: 256
   GiB is 67 million lookups, seconds in which no other process ran. Now
   empty page tables are stepped over and the CPU is given up now and
   then. Checks, with a child making system calls and counting them in
   shared memory meanwhile (on another CPU, or this one when given up):
     - the call returns 0 and reports the two pages touched, no others
     - the child's calls went on at a twentieth of their rate before, at
       least (the old kernel: under 1%), however short the call (from 20
       ms: a yield that kept the big lock from the other CPU, ticket 0170,
       left them at 0% for 0.06 s)
   Prints "mincoretest: ok". */
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define BIG (256ULL << 30)

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

int main(void)
{
    volatile uint64_t *counter = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    char *big = mmap(0, BIG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    unsigned char *vec = mmap(0, BIG / 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
                                        /* (shared: no copy-on-write fault in the call after fork) */
    if (counter == MAP_FAILED || big == MAP_FAILED || vec == MAP_FAILED) {
        printf("mincoretest: ok (no room for a 256 GiB mapping: skipped)\n");
        return 0;
    }
    madvise(big, BIG, MADV_NOHUGEPAGE); /* (else page 5 brings its 2 MiB along, if they lie inside: as the address falls) */
    big[4096 * 5] = 1;
    big[BIG - 4096] = 1;
    for (uint64_t i = 0; i < BIG / 4096; i += 1024)
        vec[i] = 0xEE;                  /* (its pages there before the call) */
    pid_t c = fork();
    if (c == 0) {
        for (;;) {
            getppid();                  /* (a system call: it needs the big lock) */
            (*counter)++;
        }
    }
    usleep(100000);
    uint64_t b0 = *counter;
    double s0 = now();
    usleep(200000);                     /* the child's rate with the CPU its own */
    double base = (*counter - b0) / (now() - s0);
    uint64_t before = *counter;
    double t0 = now();
    int r = mincore(big, BIG, vec);
    double took = now() - t0;
    uint64_t after = *counter;
    kill(c, SIGKILL);
    waitpid(c, 0, 0);
    int bad = 0;
    if (r != 0) {
        printf("mincoretest: FAIL mincore returned %d\n", r);
        return 1;
    }
    uint64_t ones = 0;
    for (uint64_t i = 0; i < BIG / 4096; i++)
        ones += vec[i] & 1;
    if (!(vec[5] & 1) || !(vec[BIG / 4096 - 1] & 1) || ones != 2) {
        printf("mincoretest: FAIL resident pages: %llu (want 2: 5 and the last)\n", (unsigned long long)ones);
        bad = 1;
    }
    double rate = (after - before) / took;
    if (took >= 0.02 && rate < base / 20) {
        printf("mincoretest: FAIL %.2f s in mincore, other processes' calls at %.0f/s meanwhile (%.0f/s before)\n",
               took, rate, base);
        bad = 1;
    }
    if (!bad)
        printf("mincoretest: ok (%.3f s; others' calls at %.0f%% of their rate)\n", took, 100 * rate / base);
    return bad;
}
