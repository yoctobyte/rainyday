/* cowwritetest: the kernel's own writes for a program respect copy on
   write (ticket 0109: under UEFI CR0.WP was left off, so a read(2) into a
   page a child shared with its parent wrote the parent's page, and into a
   page read first wrote everyone's zero page): read(2), pread(2) and
   recv(2) into pages shared after fork, from both sides, and into pages
   read before written */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static char page[3][4096] __attribute__((aligned(4096)));
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("cowwritetest: FAIL "); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    for (int i = 0; i < 3; i++)
        memset(page[i], 'A' + i, sizeof page[i]);
    int p[2], s[2];
    if (pipe(p) || socketpair(AF_UNIX, SOCK_STREAM, 0, s))
        return 1;
    char path[] = "/tmp/cowwriteXXXXXX";
    int f = mkstemp(path);
    if (f < 0 || write(f, "FFFFFFFF", 8) != 8)
        return 1;
    pid_t c = fork();
    if (c == 0) {
        int ok = write(p[1], "pppppppp", 8) == 8 && read(p[0], page[0], 8) == 8 &&
                 pread(f, page[1], 8, 0) == 8 &&
                 send(s[1], "ssssssss", 8, 0) == 8 && recv(s[0], page[2], 8, 0) == 8 &&
                 page[0][0] == 'p' && page[1][0] == 'F' && page[2][0] == 's';
        _exit(ok ? 0 : 1);
    }
    int st;
    waitpid(c, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "the child's reads into its pages");
    CHECK(page[0][0] == 'A' && page[1][0] == 'B' && page[2][0] == 'C',
          "the parent's pages unchanged by the child's reads (%c %c %c)", page[0][0], page[1][0], page[2][0]);
    /* the other way: the parent reads into shared pages, the child's stay */
    int q[2];
    if (pipe(q))
        return 1;
    c = fork();
    if (c == 0) {
        char x;
        (void)!read(q[0], &x, 1);       /* (the parent has read by now) */
        _exit(page[0][0] == 'A' ? 0 : 1);
    }
    CHECK(write(p[1], "PPPPPPPP", 8) == 8 && read(p[0], page[0], 8) == 8 && page[0][0] == 'P', "the parent's read");
    (void)!write(q[1], "x", 1);
    waitpid(c, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "the child's page unchanged by the parent's read");
    /* pages read before written (the zero page), then read(2) into */
    unsigned char *z = mmap(0, 4 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    volatile unsigned long sum = 0;
    for (int i = 0; i < 4; i++)
        sum += z[i * 4096];
    for (int i = 0; i < 4; i++) {
        char b[8];
        memset(b, '0' + i, 8);
        if (write(p[1], b, 8) != 8 || read(p[0], z + i * 4096, 8) != 8)
            CHECK(0, "pipe");
    }
    int own = 1;
    for (int i = 0; i < 4; i++)
        own &= z[i * 4096] == '0' + i;
    unsigned char *y = mmap(0, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(own, "read(2) into read-first pages: each its own");
    CHECK(y[0] == 0 && y[4095] == 0, "fresh memory still reads zero");
    unlink(path);
    if (fails)
        return 1;
    printf("cowwritetest: ok\n");
    return 0;
}
