/* Rainyday: more address spaces than the CPU has numbers for (aarch64: 255
   ASIDs; x86-64's PCIDs, should they come). 400 processes keep their own
   value at one address; each looks, writes and looks again each time a
   token comes round, on whatever CPU, three rounds: a translation left in a
   TLB for another space's number shows as somebody else's value. Then the
   spaces go and 600 new ones come, one after another, at the same address.
   Prints "asidtest: ok". */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define N 400
#define ROUNDS 3
#define PAGES 4

int main(void)
{
    long pg = sysconf(_SC_PAGESIZE);
    volatile unsigned *at = mmap((void *)0x30000000, (size_t)(PAGES * pg), PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    size_t step = (size_t)pg / sizeof *at;
    int first[2], in, bad = 0, st, made = 0;
    if (at == MAP_FAILED || pipe(first) < 0) {
        printf("asidtest: FAIL setting up\n");
        return 1;
    }
    in = first[0];
    for (unsigned i = 0; i < N; i++) {          /* a ring: each reads the one before it */
        int out[2];
        if (pipe(out) < 0)
            break;
        pid_t c = fork();
        if (c == 0) {
            close(out[0]);
            close(first[1]);
            for (unsigned p = 0; p < PAGES; p++)
                at[p * step] = i * 16 + p;
            int wrong = 0;
            char t;
            for (unsigned r = 0; r < ROUNDS; r++) {
                if (read(in, &t, 1) != 1)
                    _exit(2);
                for (unsigned p = 0; p < PAGES; p++) {
                    wrong |= at[p * step] != (i + r * 1000) * 16 + p;
                    at[p * step] = (i + (r + 1) * 1000) * 16 + p;
                    wrong |= at[p * step] != (i + (r + 1) * 1000) * 16 + p;
                }
                if (write(out[1], &t, 1) != 1)
                    _exit(2);
            }
            _exit(wrong);
        }
        close(in);
        close(out[1]);
        in = out[0];
        if (c < 0) {
            printf("asidtest: FAIL fork %u\n", i);
            bad = 1;
            break;
        }
        made++;
    }
    char t = 'x';
    for (int r = 0; r < ROUNDS && !bad; r++)
        if (write(first[1], &t, 1) != 1 || read(in, &t, 1) != 1)
            bad = 1;
    close(first[1]);
    for (int i = 0; i < made; i++)
        if (wait(&st) < 0 || !WIFEXITED(st) || WEXITSTATUS(st))
            bad = 1;
    if (bad || made != N)
        printf("asidtest: FAIL %d processes at once: a value not its own\n", made);
    for (unsigned i = 0; i < 600 && !bad; i++) {
        pid_t c = fork();
        if (c == 0) {
            int zero = at[step] == 0;           /* (the parent never wrote there) */
            at[step] = i + 1;
            _exit(zero && at[step] == i + 1 ? 0 : 1);
        }
        if (waitpid(c, &st, 0) != c || st) {
            printf("asidtest: FAIL process %u after another: a value not its own\n", i);
            bad = 1;
        }
    }
    if (!bad && made == N)
        printf("asidtest: ok\n");
    return bad || made != N;
}
