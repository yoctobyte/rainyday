/* forkspeed: how long 50 forks and exits, and 50 sleeps of 10 ms, take (not a
   test: a number to compare kernels by) */
#include <stdio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
int main(void)
{
    double a = now();
    for (int i = 0; i < 50; i++) {
        pid_t c = fork();
        if (c == 0)
            _exit(0);
        waitpid(c, 0, 0);
    }
    double b = now();
    for (int i = 0; i < 50; i++)
        usleep(10000);
    double c = now();
    printf("forkspeed: a fork, exit and wait %.2f ms; a sleep of 10 ms %.2f ms\n", (b - a) * 20, (c - b) * 20);
    printf("forkspeed: ok\n");
    return 0;
}
