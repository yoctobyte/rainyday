/* Rainyday: core dumps (kernel/coredump.c). A child that crashes with two
   threads leaves a core: its headers, notes (both threads, the signal's
   facts, the auxiliary vector, the files mapped) and memory looked at; what
   gets none (no limit, not dumpable, SIGTERM, a program its user may run
   and not read: ptrace does not see it either); a symlink or a file with
   other names in its place never written through; core_pattern's names; a
   program given the core by a pipe. Root.
   "coretest: ok". The same on Linux. */
#define _GNU_SOURCE
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/procfs.h>
#include <sys/ptrace.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __s390x__                       /* (the CPU tells the page only; Linux's si_addr there is its start) */
#define FAULT_ADDR ((void *)0)
#else
#define FAULT_ADDR ((void *)16)
#endif

static int bad;
#ifndef NT_SIGINFO                      /* (pxx's elf.h) */
#define NT_SIGINFO 0x53494749
#endif
#ifndef NT_FILE
#define NT_FILE 0x46494C45
#endif
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("coretest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

static char self[256], dir[64];
static const char *me;                  /* self's last part */
static volatile int parked;
static volatile uintptr_t nowhere = 16;
static char *shown, *hidden;            /* the child's: a page with text; one with MADV_DONTDUMP */
static char marker[64] = "initialised data";

static int put(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    ssize_t r = write(fd, text, strlen(text));
    int e = errno;
    close(fd);
    errno = e;
    return r == (ssize_t)strlen(text) ? 0 : -1;
}

static int get(const char *path, char *b, size_t n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    ssize_t r = read(fd, b, n - 1);
    close(fd);
    b[r > 0 ? r : 0] = 0;
    return (int)r;
}

static void *waits(void *arg)
{
    (void)arg;
    parked = 1;
    while (parked)
        pause();
    return 0;
}

enum { SEGV = 1, NODUMP = 2, THREAD = 4, TERM = 8, NOLIMIT = 16 };

/* a child that crashes: its wait status; *pid its number */
static int crash(int how, pid_t *pid)
{
    fflush(stdout);
    *pid = fork();
    if (*pid == 0) {
        struct rlimit r = { how & NOLIMIT ? 0 : RLIM_INFINITY, RLIM_INFINITY };
        setrlimit(RLIMIT_CORE, &r);
        strcpy(marker, "changed by the child");
        strcpy(shown, "a page of text");
        strcpy(hidden, "a page of secrets");
        madvise(hidden, 4096, MADV_DONTDUMP);
        if (how & THREAD) {
            pthread_t t;
            pthread_create(&t, 0, waits, 0);
            while (!parked)
                usleep(1000);
            usleep(20000);
        }
        if (how & NODUMP)
            prctl(PR_SET_DUMPABLE, 0);
        if (how & TERM)
            raise(SIGTERM);
        if (how & SEGV)
            *(volatile int *)nowhere = 1;
        kill(getpid(), SIGABRT);        /* (pxx's abort() exits with 134) */
    }
    int st = 0;
    while (waitpid(*pid, &st, 0) < 0 && errno == EINTR)
        ;
    return st;
}

/* a file, mapped: a core's holes (a pxx program's heap) take no memory */
static char *load(const char *path, size_t *n)
{
    struct stat st;
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    char *b = fstat(fd, &st) < 0 || !st.st_size ? MAP_FAILED : mmap(0, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (b == MAP_FAILED)
        return 0;
    *n = (size_t)st.st_size;
    return b;
}

/* the core's bytes at va, or 0 */
static const char *at(const char *b, size_t n, uintptr_t va)
{
    const ElfW(Ehdr) *e = (const void *)b;
    const ElfW(Phdr) *p = (const void *)(b + e->e_phoff);
    for (int i = 0; i < e->e_phnum; i++)
        if (p[i].p_type == PT_LOAD && va >= p[i].p_vaddr && va < p[i].p_vaddr + p[i].p_filesz && p[i].p_offset + p[i].p_filesz <= n)
            return b + p[i].p_offset + (va - p[i].p_vaddr);
    return 0;
}

static void look(const char *path, pid_t pid, int sig, int threads)
{
    size_t n = 0;
    char *b = load(path, &n);
    const ElfW(Ehdr) *e = (const void *)b;
    CHECK(b && n > sizeof *e, "%s: no core", path);
    if (!b || n <= sizeof *e)
        return;
    CHECK(!memcmp(e->e_ident, ELFMAG, 4) && e->e_type == ET_CORE && e->e_phentsize == sizeof(ElfW(Phdr)) && e->e_phnum > 3,
          "the ELF header: type %d, %d headers", e->e_type, e->e_phnum);
    const ElfW(Phdr) *p = (const void *)(b + e->e_phoff);
    int status = 0, info = 0, aux = 0, files = 0, prinfo = 0, fp = 0;
    CHECK(p[0].p_type == PT_NOTE, "the first segment is not the notes");
    for (size_t o = p[0].p_offset; o + 12 <= p[0].p_offset + p[0].p_filesz;) {
        const ElfW(Nhdr) *h = (const void *)(b + o);
        const char *d = b + o + 12 + ((h->n_namesz + 3) & ~3u);
        if (h->n_type == NT_PRSTATUS) {
            const struct elf_prstatus *s = (const void *)d;
            CHECK(h->n_descsz == sizeof *s, "prstatus: %u bytes, not %zu", h->n_descsz, sizeof *s);
            CHECK(s->pr_cursig == sig, "prstatus: signal %d", s->pr_cursig);
            if (!status++)
                CHECK(s->pr_pid == pid && s->pr_ppid == getpid(), "prstatus: pid %d, parent %d", s->pr_pid, s->pr_ppid);
            else
                CHECK(s->pr_pid != pid, "the second thread's pid");
        } else if (h->n_type == NT_PRPSINFO) {
            const struct elf_prpsinfo *s = (const void *)d;
            CHECK(h->n_descsz == sizeof *s, "prpsinfo: %u bytes, not %zu", h->n_descsz, sizeof *s);
            CHECK(!strcmp(s->pr_fname, me) && s->pr_pid == pid && s->pr_uid == getuid(), "prpsinfo: %.16s, %d", s->pr_fname, s->pr_pid);
            CHECK(strstr(s->pr_psargs, me) != 0, "prpsinfo: arguments %.80s", s->pr_psargs);
            prinfo++;
        } else if (h->n_type == NT_SIGINFO) {
            const siginfo_t *s = (const void *)d;
            CHECK(h->n_descsz == sizeof *s && s->si_signo == sig, "siginfo: signal %d", s->si_signo);
            if (sig == SIGSEGV)
                CHECK(s->si_addr == FAULT_ADDR && s->si_code == SEGV_MAPERR, "siginfo: address %p, code %d", s->si_addr, s->si_code);
            info++;
        } else if (h->n_type == NT_AUXV) {
            for (const ElfW(auxv_t) *a = (const void *)d; (const char *)a < d + h->n_descsz; a++)
                if (a->a_type == AT_PHDR)
                    aux += a->a_un.a_val == getauxval(AT_PHDR);
        } else if (h->n_type == NT_FILE) {
            const long *l = (const void *)d;
            const char *name = (const char *)(l + 2 + 3 * l[0]);
            for (long i = 0; i < l[0]; i++, name += strlen(name) + 1)
                if (!strcmp(name, self))
                    files++;
        } else if (h->n_type == NT_FPREGSET) {
            fp++;
        }
        o += 12 + ((h->n_namesz + 3) & ~3u) + ((h->n_descsz + 3) & ~3u);
    }
    CHECK(status == threads, "%d threads' registers, not %d", status, threads);
#ifdef __arm__
    fp = threads;                       /* (its FPU goes as NT_ARM_VFP alone) */
#endif
    CHECK(prinfo == 1 && info == 1 && aux == 1 && files > 0 && fp == threads, "notes: %d prpsinfo, %d siginfo, %d auxv, %d of our file, %d fp",
          prinfo, info, aux, files, fp);
    const char *m = at(b, n, (uintptr_t)marker);
    CHECK(m && !strcmp(m, "changed by the child"), "data: %s", m ? m : "not there");
    m = at(b, n, (uintptr_t)shown);
    CHECK(m && !strcmp(m, "a page of text"), "an anonymous page: %s", m ? m : "not there");
    CHECK(!at(b, n, (uintptr_t)hidden), "MADV_DONTDUMP's page is there");
    munmap(b, n);
}

static int none(void)                   /* no file "core" here */
{
    return access("core", F_OK) < 0 && errno == ENOENT;
}

/* what core_pattern runs: "coretest -take DIR SIG PID NAME FD": the core to
   DIR/taken, and what it was told to DIR/told */
static int take(char **v)
{
    char path[256], buf[65536], exe[128];
    ssize_t r, w = 0;
    snprintf(path, sizeof path, "%s/taken", v[2]);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0600);
    while ((r = read(0, buf, sizeof buf)) > 0)
        w += write(fd, buf, (size_t)r);
    close(fd);
    snprintf(path, sizeof path, "/proc/%s/exe", v[4]);     /* still there: core_pipe_limit */
    r = readlink(path, exe, sizeof exe - 1);
    exe[r > 0 ? r : 0] = 0;
    usleep(100000);
    snprintf(path, sizeof path, "%s/told", v[2]);
    FILE *f = fopen(path, "w");
    char info[512], *q = 0;                                 /* %F: descriptor 3 names the process */
    if (get("/proc/self/fdinfo/3", info, sizeof info) > 0)
        q = strstr(info, "\nPid:");
    fprintf(f, "%s %s %s %s %d %s %d", v[3], v[4], v[5], exe, (int)getuid(), v[6], q ? atoi(q + 5) : -1);
    fclose(f);
    return 0;
}

/* a program the user (1000) may run: may its memory be seen? By a core, by
   PR_GET_DUMPABLE and by the user's ptrace: bits 1, 2, 4 */
static int seen(const char *prog)
{
    int st;
    unlink("core");
    pid_t pid = fork();
    if (pid == 0) {
        struct rlimit r = { RLIM_INFINITY, RLIM_INFINITY };
        setrlimit(RLIMIT_CORE, &r);
        if (setgid(1000) < 0 || setuid(1000) < 0)
            _exit(99);
        int got = 0;
        if (fork() == 0) {
            execl(prog, prog, "-crash", (char *)0);
            _exit(98);
        }
        wait(&st);
        got |= WIFSIGNALED(st) && WCOREDUMP(st) ? 1 : 0;
        if (fork() == 0) {
            execl(prog, prog, "-dumpable", (char *)0);
            _exit(98);
        }
        wait(&st);
        got |= WIFEXITED(st) && WEXITSTATUS(st) == 1 ? 2 : 0;
        pid_t t = fork();
        if (t == 0) {
            ptrace(PTRACE_TRACEME, 0, 0, 0);
            execl(prog, prog, "-dumpable", (char *)0);
            _exit(98);
        }
        waitpid(t, &st, 0);
        errno = 0;
        ptrace(PTRACE_PEEKDATA, t, (void *)marker, 0);
        got |= errno == 0 ? 4 : 0;
        kill(t, SIGKILL);
        waitpid(t, &st, 0);
        _exit(got);
    }
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void unreadable(void)
{
    size_t n = 0;
    char *b = load(self, &n);
    int fd = open("prog", O_CREAT | O_WRONLY | O_TRUNC, 0755);
    CHECK(b && write(fd, b, n) == (ssize_t)n, "a copy of the program");
    close(fd);
    munmap(b, n);
    int r = seen("./prog");
    CHECK(r == 7, "a program one may read: %d", r);
    CHECK(chmod("prog", 0711) == 0, "chmod");
    r = seen("./prog");
    CHECK(r == 0, "a program one may run, not read, is seen: %d", r);
    unlink("prog");
    unlink("core");
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "-dumpable"))
        return prctl(PR_GET_DUMPABLE);
    if (argc > 1 && !strcmp(argv[1], "-crash"))
        kill(getpid(), SIGABRT);        /* (pxx's abort() exits with 134) */
    char was[256] = "", pidwas[16] = "", limwas[16] = "", path[256], text[512], want[512];
    struct stat st;
    pid_t pid;
    if (argc > 6 && !strcmp(argv[1], "-take"))
        return take(argv);
    ssize_t k = readlink("/proc/self/exe", self, sizeof self - 1);
    self[k > 0 ? k : 0] = 0;
    me = strrchr(self, '/') ? strrchr(self, '/') + 1 : self;
    strcpy(dir, "/tmp/coretestXXXXXX");
    if (mkdir("/tmp", 0777) < 0 && errno != EEXIST)
        perror("/tmp");
    if (!mkdtemp(dir) || chdir(dir) < 0) {
        perror("coretest: a directory");
        return 1;
    }
    chmod(dir, 0777);
    shown = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    mmap(0, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    hidden = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(get("/proc/sys/kernel/core_pattern", was, sizeof was) > 0, "core_pattern read");
    get("/proc/sys/kernel/core_uses_pid", pidwas, sizeof pidwas);
    get("/proc/sys/kernel/core_pipe_limit", limwas, sizeof limwas);
    CHECK(put("/proc/sys/kernel/core_pattern", "core\n") == 0, "core_pattern set");
    CHECK(get("/proc/sys/kernel/core_pattern", text, sizeof text) == 5 && !strcmp(text, "core\n"), "core_pattern: %s", text);
    put("/proc/sys/kernel/core_uses_pid", "0");

    /* a file */
    int s = crash(SEGV | THREAD, &pid);
    CHECK(WIFSIGNALED(s) && WTERMSIG(s) == SIGSEGV && WCOREDUMP(s), "a segfault's status %#x", s);
    look("core", pid, SIGSEGV, 2);
    CHECK(stat("core", &st) == 0 && (st.st_mode & 07777) == 0600, "its mode %o", st.st_mode);
    s = crash(0, &pid);                 /* over the one there */
    CHECK(WIFSIGNALED(s) && WTERMSIG(s) == SIGABRT && WCOREDUMP(s), "abort's status %#x", s);
    look("core", pid, SIGABRT, 1);
    unlink("core");

    /* none */
    s = crash(SEGV | NOLIMIT, &pid);
    CHECK(WTERMSIG(s) == SIGSEGV && !WCOREDUMP(s) && none(), "RLIMIT_CORE 0: %#x", s);
    s = crash(SEGV | NODUMP, &pid);
    CHECK(WTERMSIG(s) == SIGSEGV && !WCOREDUMP(s) && none(), "not dumpable: %#x", s);
    s = crash(TERM, &pid);
    CHECK(WTERMSIG(s) == SIGTERM && !WCOREDUMP(s) && none(), "SIGTERM: %#x", s);

    /* what has its name goes first, never written through */
    CHECK(symlink("elsewhere", "core") == 0, "a symlink");
    int fd = open("core", O_CREAT | O_NOFOLLOW | O_WRONLY, 0600);
    CHECK(fd < 0 && errno == ELOOP, "O_CREAT|O_NOFOLLOW on a symlink: %d", fd);
    s = crash(SEGV, &pid);
    CHECK(WCOREDUMP(s) && access("elsewhere", F_OK) < 0 && lstat("core", &st) == 0 && S_ISREG(st.st_mode), "over a symlink: %#x", s);
    unlink("core");
    close(open("core", O_CREAT | O_WRONLY, 0666));
    CHECK(link("core", "another") == 0, "a link");
    s = crash(SEGV, &pid);
    CHECK(WCOREDUMP(s) && stat("another", &st) == 0 && st.st_size == 0 && st.st_nlink == 1, "over a file with two names: %#x", s);
    unlink("another");
    unlink("core");
    CHECK(mkdir("core", 0700) == 0, "mkdir");
    s = crash(SEGV, &pid);
    CHECK(WTERMSIG(s) == SIGSEGV && !WCOREDUMP(s), "over a directory: %#x", s);
    rmdir("core");

    unreadable();

    /* names */
    put("/proc/sys/kernel/core_pattern", "in/%e/core");
    CHECK(mkdir("in", 0777) == 0, "mkdir");
    char old[32];
    prctl(PR_GET_NAME, old);
    prctl(PR_SET_NAME, "..");           /* (the child's too) */
    s = crash(SEGV, &pid);
    prctl(PR_SET_NAME, old);
    CHECK(!WCOREDUMP(s) && none(), "a program named \"..\" chose the directory: %#x", s);
    rmdir("in");
    put("/proc/sys/kernel/core_pattern", "c-%e-%p-%s-%u%%");
    s = crash(SEGV, &pid);
    snprintf(path, sizeof path, "c-%s-%d-11-0%%", me, pid);
    CHECK(WCOREDUMP(s) && stat(path, &st) == 0, "%s not there", path);
    unlink(path);
    put("/proc/sys/kernel/core_pattern", "core");
    put("/proc/sys/kernel/core_uses_pid", "1");
    s = crash(SEGV, &pid);
    snprintf(path, sizeof path, "core.%d", pid);
    CHECK(WCOREDUMP(s) && stat(path, &st) == 0, "%s not there", path);
    unlink(path);
    put("/proc/sys/kernel/core_uses_pid", "0");

    /* the filter */
    CHECK(get("/proc/self/coredump_filter", text, sizeof text) > 0 && !strcmp(text, "00000033\n"), "coredump_filter: %s", text);
    CHECK(put("/proc/self/coredump_filter", "0x10") == 0, "coredump_filter set");
    s = crash(SEGV, &pid);
    size_t n = 0;
    char *b = load("core", &n);
    CHECK(WCOREDUMP(s) && b && !at(b, n, (uintptr_t)shown), "without anonymous memory: it is there (%#x)", s);
    munmap(b, n);
    unlink("core");
    CHECK(put("/proc/self/coredump_filter", "51") == 0 && get("/proc/self/coredump_filter", text, sizeof text) > 0 && !strcmp(text, "00000033\n"), "coredump_filter back: %s", text);

    /* a program */
    put("/proc/sys/kernel/core_pipe_limit", "4");
    snprintf(text, sizeof text, "|%s -take %s %%s %%P %%e %%F", self, dir);
    CHECK(put("/proc/sys/kernel/core_pattern", text) == 0, "core_pattern %s", text);
    s = crash(SEGV | THREAD | NOLIMIT, &pid);       /* (whatever RLIMIT_CORE says) */
    CHECK(WTERMSIG(s) == SIGSEGV && WCOREDUMP(s), "to a program: %#x", s);
    CHECK(get("told", text, sizeof text) > 0, "the program was not waited for");
    snprintf(want, sizeof want, "11 %d %s %s 0 3 %d", pid, me, self, pid);
    CHECK(!strcmp(text, want), "the program was told \"%s\", not \"%s\"", text, want);
    look("taken", pid, SIGSEGV, 2);
    s = crash(TERM, &pid);
    CHECK(!WCOREDUMP(s), "SIGTERM to a program: %#x", s);
    put("/proc/sys/kernel/core_pattern", "|/no/such/program");
    s = crash(SEGV, &pid);
    CHECK(WTERMSIG(s) == SIGSEGV, "a program that is not there: %#x", s);

    put("/proc/sys/kernel/core_pattern", was);
    put("/proc/sys/kernel/core_uses_pid", pidwas);
    put("/proc/sys/kernel/core_pipe_limit", limwas);
    unlink("taken");
    unlink("told");
    if (chdir("/") == 0)
        rmdir(dir);
    if (!bad)
        printf("coretest: ok\n");
    return bad;
}
