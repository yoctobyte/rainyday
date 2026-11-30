/* Rainyday: an unprivileged process names its own threads
   (pthread_setname_np from another thread: /proc/self/task/<tid>/comm
   written). A thread's /proc/<tid> had stayed root's, made before it had
   ids: EACCES (pipewire's "pthread_setname error"). As root: a child drops
   to uid/gid 1000 first. And setpriority(PRIO_PROCESS, tid): that one
   thread alone (RTKit's way; a thread's id had been ESRCH). Runs on Linux
   the same. Prints "threadnametest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int tid, quit;

static void *worker(void *a)
{
    (void)a;
    pthread_mutex_lock(&mu);
    tid = (int)syscall(SYS_gettid);
    pthread_cond_broadcast(&cv);
    while (!quit)
        pthread_cond_wait(&cv, &mu);
    pthread_mutex_unlock(&mu);
    return 0;
}

static int child(void)
{
    if (setgid(1000) < 0 || setuid(1000) < 0 || prctl(PR_SET_DUMPABLE, 1) < 0)
        return 10;                      /* (dumpable again, as an exec makes it: pipewire's case) */
    pthread_t t;
    if (pthread_create(&t, 0, worker, 0))
        return 11;
    pthread_mutex_lock(&mu);
    while (!tid)
        pthread_cond_wait(&cv, &mu);
    pthread_mutex_unlock(&mu);
    char p[64], got[32] = "";
    snprintf(p, sizeof p, "/proc/self/task/%d", tid);
    struct stat st;
    int rc = 0;
    if (stat(p, &st) < 0 || st.st_uid != 1000) {
        printf("threadnametest: FAIL %s owned by %u, not 1000\n", p, (unsigned)st.st_uid);
        rc = 12;
    }
    /* a thread's own priority, by its id (RTKit's setpriority(PRIO_PROCESS, tid)) */
    errno = 0;
    if (setpriority(PRIO_PROCESS, tid, 7) < 0 || getpriority(PRIO_PROCESS, tid) != 7 || getpriority(PRIO_PROCESS, 0) != 0) {
        printf("threadnametest: FAIL setpriority by thread id (errno %d; the thread %d, ours %d)\n", errno,
               getpriority(PRIO_PROCESS, tid), getpriority(PRIO_PROCESS, 0));
        rc = 15;
    }
    int e = pthread_setname_np(t, "worker-one");
    if (e) {
        printf("threadnametest: FAIL pthread_setname_np: %s\n", strerror(e));
        rc = 13;
    } else if (pthread_getname_np(t, got, sizeof got) || strcmp(got, "worker-one")) {
        printf("threadnametest: FAIL the name read back: '%s'\n", got);
        rc = 14;
    }
    pthread_mutex_lock(&mu);
    quit = 1;
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&mu);
    pthread_join(t, 0);
    return rc;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    pid_t c = fork();
    if (c == 0)
        _exit(child());
    int st;
    waitpid(c, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st)) {
        printf("threadnametest: FAIL (child status %#x)\n", st);
        return 1;
    }
    printf("threadnametest: ok\n");
    return 0;
}
