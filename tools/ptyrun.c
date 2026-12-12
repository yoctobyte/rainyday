/* ptyrun: a program on a pseudo-terminal, as a person at a terminal would run it (ticket 0084: NOT's consoles,
   tested in the VM by tools/rulswtest.sh). Its output, raw (VT sequences and all), into LOG; its input from
   SCRIPT, lines of:
     wait TEXT      till the output has TEXT (since the start; 10 s at most, PTYRUN_WAIT_MS=ms)
     send TEXT      the bytes typed (C escapes: \r \n \t \e \\ \xHH)
     sleep MS
     kill           the program ended (SIGKILL; its status then 137)
     hangup         the terminal closed (its master: the program's side hangs up); then its end waited for
   A terminal's answer to the cursor's question (ESC [6n) is given: row 3, column 1. The terminal is 80x25.
   It ends when the program does (its status), or after TIMEOUT seconds (killed: 124).
     ptyrun LOG SCRIPT TIMEOUT PROGRAM [ARGS...]      cc -O2 -static -o ptyrun tools/ptyrun.c */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static char *seen;                      /* the output so far, for wait */
static size_t nseen;

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static size_t unescape(const char *s, char *o)
{
    size_t n = 0;
    for (; *s && *s != '\n'; s++) {
        if (*s != '\\' || !s[1]) {
            o[n++] = *s;
            continue;
        }
        s++;
        switch (*s) {
        case 'r': o[n++] = '\r'; break;
        case 'n': o[n++] = '\n'; break;
        case 't': o[n++] = '\t'; break;
        case 'e': o[n++] = 0x1B; break;
        case 'x': {
            unsigned v = 0;
            sscanf(s + 1, "%2x", &v);
            o[n++] = (char)v;
            s += 2;
            break;
        }
        default: o[n++] = *s;
        }
    }
    return n;
}

int main(int argc, char **argv)
{
    if (argc < 5)
        return 2;
    FILE *log = fopen(argv[1], "w"), *script = fopen(argv[2], "r");
    long long end = now_ms() + atoi(argv[3]) * 1000LL;
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    if (!log || !script || m < 0 || grantpt(m) || unlockpt(m)) {
        perror("ptyrun");
        return 2;
    }
    char *sn = ptsname(m);
    struct winsize ws = { 25, 80, 0, 0 };
    ioctl(m, TIOCSWINSZ, &ws);
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        int s = open(sn, O_RDWR);
        if (s < 0)
            _exit(126);
        ioctl(s, TIOCSCTTY, 0);
        dup2(s, 0), dup2(s, 1), dup2(s, 2);
        if (s > 2)
            close(s);
        close(m);
        execvp(argv[4], argv + 4);
        _exit(127);
    }
    long long wait_ms = getenv("PTYRUN_WAIT_MS") ? atoll(getenv("PTYRUN_WAIT_MS")) : 10000;   /* (a wait's limit) */
    char line[1024], waitfor[1024] = "";
    long long wait_end = 0, sleep_end = 0;
    int status = -1, running = 1, scripting = 1;
    while (running || scripting) {
        long long t = now_ms();
        if (t >= end) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            fprintf(stderr, "ptyrun: timed out%s%s\n", waitfor[0] ? " waiting for " : "", waitfor);
            fclose(log);
            return 124;
        }
        while (scripting && !waitfor[0] && t >= sleep_end) {      /* (the script's next steps) */
            if (!fgets(line, sizeof line, script)) {
                scripting = 0;
                break;
            }
            char b[1024];
            if (!strncmp(line, "wait ", 5)) {
                size_t n = strcspn(line + 5, "\n");
                memcpy(waitfor, line + 5, n);
                waitfor[n] = 0;
                wait_end = t + wait_ms;
            } else if (!strncmp(line, "send ", 5)) {
                size_t n = unescape(line + 5, b);
                if (write(m, b, n) != (ssize_t)n)
                    perror("ptyrun: send");
            } else if (!strncmp(line, "sleep ", 6))
                sleep_end = t + atoi(line + 6);
            else if (!strncmp(line, "kill", 4))
                kill(pid, SIGKILL);
            else if (!strncmp(line, "hangup", 6) && m >= 0) {
                close(m);
                m = -1;
            }
        }
        if (waitfor[0] && seen && memmem(seen, nseen, waitfor, strlen(waitfor)))
            waitfor[0] = 0;
        else if (waitfor[0] && t >= wait_end) {
            fprintf(stderr, "ptyrun: never saw \"%s\"\n", waitfor);
            waitfor[0] = 0;
            scripting = 0;
        }
        if (!running) {
            if (scripting && !waitfor[0] && sleep_end <= t)
                continue;
            break;
        }
        struct pollfd p = { m, POLLIN, 0 };
        if (m < 0)
            usleep(20000);              /* (hung up: only its end to wait for) */
        else if (poll(&p, 1, 20) > 0) {
            char b[4096];
            ssize_t n = read(m, b, sizeof b);
            if (n > 0) {
                fwrite(b, 1, (size_t)n, log);
                fflush(log);
                char *ns = realloc(seen, nseen + (size_t)n);
                if (ns) {
                    memcpy(ns + nseen, b, (size_t)n);
                    seen = ns, nseen += (size_t)n;
                    if (nseen >= 4 && memmem(seen + (nseen > (size_t)n + 3 ? nseen - (size_t)n - 3 : 0),
                                             nseen > (size_t)n + 3 ? (size_t)n + 3 : nseen, "\033[6n", 4))
                        if (write(m, "\033[3;1R", 6) != 6)   /* (the cursor: row 3, column 1) */
                            perror("ptyrun: answer");
                }
            } else if (n < 0 && errno != EINTR && errno != EAGAIN)
                p.revents = POLLHUP;
        }
        if (waitpid(pid, &status, WNOHANG) == pid)
            running = 0;
    }
    if (running) {
        waitpid(pid, &status, 0);
    }
    char b[4096];                       /* (what is left) */
    ssize_t n;
    if (m >= 0) {
        fcntl(m, F_SETFL, O_NONBLOCK);
        while ((n = read(m, b, sizeof b)) > 0)
            fwrite(b, 1, (size_t)n, log);
    }
    fclose(log);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
}
