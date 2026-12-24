/* vdsotest (ticket 0096): the vDSO. AT_SYSINFO_EHDR names an ELF whose __vdso_clock_gettime,
   __vdso_gettimeofday and __vdso_time (version LINUX_2.6) are found as libc finds them; they
   agree with the system calls (a system call before, the vDSO, a system call after, in order) on
   every clock it serves, and the others fall back; they make no system call (seccomp turns the
   calls into EPERM, and the vDSO still answers); a fork's child still reads them; settimeofday
   moves them; in a time namespace they show its offsets (the slow vvar page); /proc/self/maps
   names [vdso] and [vvar], and [vvar] cannot be made writable. Costs printed.
   "vdsotest: ok" at the end.
     tools/units.sh KERNEL vdsotest */
#define _GNU_SOURCE
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef __aarch64__                      /* Linux's names there; no time() */
#define V "__kernel_"
#define VERSION "LINUX_2.6.39"
#define HAVE_TIME 0
#define SYS_time SYS_gettimeofday
#elif defined __loongarch__
#define V "__vdso_"
#define VERSION "LINUX_5.10"
#define HAVE_TIME 0
#define SYS_time SYS_gettimeofday
#elif defined __riscv
#define V "__vdso_"
#define VERSION "LINUX_4.15"
#define HAVE_TIME 0
#define SYS_time SYS_gettimeofday
#elif defined __s390x__
#define V "__kernel_"
#define VERSION "LINUX_2.6.29"
#define HAVE_TIME 0
#define SYS_time SYS_gettimeofday
#elif defined __powerpc64__
#define V "__kernel_"
#define VERSION "LINUX_2.6.15"
#define HAVE_TIME 1
#elif defined __arm__                   /* (the C library's time_t: 32 or 64 bits; gettimeofday: 32 bits only) */
#define V "__vdso_"
#define VERSION "LINUX_2.6"
#define HAVE_TIME 0
#undef SYS_gettimeofday
#define SYS_gettimeofday 78
#define SYS_time SYS_gettimeofday
#undef SYS_clock_gettime
#define SYS_clock_gettime (sizeof(time_t) == 8 ? 403 : 263)
#define CGT (sizeof(time_t) == 8 ? V "clock_gettime64" : V "clock_gettime")
#elif defined __mips__                  /* (likewise; its own numbers) */
#define V "__vdso_"
#define VERSION "LINUX_2.6"
#define HAVE_TIME 0
#undef SYS_gettimeofday
#define SYS_gettimeofday 4078
#define SYS_time SYS_gettimeofday
#undef SYS_clock_gettime
#define SYS_clock_gettime (sizeof(time_t) == 8 ? 4403 : 4263)
#define CGT (sizeof(time_t) == 8 ? V "clock_gettime64" : V "clock_gettime")
#elif defined __i386__                  /* (likewise; time() is there) */
#define V "__vdso_"
#define VERSION "LINUX_2.6"
#define HAVE_TIME (sizeof(time_t) == 4)
#undef SYS_gettimeofday
#define SYS_gettimeofday 78
#undef SYS_clock_gettime
#define SYS_clock_gettime (sizeof(time_t) == 8 ? 403 : 265)
#define CGT (sizeof(time_t) == 8 ? V "clock_gettime64" : V "clock_gettime")
#else
#define V "__vdso_"
#define VERSION "LINUX_2.6"
#define HAVE_TIME 1
#endif
#ifndef CGT
#define CGT V "clock_gettime"
#endif

#ifndef CLONE_NEWTIME
#define CLONE_NEWTIME 0x80
#endif

static int bad;
static void check(const char *what, int ok)
{
    printf("vdsotest: %s %s\n", ok ? "pass:" : "FAIL:", what);
    if (!ok)
        bad = 1;
}

typedef int (*cgt_t)(clockid_t, struct timespec *);
#if defined __arm__ || defined __i386__ || defined __mips__
struct tv_k { int32_t tv_sec, tv_usec; };
#else
#define tv_k timeval
#endif
typedef int (*gtod_t)(struct tv_k *, void *);
typedef time_t (*time_t_t)(time_t *);

/* a symbol of the vDSO, as musl's __vdsosym finds it: by name, and by version LINUX_2.6 */
#ifdef __s390x__
typedef Elf64_Xword hash_word;         /* (its hash table is of 64-bit words) */
#else
typedef Elf32_Word hash_word;
#endif

static void *vsym(const char *name)
{
    ElfW(Ehdr) *eh = (ElfW(Ehdr) *)getauxval(AT_SYSINFO_EHDR);
    if (!eh || memcmp(eh->e_ident, ELFMAG, SELFMAG))
        return 0;
    ElfW(Phdr) *ph = (ElfW(Phdr) *)((char *)eh + eh->e_phoff);
    size_t base = (size_t)-1;
    ElfW(Dyn) *dyn = 0;
    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_LOAD && base == (size_t)-1)
            base = (size_t)eh + ph[i].p_offset - ph[i].p_vaddr;
        else if (ph[i].p_type == PT_DYNAMIC)
            dyn = (ElfW(Dyn) *)((char *)eh + ph[i].p_offset);
    }
    if (base == (size_t)-1 || !dyn)
        return 0;
    char *str = 0;
    ElfW(Sym) *sym = 0;
    hash_word *hash = 0;
    ElfW(Half) *versym = 0;
    ElfW(Verdef) *verdef = 0;
    for (; dyn->d_tag; dyn++) {
        void *p = (void *)(base + dyn->d_un.d_ptr);
        switch (dyn->d_tag) {
        case DT_STRTAB: str = p; break;
        case DT_SYMTAB: sym = p; break;
        case DT_HASH:   hash = p; break;
        case DT_VERSYM: versym = p; break;
        case DT_VERDEF: verdef = p; break;
        }
    }
    if (!str || !sym || !hash)
        return 0;
    for (hash_word i = 0; i < hash[1]; i++) {
        if (ELF64_ST_TYPE(sym[i].st_info) != STT_FUNC || !sym[i].st_shndx)
            continue;
        if (strcmp(name, str + sym[i].st_name))
            continue;
        if (versym && verdef) {         /* its version's name */
            ElfW(Verdef) *d = verdef;
            for (;;) {
                if (!(d->vd_flags & VER_FLG_BASE) && (d->vd_ndx & 0x7fff) == (versym[i] & 0x7fff))
                    break;
                if (!d->vd_next)
                    return 0;
                d = (ElfW(Verdef) *)((char *)d + d->vd_next);
            }
            ElfW(Verdaux) *a = (ElfW(Verdaux) *)((char *)d + d->vd_aux);
            if (strcmp(str + a->vda_name, VERSION))
                return 0;
        }
        return (void *)(base + sym[i].st_value);
    }
    return 0;
}

static cgt_t vcgt;
static gtod_t vgtod;
static time_t_t vtime;

static long long ns(const struct timespec *t)
{
    return t->tv_sec * 1000000000LL + t->tv_nsec;
}

static int sys_cgt(clockid_t c, struct timespec *t)
{
    return (int)syscall(SYS_clock_gettime, c, t);
}

/* syscall, vDSO, syscall: in order, n times; the vDSO's answer as the system call's */
static int agrees(clockid_t c, int n)
{
    for (int i = 0; i < n; i++) {
        struct timespec a, b, d;
        if (sys_cgt(c, &a) || vcgt(c, &b) || sys_cgt(c, &d))
            return 0;
        if (ns(&a) > ns(&b) || ns(&b) > ns(&d) || b.tv_nsec < 0 || b.tv_nsec >= 1000000000)
            return 0;
    }
    return 1;
}

static double cost(int vdso, int n)
{
    struct timespec t0, t1, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int i = 0; i < n; i++)
        vdso ? vcgt(CLOCK_MONOTONIC, &t) : sys_cgt(CLOCK_MONOTONIC, &t);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    return (ns(&t1) - ns(&t0)) / (double)n;
}

static int maps_has(const char *name, char *line, size_t n)
{
    FILE *f = fopen("/proc/self/maps", "r");
    int found = 0;
    while (f && fgets(line, (int)n, f))
        if (strstr(line, name)) {
            found = 1;
            break;
        }
    if (f)
        fclose(f);
    return found;
}

/* seccomp: the three time calls answer EPERM from here on */
static int deny_time_calls(void)
{
    struct sock_filter f[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_clock_gettime, 3, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_gettimeofday, 2, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_time, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
    };
    struct sock_fprog p = { sizeof f / sizeof f[0], f };
    return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 && prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &p) == 0;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    char line[256];
    check("AT_SYSINFO_EHDR given", getauxval(AT_SYSINFO_EHDR) != 0);
    vcgt = (cgt_t)vsym(CGT);
    vgtod = (gtod_t)vsym(V "gettimeofday");
    vtime = HAVE_TIME ? (time_t_t)vsym(V "time") : time;
    check(V "clock_gettime, " V "gettimeofday, " V "time found (" VERSION ")", vcgt && vgtod && vtime);
    if (!vcgt || !vgtod || !vtime) {
        printf("vdsotest: FAILED\n");
        return 1;
    }
    check("/proc/self/maps: [vdso]", maps_has("[vdso]", line, sizeof line) && strstr(line, "r-xp"));
    check("/proc/self/maps: [vvar]", maps_has("[vvar]", line, sizeof line) && strstr(line, "r--p"));
    unsigned long vv = strtoul(line, 0, 16);
    check("[vvar] cannot be made writable", mprotect((void *)vv, 4096, PROT_READ | PROT_WRITE) < 0);

    static const clockid_t fast[] = { 0, 1, 4, 5, 6, 7, 11 };
    int all = 1;
    for (unsigned i = 0; i < sizeof fast / sizeof fast[0]; i++)
        if (!agrees(fast[i], 2000)) {
            printf("vdsotest: clock %d disagrees\n", fast[i]);
            all = 0;
        }
    check("clocks 0 1 4 5 6 7 11: between two system calls, 2000 times each", all);
#if defined __arm__ || defined __i386__ || defined __mips__
    int (*both[2])(clockid_t, void *) = { (int (*)(clockid_t, void *))vsym(V "clock_gettime"),
                                          (int (*)(clockid_t, void *))vsym(V "clock_gettime64") };
    all = both[0] && both[1];
    for (int i = 0; all && i < 2000; i++) {
        struct { int32_t s, ns; } n0, n1;
        struct { int64_t s, ns; } w;
        all = !both[0](CLOCK_REALTIME, &n0) && !both[1](CLOCK_REALTIME, &w) && !both[0](CLOCK_REALTIME, &n1) &&
              n0.s * 1000000000LL + n0.ns <= w.s * 1000000000 + w.ns &&
              w.s * 1000000000 + w.ns <= n1.s * 1000000000LL + n1.ns;
    }
    check("32-bit and 64-bit time agree", all);
#endif
    struct timespec t;
    check("CPU clocks through the system call", vcgt(CLOCK_PROCESS_CPUTIME_ID, &t) == 0 &&
          vcgt(CLOCK_THREAD_CPUTIME_ID, &t) == 0);
#ifdef __powerpc64__                    /* (the number positive, and a flag, which the C library looks at) */
    check("a bad clock: EINVAL from the system call", vcgt(10, &t) == EINVAL && vcgt(-1, &t) == EINVAL &&
          clock_gettime(10, &t) == -1 && errno == EINVAL && clock_gettime(CLOCK_MONOTONIC, &t) == 0);
#else
    /* (-1: a dynamic clock, which none is, for any pid; -100 was pid 12's
       thread clock, valid when this test happened to be pid 12) */
    check("a bad clock: EINVAL from the system call", vcgt(10, &t) == -EINVAL && vcgt(-1, &t) == -EINVAL);
#endif

    struct tv_k a, b;
    struct timespec c;
    syscall(SYS_gettimeofday, &a, 0);
    int r = vgtod(&b, 0);
    sys_cgt(CLOCK_REALTIME, &c);
    check("gettimeofday between the system calls", r == 0 &&
          a.tv_sec * 1000000LL + a.tv_usec <= b.tv_sec * 1000000LL + b.tv_usec &&
          b.tv_sec * 1000000LL + b.tv_usec <= ns(&c) / 1000);
    struct { int a, b; } tz = { 7, 7 };
    check("gettimeofday's timezone: zeros", vgtod(0, &tz) == 0 && tz.a == 0 && tz.b == 0);
    if (HAVE_TIME) {
        time_t t0 = syscall(SYS_time, 0), t1, t2;
        t1 = vtime(&t2);
        check("time between the system calls, and stored", t1 >= t0 && t1 == t2 && t1 <= syscall(SYS_time, 0));
    }

    printf("vdsotest: clock_gettime: vdso %.0f ns, system call %.0f ns\n", cost(1, 200000), cost(0, 20000));

    pid_t pid = fork();
    if (pid == 0) {
        _exit(agrees(CLOCK_MONOTONIC, 1000) && agrees(CLOCK_REALTIME, 1000) ? 0 : 1);
    }
    int st;
    check("a fork's child reads it", waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* the realtime clock set: the vDSO follows it (and back) */
    struct timespec before, moved, back;
    clock_gettime(CLOCK_REALTIME, &before);
    struct timeval tv = { before.tv_sec + 100000, before.tv_nsec / 1000 };
    if (settimeofday(&tv, 0) == 0) {
        vcgt(CLOCK_REALTIME, &moved);
        tv.tv_sec -= 100000;
        settimeofday(&tv, 0);
        vcgt(CLOCK_REALTIME, &back);
        check("settimeofday moves it", moved.tv_sec >= before.tv_sec + 100000 &&
              moved.tv_sec < before.tv_sec + 100010 && back.tv_sec < before.tv_sec + 10 && agrees(0, 100));
    } else {
        printf("vdsotest: settimeofday left out (%s)\n", strerror(errno));
    }

    /* a time namespace: MONOTONIC moved by +1000 s; the vDSO shows it (through the system call) */
    pid = fork();
    if (pid == 0) {
        if (unshare(CLONE_NEWTIME) < 0)
            _exit(2);
        int fd = open("/proc/self/timens_offsets", O_WRONLY);
        if (fd < 0 || write(fd, "monotonic 1000 0\n", 17) != 17)
            _exit(3);
        close(fd);
        struct timespec host;
        sys_cgt(CLOCK_MONOTONIC, &host);
        pid_t g = fork();
        if (g == 0) {
            struct timespec v;
            vcgt(CLOCK_MONOTONIC, &v);
            _exit(v.tv_sec >= host.tv_sec + 1000 && v.tv_sec < host.tv_sec + 1010 &&
                  agrees(CLOCK_MONOTONIC, 100) && agrees(CLOCK_BOOTTIME, 100) ? 0 : 4);
        }
        int s;
        waitpid(g, &s, 0);
        struct timespec v;
        vcgt(CLOCK_MONOTONIC, &v);      /* (the unsharer itself stays in the first) */
        _exit(WIFEXITED(s) && WEXITSTATUS(s) == 0 && v.tv_sec < host.tv_sec + 10 ? 0 : 5);
    }
    waitpid(pid, &st, 0);
    if (WIFEXITED(st) && WEXITSTATUS(st) == 2)
        printf("vdsotest: time namespace left out (unshare: no)\n");
    else
        check("in a time namespace: its offsets", WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* last: no system call is made. seccomp makes the calls EPERM; the vDSO and libc's
       clock_gettime still answer */
    pid = fork();
    if (pid == 0) {
        if (!deny_time_calls())
            _exit(2);
        struct timespec x, y;
        struct tv_k z;
        struct timeval zl;
        int sys = sys_cgt(CLOCK_MONOTONIC, &x) < 0 && errno == EPERM;
        int ok = vcgt(CLOCK_MONOTONIC, &x) == 0 && vcgt(CLOCK_REALTIME, &y) == 0 &&
                 vcgt(CLOCK_MONOTONIC_COARSE, &y) == 0 && vgtod(&z, 0) == 0 && vtime(0) > 0 &&
                 clock_gettime(CLOCK_MONOTONIC, &y) == 0 && ns(&y) >= ns(&x) && gettimeofday(&zl, 0) == 0;
        _exit(sys && ok ? 0 : 1);
    }
    waitpid(pid, &st, 0);
    check("no system call: they answer with the calls denied (libc's clock_gettime too)",
          WIFEXITED(st) && WEXITSTATUS(st) == 0);

    printf(bad ? "vdsotest: FAILED\n" : "vdsotest: ok\n");
    return bad;
}
