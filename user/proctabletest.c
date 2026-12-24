/* Rainyday: room for a desktop's processes and threads (ticket 0040).
   An XFCE session peaks near 120 threads; with 128 slots a fork failed
   (EAGAIN) in VirtualBox. Here 100 processes and 300 threads live at
   once, then all go, and a fork works after.
   Prints "proctabletest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

#define NCHILD  100
#define NTHREAD 300

static int fail(const char *what, int err)
{
    printf("proctabletest: FAIL %s (errno %d)\n", what, err);
    return 1;
}

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t go = PTHREAD_COND_INITIALIZER;
static int done;

static void *waiter(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&mu);
    while (!done)
        pthread_cond_wait(&go, &mu);
    pthread_mutex_unlock(&mu);
    return 0;
}

int main(void)
{
    pid_t kids[NCHILD];
    for (int i = 0; i < NCHILD; i++) {
        kids[i] = fork();
        if (kids[i] < 0)
            return fail("fork", errno);
        if (kids[i] == 0) {
            pause();
            _exit(0);
        }
    }
    pthread_t t[NTHREAD];
    pthread_attr_t a;
    pthread_attr_init(&a);
    if (pthread_attr_setstacksize(&a, 64 * 1024) != 0)
        pthread_attr_setstacksize(&a, 128 * 1024);      /* (MIPS's least: not the default 8 MB, 300 of them are 2.4 GB) */
    for (int i = 0; i < NTHREAD; i++) {
        int r = pthread_create(&t[i], &a, waiter, 0);
        if (r)
            return fail("pthread_create", r);
    }
    pthread_mutex_lock(&mu);
    done = 1;
    pthread_cond_broadcast(&go);
    pthread_mutex_unlock(&mu);
    for (int i = 0; i < NTHREAD; i++)
        pthread_join(t[i], 0);
    for (int i = 0; i < NCHILD; i++)
        kill(kids[i], SIGKILL);
    for (int i = 0; i < NCHILD; i++)
        if (waitpid(kids[i], 0, 0) != kids[i])
            return fail("waitpid", errno);
    pid_t c = fork();
    if (c < 0)
        return fail("fork after", errno);
    if (c == 0)
        _exit(7);
    int st;
    if (waitpid(c, &st, 0) != c || !WIFEXITED(st) || WEXITSTATUS(st) != 7)
        return fail("the last child", errno);
    printf("proctabletest: ok\n");
    return 0;
}
