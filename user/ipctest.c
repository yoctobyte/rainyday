/* Rainyday: System V IPC. Shared memory (attach, fork, nattch, removal while
   attached), semaphores (blocking, counts, IPC_NOWAIT, timeouts, SEM_UNDO,
   waiting for zero, EIDRM, SETALL/GETALL) and message queues (by type,
   negative type, MSG_EXCEPT, E2BIG and MSG_NOERROR, blocking both ways,
   EIDRM), keys and permissions. Run as root (it drops to nobody once).
   Prints "ipctest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef __aarch64__
#define PAST_END 0xfff000000000UL       /* 64 GiB below the end of the user half */
#elif defined __s390x__
#define PAST_END 0x3fff0000000UL        /* (4 TiB for a program) */
#define BIG      (1UL << 36)
#define PLACE    0x2000000000UL
#define NEAR     0x1000000000UL
#elif defined __riscv && __riscv_xlen == 64
#define PAST_END 0x3ff0000000UL         /* (Sv39: 256 GiB for a program) */
#define BIG      (1UL << 36)
#define PLACE    0x2000000000UL
#define NEAR     0x1000000000UL
#elif defined __arm__ || defined __i386__ || defined __mips__ || defined __riscv
#define PAST_END 0x70000000UL
#define BIG      (1UL << 29)
#define PLACE    0x40000000UL
#define NEAR     0x28000000UL
#else
#define PAST_END 0x7ff000000000UL
#endif

#ifndef BIG
#define BIG      (1UL << 44)
#define PLACE    0x500000000000UL
#define NEAR     0x100000000000UL
#endif

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("ipctest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

union semun {
    int val;
    struct semid_ds *buf;
    unsigned short *array;
};

static long ms_since(struct timespec *t0)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (t.tv_sec - t0->tv_sec) * 1000 + (t.tv_nsec - t0->tv_nsec) / 1000000;
}

static int child_status(pid_t c)
{
    int st;
    if (waitpid(c, &st, 0) != c)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 100 + WTERMSIG(st);
}

static void test_shm(void)
{
    int id = shmget(IPC_PRIVATE, 10000, IPC_CREAT | 0600);
    check("shmget", id >= 0);
    char *a = shmat(id, 0, 0);
    check("shmat", a != (void *)-1);
    struct shmid_ds ds;
    check("stat", shmctl(id, IPC_STAT, &ds) == 0 && ds.shm_segsz == 10000 && ds.shm_nattch == 1 &&
                  ds.shm_cpid == getpid() && (ds.shm_perm.mode & 0777) == 0600 &&
                  ds.shm_perm.uid == geteuid());
    check("zeroed", a[0] == 0 && a[9999] == 0);
    strcpy(a, "parent");
    pid_t c = fork();
    if (c == 0) {
        /* the fork shares it; a second attach shares it too */
        char *b = shmat(id, 0, SHM_RDONLY);
        if (b == (void *)-1 || strcmp(b, "parent") != 0 || strcmp(a, "parent") != 0)
            _exit(1);
        struct shmid_ds d;
        if (shmctl(id, IPC_STAT, &d) != 0 || d.shm_nattch != 3)
            _exit(2);
        strcpy(a + 5000, "child");
        if (shmdt(b) != 0)
            _exit(3);
        _exit(0);
    }
    check("child shm", child_status(c) == 0);
    check("child wrote", strcmp(a + 5000, "child") == 0);
    check("nattch back", shmctl(id, IPC_STAT, &ds) == 0 && ds.shm_nattch == 1 && ds.shm_lpid == c);

    /* by key */
    key_t k = 0x6942;
    int kid = shmget(k, 4096, IPC_CREAT | IPC_EXCL | 0644);
    check("keyed", kid >= 0 && kid != id);
    check("same key", shmget(k, 100, 0) == kid);
    check("too big", shmget(k, 8192, 0) == -1 && errno == EINVAL);
    check("excl", shmget(k, 4096, IPC_CREAT | IPC_EXCL | 0644) == -1 && errno == EEXIST);
    check("no such key", shmget(0x7777, 4096, 0) == -1 && errno == ENOENT);

    /* removed while attached: still there for us, gone by key */
    check("rmid", shmctl(kid, IPC_RMID, 0) == 0);
    check("gone by key", shmget(k, 100, 0) == -1 && errno == ENOENT);
    check("rmid unattached: gone", shmctl(kid, IPC_STAT, &ds) == -1 && errno == EINVAL);
    check("rmid attached", shmctl(id, IPC_RMID, 0) == 0);
    check("dest", shmctl(id, IPC_STAT, &ds) == 0 && (ds.shm_perm.mode & SHM_DEST) && ds.shm_perm.__key == 0);
    strcpy(a + 100, "still");
    check("still usable", strcmp(a + 100, "still") == 0);
    check("shmdt", shmdt(a) == 0);
    check("then gone", shmctl(id, IPC_STAT, &ds) == -1 && errno == EINVAL);
    check("shmdt again", shmdt(a) == -1 && errno == EINVAL);
    check("stale id", shmat(id, 0, 0) == (void *)-1 && errno == EINVAL);

    /* at a given address, and SHM_RND */
    id = shmget(IPC_PRIVATE, 8192, 0600);
    char *want = (char *)PLACE;
    char *at = shmat(id, want, 0);
    check("at address", at == want);
    check("occupied", shmat(id, want, 0) == (void *)-1 && errno == EINVAL);
    check("unaligned", shmat(id, want + 4097, 0) == (void *)-1 && errno == EINVAL);
    shmdt(at);
    at = shmat(id, want + 4097, SHM_RND);       /* (down to SHMLBA: a page, or 256 KiB on MIPS) */
    check("SHM_RND", at == (char *)(((unsigned long)want + 4097) / SHMLBA * SHMLBA));
    shmdt(at);
    at = shmat(id, want + SHMLBA + SHMLBA / 2 + 1, SHM_RND);
    check("SHM_RND to SHMLBA", at == want + SHMLBA);
    shmdt(at);
    shmctl(id, IPC_RMID, 0);

    /* a big segment at a given address: one look at what is there, not one
       per page (2^32 pages here, 2^24 on Sv39: the fuzzer's hang, ticket 0055) */
    id = shmget(IPC_PRIVATE, BIG, 0600 | SHM_NORESERVE);
    check("big segment", id >= 0);
    char *near = (char *)NEAR, *blk = mmap(near + BIG - 4096, 4096, PROT_READ,
                                                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    check("big, its end occupied", shmat(id, near, 0) == (void *)-1 && errno == EINVAL);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    check("big, quickly", t1.tv_sec - t0.tv_sec < 2);
    munmap(blk, 4096);
    check("big, at an address", shmat(id, near, 0) == near);
    shmdt(near);
    check("big, past the user half", shmat(id, (char *)PAST_END, 0) == (void *)-1 && errno == EINVAL);
    shmctl(id, IPC_RMID, 0);

    /* permissions: nobody may not read a 0600 segment */
    id = shmget(IPC_PRIVATE, 4096, 0600);
    c = fork();
    if (c == 0) {
        if (setuid(65534) != 0)
            _exit(1);
        if (shmat(id, 0, 0) != (void *)-1 || errno != EACCES)
            _exit(2);
        if (shmctl(id, IPC_RMID, 0) != -1 || errno != EPERM)
            _exit(3);
        _exit(0);
    }
    if (geteuid() == 0)
        check("permissions", child_status(c) == 0);
    else
        waitpid(c, 0, 0);
    shmctl(id, IPC_RMID, 0);
}

static void test_sem(void)
{
    int id = semget(IPC_PRIVATE, 3, IPC_CREAT | 0600);
    check("semget", id >= 0);
    union semun u;
    u.val = 0;
    check("setval", semctl(id, 0, SETVAL, u) == 0 && semctl(id, 0, GETVAL) == 0);
    struct sembuf down = { 0, -1, 0 }, up = { 0, 1, 0 };
    struct sembuf nowait = { 0, -1, IPC_NOWAIT };
    check("nowait", semop(id, &nowait, 1) == -1 && errno == EAGAIN);
    struct timespec t0, to = { 0, 50000000 };
    clock_gettime(CLOCK_MONOTONIC, &t0);
    check("timeout", semtimedop(id, &down, 1, &to) == -1 && errno == EAGAIN && ms_since(&t0) >= 50);

    /* a waiter: counted, then let through */
    pid_t c = fork();
    if (c == 0)
        _exit(semop(id, &down, 1) == 0 ? 0 : 1);
    for (int i = 0; i < 100 && semctl(id, 0, GETNCNT) != 1; i++)
        usleep(5000);
    check("ncnt", semctl(id, 0, GETNCNT) == 1);
    check("up", semop(id, &up, 1) == 0);
    check("waiter through", child_status(c) == 0);
    check("value 0", semctl(id, 0, GETVAL) == 0 && semctl(id, 0, GETPID) == c);

    /* all or none */
    u.val = 1;
    semctl(id, 1, SETVAL, u);
    struct sembuf two[2] = { { 1, -1, IPC_NOWAIT }, { 0, -1, IPC_NOWAIT } };
    check("all or none", semop(id, two, 2) == -1 && errno == EAGAIN && semctl(id, 1, GETVAL) == 1);

    /* SEM_UNDO: what the child took comes back when it exits */
    c = fork();
    if (c == 0) {
        struct sembuf take = { 1, -1, SEM_UNDO };
        _exit(semop(id, &take, 1) == 0 && semctl(id, 1, GETVAL) == 0 ? 0 : 1);
    }
    check("undo child", child_status(c) == 0);
    check("undone", semctl(id, 1, GETVAL) == 1);

    /* waiting for zero */
    c = fork();
    if (c == 0) {
        struct sembuf z = { 1, 0, 0 };
        _exit(semop(id, &z, 1) == 0 ? 0 : 1);
    }
    for (int i = 0; i < 100 && semctl(id, 1, GETZCNT) != 1; i++)
        usleep(5000);
    check("zcnt", semctl(id, 1, GETZCNT) == 1);
    struct sembuf dn1 = { 1, -1, 0 };
    semop(id, &dn1, 1);
    check("zero reached", child_status(c) == 0);

    /* SETALL, GETALL, range */
    unsigned short vals[3] = { 5, 6, 7 }, back[3] = { 0 };
    u.array = vals;
    check("setall", semctl(id, 0, SETALL, u) == 0);
    u.array = back;
    check("getall", semctl(id, 0, GETALL, u) == 0 && back[0] == 5 && back[1] == 6 && back[2] == 7);
    u.val = 40000;
    check("range", semctl(id, 0, SETVAL, u) == -1 && errno == ERANGE);
    struct sembuf far = { 9, 1, 0 };
    check("efbig", semop(id, &far, 1) == -1 && errno == EFBIG);
    struct semid_ds ds;
    u.buf = &ds;
    check("sem stat", semctl(id, 0, IPC_STAT, u) == 0 && ds.sem_nsems == 3 && ds.sem_otime > 0);

    /* removal wakes a waiter with EIDRM */
    u.val = 0;
    semctl(id, 2, SETVAL, u);
    c = fork();
    if (c == 0) {
        struct sembuf w = { 2, -1, 0 };
        _exit(semop(id, &w, 1) == -1 && errno == EIDRM ? 0 : 1);
    }
    for (int i = 0; i < 100 && semctl(id, 2, GETNCNT) != 1; i++)
        usleep(5000);
    check("rm sem", semctl(id, 0, IPC_RMID) == 0);
    check("EIDRM", child_status(c) == 0);
    check("removed", semctl(id, 0, GETVAL) == -1 && errno == EINVAL);
}

struct m {
    long type;
    char text[64];
};

static void test_msg(void)
{
    int id = msgget(IPC_PRIVATE, IPC_CREAT | 0600);
    check("msgget", id >= 0);
    struct m s;
    for (int t = 3; t >= 1; t--) {
        s.type = t;
        snprintf(s.text, sizeof s.text, "type %d", t);
        check("msgsnd", msgsnd(id, &s, strlen(s.text) + 1, 0) == 0);
    }
    s.type = 2;
    strcpy(s.text, "second 2");
    msgsnd(id, &s, 9, 0);
    struct msqid_ds ds;
    check("msg stat", msgctl(id, IPC_STAT, &ds) == 0 && ds.msg_qnum == 4 && ds.msg_lspid == getpid() &&
                      ds.msg_qbytes > 0);
    struct m r;
    check("by type", msgrcv(id, &r, sizeof r.text, 2, 0) == 7 && r.type == 2 && strcmp(r.text, "type 2") == 0);
    check("lowest <= 2", msgrcv(id, &r, sizeof r.text, -2, 0) == 7 && r.type == 1);
    check("except", msgrcv(id, &r, sizeof r.text, 3, MSG_EXCEPT) == 9 && r.type == 2);
    check("too big", msgrcv(id, &r, 3, 0, 0) == -1 && errno == E2BIG);
    check("noerror", msgrcv(id, &r, 3, 0, MSG_NOERROR) == 3 && r.type == 3 && memcmp(r.text, "typ", 3) == 0);
    check("empty", msgrcv(id, &r, sizeof r.text, 0, IPC_NOWAIT) == -1 && errno == ENOMSG);
    s.type = 0;
    check("type 0", msgsnd(id, &s, 1, 0) == -1 && errno == EINVAL);

    /* a blocked receiver, woken by a sender */
    pid_t c = fork();
    if (c == 0) {
        struct m x;
        _exit(msgrcv(id, &x, sizeof x.text, 7, 0) == 5 && strcmp(x.text, "wake") == 0 ? 0 : 1);
    }
    usleep(30000);
    s.type = 7;
    strcpy(s.text, "wake");
    msgsnd(id, &s, 5, 0);
    check("blocked receiver", child_status(c) == 0);

    /* a full queue */
    check("small queue", msgctl(id, IPC_STAT, &ds) == 0);
    ds.msg_qbytes = 20;
    check("set qbytes", msgctl(id, IPC_SET, &ds) == 0);
    s.type = 1;
    check("fill", msgsnd(id, &s, 16, 0) == 0);
    check("full", msgsnd(id, &s, 16, IPC_NOWAIT) == -1 && errno == EAGAIN);
    c = fork();
    if (c == 0)
        _exit(msgsnd(id, &s, 16, 0) == 0 ? 0 : 1);
    usleep(30000);
    msgrcv(id, &r, sizeof r.text, 0, 0);
    check("blocked sender", child_status(c) == 0);

    /* removal wakes a receiver with EIDRM */
    msgrcv(id, &r, sizeof r.text, 0, 0);
    c = fork();
    if (c == 0) {
        struct m x;
        _exit(msgrcv(id, &x, sizeof x.text, 0, 0) == -1 && errno == EIDRM ? 0 : 1);
    }
    usleep(30000);
    check("rm msg", msgctl(id, IPC_RMID, 0) == 0);
    check("msg EIDRM", child_status(c) == 0);
    check("msg gone", msgsnd(id, &s, 1, 0) == -1 && errno == EINVAL);

    /* by key */
    int k1 = msgget(0x1234, IPC_CREAT | 0600);
    check("msg key", k1 >= 0 && msgget(0x1234, 0) == k1);
    msgctl(k1, IPC_RMID, 0);
}

/* IPC_INFO and MSG_INFO write their struct, nothing past it (the whole
   msqid_ds/shmid_ds was written: LTP's msgctl12 killed by the overrun) */
static void test_info_sizes(void)
{
    unsigned char b[256];
    memset(b, 0xAA, sizeof b);
    int ok = msgctl(0, IPC_INFO, (struct msqid_ds *)b) >= 0;
    for (size_t i = sizeof(struct msginfo); i < sizeof b; i++)
        ok &= b[i] == 0xAA;
    check("msgctl IPC_INFO writes a msginfo only", ok);
    memset(b, 0xAA, sizeof b);
    ok = shmctl(0, IPC_INFO, (struct shmid_ds *)b) >= 0;
    for (size_t i = 9 * sizeof(unsigned long); i < sizeof b; i++)
        ok &= b[i] == 0xAA;
    check("shmctl IPC_INFO writes a shminfo only", ok);
    memset(b, 0xAA, sizeof b);
    ok = shmctl(0, SHM_INFO, (struct shmid_ds *)b) >= 0;
    for (size_t i = sizeof(struct shm_info); i < sizeof b; i++)
        ok &= b[i] == 0xAA;
    check("shmctl SHM_INFO writes a shm_info only", ok);
}

/* /proc/sys/kernel/msgmni taken (root): no queue past it, ENOSPC;
   /proc/sysvipc/msg lists a queue by its id (LTP's msgget03, msgctl06) */
static void test_msgmni(void)
{
    int q = msgget(IPC_PRIVATE, IPC_CREAT | 0600);
    char line[256], want[32];
    int listed = 0;
    FILE *f = fopen("/proc/sysvipc/msg", "r");
    snprintf(want, sizeof want, " %d ", q);
    while (f && fgets(line, sizeof line, f))
        listed |= strstr(line, want) != 0;
    if (f)
        fclose(f);
    check("/proc/sysvipc/msg lists the queue", q >= 0 && listed);
    f = fopen("/proc/sys/kernel/msgmni", "r");
    int old = -1;
    if (f && fscanf(f, "%d", &old) != 1)
        old = -1;
    if (f)
        fclose(f);
    f = old > 0 ? fopen("/proc/sys/kernel/msgmni", "w") : 0;
    if (f) {                            /* (not root, as on a Linux host: left out) */
        int ok = fprintf(f, "1\n") > 0;
        ok &= fclose(f) == 0;
        errno = 0;
        check("msgmni 1: a second queue ENOSPC", ok && msgget(IPC_PRIVATE, IPC_CREAT | 0600) == -1 && errno == ENOSPC);
        f = fopen("/proc/sys/kernel/msgmni", "w");
        if (f) {
            fprintf(f, "%d\n", old);
            fclose(f);
        }
        int q2 = msgget(IPC_PRIVATE, IPC_CREAT | 0600);
        check("msgmni back: a second queue", q2 >= 0);
        msgctl(q2, IPC_RMID, 0);
    }
    msgctl(q, IPC_RMID, 0);
}

/* the limits (ipcs -l) and what is in use (ipcs -u), each in its field */
static void test_seminfo(void)
{
    struct seminfo a, b, c;
    union { int val; struct seminfo *info; } arg;
    memset(&a, 0, sizeof a);
    arg.info = &a;
    check("IPC_INFO", semctl(0, 0, IPC_INFO, arg) >= 0 && a.semmni > 0 && a.semmsl > 0 &&
                      a.semmns >= a.semmsl && a.semopm > 0 && a.semvmx == 32767);
    int id = semget(IPC_PRIVATE, a.semmsl, IPC_CREAT | 0600);
    check("a set of semmsl", id >= 0);
    errno = 0;
    check("none of one more", semget(IPC_PRIVATE, a.semmsl + 1, IPC_CREAT | 0600) == -1 && errno == EINVAL);
    arg.info = &b;
    check("SEM_INFO", semctl(0, 0, SEM_INFO, arg) >= 0 && b.semusz >= 1 && b.semaem >= a.semmsl);
    semctl(id, 0, IPC_RMID);
    arg.info = &c;
    check("SEM_INFO less", semctl(0, 0, SEM_INFO, arg) >= 0 && c.semusz == b.semusz - 1 && c.semaem == b.semaem - a.semmsl);
}

int main(void)
{
    test_info_sizes();
    test_msgmni();
    test_seminfo();
    test_shm();
    test_sem();
    test_msg();
    if (!bad)
        printf("ipctest: ok\n");
    return bad;
}
