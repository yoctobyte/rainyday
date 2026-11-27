/* Rainyday: /proc/PID/cmdline read from the process's own argv memory, as
   Linux's: as exec gave it; an argument rewritten in place shows; the
   arguments' last NUL overwritten (setproctitle) shows one string running on
   into the environment's space up to its first NUL; a child forked sees its
   parent's change; another process's is readable. Runs on Linux the same. */
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/wait.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("cmdlinetest: FAILED: " __VA_ARGS__); printf("\n"); fflush(stdout); fails++; } } while (0)
extern char **environ;

static int cmdline(const char *path, char *buf, size_t n)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    int k = (int)read(fd, buf, n);
    close(fd);
    return k;
}

int main(int argc, char **argv)
{
    char b[4096];
    if (argc == 1) {                    /* again, with known arguments */
        execl("/proc/self/exe", "cmdlinetest", "alpha", "beta", (char *)0);
        printf("cmdlinetest: FAILED: exec\n");
        return 1;
    }
    int k = cmdline("/proc/self/cmdline", b, sizeof b);
    CHECK(k == 23 && memcmp(b, "cmdlinetest\0alpha\0beta\0", 23) == 0, "as exec gave it: %d bytes", k);
    argv[1][0] = 'A';                   /* in place */
    k = cmdline("/proc/self/cmdline", b, sizeof b);
    CHECK(k == 23 && memcmp(b, "cmdlinetest\0Alpha\0beta\0", 23) == 0, "rewritten in place: %d bytes", k);
    /* setproctitle's way: one string over the whole area, into the environment's */
    char *start = argv[0];
    size_t area = (size_t)(argv[argc - 1] + strlen(argv[argc - 1]) + 1 - start);
    char *env_end = environ[0] ? environ[0] : start + area;
    for (char **e = environ; *e; e++)
        env_end = *e + strlen(*e) + 1;
    const char *title = "dhcpcd: [privileged proxy] eth0 and a title longer than the arguments";
    size_t room = (size_t)(env_end - start);
    CHECK(room > strlen(title) + 1, "no room for the title (%zu)", room);
    memset(start, 0, room);
    strcpy(start, title);
    k = cmdline("/proc/self/cmdline", b, sizeof b);
    CHECK(k == (int)strlen(title) + 1 && strcmp(b, title) == 0, "setproctitle: %d bytes '%.*s'", k, k > 0 ? k : 0, b);
    int pfd[2];
    pipe(pfd);
    pid_t pid = fork();
    if (pid == 0) {
        char c;
        read(pfd[0], &c, 1);            /* (until the parent has looked) */
        _exit(0);
    }
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/cmdline", pid);
    k = cmdline(path, b, sizeof b);
    CHECK(k == (int)strlen(title) + 1 && strcmp(b, title) == 0, "a child's: %d bytes", k);
    write(pfd[1], "x", 1);
    waitpid(pid, 0, 0);
    if (!fails)
        printf("cmdlinetest: ok\n");
    return fails != 0;
}
