/* Rainyday: address space layout randomization. Each run of a program has
   its stack, mmap area and heap somewhere else (and, built as a
   position-independent program, its code); personality(ADDR_NO_RANDOMIZE)
   and, as root, /proc/sys/kernel/randomize_va_space 0 keep them fixed. The
   stack is where /proc/self/maps says. Prints "aslrtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/personality.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("aslrtest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

struct layout {
    unsigned long stack, heap, map, code;
};

/* run this program again ("show"), with the given personality */
static struct layout run(unsigned long pers)
{
    struct layout l = { 0, 0, 0, 0 };
    int pfd[2];
    if (pipe(pfd) < 0)
        exit(1);
    pid_t pid = fork();
    if (pid == 0) {
        dup2(pfd[1], 1);
        if (pers != ~0UL)
            personality(pers);
        execl("/proc/self/exe", "aslrtest", "show", (char *)0);
        _exit(127);
    }
    close(pfd[1]);
    char buf[256];
    int n = (int)read(pfd[0], buf, sizeof buf - 1);
    buf[n > 0 ? n : 0] = 0;
    close(pfd[0]);
    waitpid(pid, 0, 0);
    sscanf(buf, "%lx %lx %lx %lx", &l.stack, &l.heap, &l.map, &l.code);
    return l;
}

static int same(struct layout a, struct layout b)
{
    return a.stack == b.stack && a.heap == b.heap && a.map == b.map && a.code == b.code;
}

/* the [stack] line of /proc/self/maps holds addr */
static int in_stack_line(unsigned long addr)
{
    FILE *f = fopen("/proc/self/maps", "r");
    char line[256];
    int ok = 0;
    while (f && fgets(line, sizeof line, f)) {
        unsigned long lo, hi;
        if (strstr(line, "[stack]") && sscanf(line, "%lx-%lx", &lo, &hi) == 2)
            ok = addr >= lo && addr < hi;
    }
    if (f)
        fclose(f);
    return ok;
}

/* where the heap begins ([heap] in maps). Not sbrk(0), its end: glibc on
   aarch64 rounds that up to 2 MiB before main, which leaves 16 places of
   8192, and three runs alike once in some 250 (seen: 1 in 50, 2 in 1500) */
static unsigned long heap_start(void)
{
    FILE *f = fopen("/proc/self/maps", "r");    /* (its buffer: malloc's, so there is a heap) */
    char line[256];
    unsigned long at = 0;
    while (f && fgets(line, sizeof line, f))
        if (!at && strstr(line, "[heap]"))
            sscanf(line, "%lx-", &at);
    if (f)
        fclose(f);
    return at ? at : (unsigned long)sbrk(0);
}

static int set_va_space(const char *v)
{
    int fd = open("/proc/sys/kernel/randomize_va_space", O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, v, strlen(v)) == (ssize_t)strlen(v) ? 0 : -1;
    close(fd);
    return r;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "show") == 0) {
        int local;
        void *m = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        printf("%lx %lx %lx %lx\n", (unsigned long)&local, heap_start(),
               (unsigned long)m, (unsigned long)(uintptr_t)&main);
        return 0;
    }
    char cur[8] = "";
    int fd = open("/proc/sys/kernel/randomize_va_space", O_RDONLY);
    check("randomize_va_space", fd >= 0 && read(fd, cur, sizeof cur - 1) == 2 && cur[1] == '\n');
    close(fd);
    if (cur[0] == '0') {
        printf("aslrtest: ok (randomization is off)\n");
        return 0;
    }
    int local;
    check("[stack]", in_stack_line((unsigned long)&local));

    /* three runs: not all alike in any part */
    struct layout a = run(~0UL), b = run(~0UL), c = run(~0UL);
    check("ran", a.stack && a.map && a.heap && a.code);
    check("stack moves", !(a.stack == b.stack && b.stack == c.stack));
    check("mmap moves", !(a.map == b.map && b.map == c.map));
    if (cur[0] == '2') {
        check("heap moves", !(a.heap == b.heap && b.heap == c.heap));
        if (a.heap == b.heap && b.heap == c.heap)
            printf("aslrtest: heap %#lx three times; maps %#lx %#lx %#lx, code %#lx %#lx %#lx\n", a.heap, a.map, b.map, c.map,
                   a.code, b.code, c.code);
    }
    if (a.code >= 0x40000000)           /* a position-independent build */
        check("code moves", !(a.code == b.code && b.code == c.code));
    else
        check("fixed code stays", a.code == b.code && b.code == c.code);

    /* ADDR_NO_RANDOMIZE: the same each time */
    struct layout x = run(ADDR_NO_RANDOMIZE), y = run(ADDR_NO_RANDOMIZE);
    check("no randomize", x.stack && same(x, y));

    /* as root: the sysctl */
    if (geteuid() == 0) {
        check("sysctl off", set_va_space("0\n") == 0);
        x = run(~0UL);
        y = run(~0UL);
        check("sysctl 0", x.stack && same(x, y));
        char back[3] = { cur[0], '\n', 0 };
        check("sysctl back", set_va_space(back) == 0);
        x = run(~0UL);
        y = run(~0UL);
        c = run(~0UL);
        check("on again", !(x.stack == y.stack && y.stack == c.stack));
    }

    if (!bad)
        printf("aslrtest: ok\n");
    return bad;
}
