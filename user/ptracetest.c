/* Rainyday: ptrace. TRACEME and the exec SIGTRAP, PEEK/POKE, GETREGS/SETREGS,
   syscall stops with TRACESYSGOOD (one skipped, its result set), the
   syscall info, single steps, a breakpoint (int3), signal-delivery-stops
   (a signal suppressed, another substituted), SEIZE with fork and exit
   events, INTERRUPT, process_vm_readv/writev, TracerPid, /proc/<pid>/mem
   and the task directories.
   Prints "ptracetest: ok". */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>
#include <linux/ptrace.h>

/* what differs per arch: the registers, the breakpoint instruction and where
   the stop after it leaves the program counter */
#ifdef __aarch64__
#define PC(r)     (r).pc
#define SP(r)     (r).sp
#define RET(r)    (r).regs[0]
#define BRK       0xD4200000UL            /* brk #0 */
#define BRK_MASK  0xFFFFFFFFUL
#define BRK_ASM   "brk #0"
#define BRK_PAST  0                       /* (at it) */
#define SKIPPED_RET(r) (1)                /* (x0: still the argument) */
static long getregs(pid_t pid, struct user_regs_struct *r)
{
    struct iovec io = { r, sizeof *r };
    return ptrace(PTRACE_GETREGSET, pid, (void *)1, &io);
}
static long setregs(pid_t pid, struct user_regs_struct *r)
{
    struct iovec io = { r, sizeof *r };
    return ptrace(PTRACE_SETREGSET, pid, (void *)1, &io);
}
static int call_nr(pid_t pid, struct user_regs_struct *r)
{
    int nr = -2;
    struct iovec io = { &nr, sizeof nr };
    (void)r;
    ptrace(PTRACE_GETREGSET, pid, (void *)0x404, &io);
    return nr;
}
static void set_call_nr(pid_t pid, struct user_regs_struct *r, int nr)
{
    struct iovec io = { &nr, sizeof nr };
    (void)r;
    ptrace(PTRACE_SETREGSET, pid, (void *)0x404, &io);
}
#elif defined __riscv
#define PC(r)     (r).pc
#define SP(r)     (r).sp
#define RET(r)    (r).a0
#define BRK       0x00100073UL            /* ebreak, the 4-byte one */
#define BRK_MASK  0xFFFFFFFFUL
#define BRK_ASM   ".option push; .option norvc; ebreak; .option pop"
#define BRK_PAST  0
#define SKIPPED_RET(r) ((r) == -ENOSYS)
static long getregs(pid_t pid, struct user_regs_struct *r)
{
    struct iovec io = { r, sizeof *r };
    return ptrace(PTRACE_GETREGSET, pid, (void *)1, &io);
}
static long setregs(pid_t pid, struct user_regs_struct *r)
{
    struct iovec io = { r, sizeof *r };
    return ptrace(PTRACE_SETREGSET, pid, (void *)1, &io);
}
static int call_nr(pid_t pid, struct user_regs_struct *r) { (void)pid; return (int)r->a7; }
static void set_call_nr(pid_t pid, struct user_regs_struct *r, int nr)
{
    r->a7 = nr;
    setregs(pid, r);
}
#elif defined __loongarch__
#undef PC                               /* (sys/ucontext.h's) */
#define PC(r)     (r).csr_era
#define SP(r)     (r).regs[3]
#define RET(r)    (r).regs[4]
#define BRK       0x002A0000UL            /* break 0 */
#define BRK_MASK  0xFFFFFFFFUL
#define BRK_ASM   "break 0"
#define BRK_PAST  0
#define SKIPPED_RET(r) ((r) == -ENOSYS)
static long getregs(pid_t pid, struct user_regs_struct *r)
{
    struct iovec io = { r, sizeof *r };
    return ptrace(PTRACE_GETREGSET, pid, (void *)1, &io);
}
static long setregs(pid_t pid, struct user_regs_struct *r)
{
    struct iovec io = { r, sizeof *r };
    return ptrace(PTRACE_SETREGSET, pid, (void *)1, &io);
}
static int call_nr(pid_t pid, struct user_regs_struct *r) { (void)pid; return (int)r->regs[11]; }
static void set_call_nr(pid_t pid, struct user_regs_struct *r, int nr)
{
    r->regs[11] = nr;
    setregs(pid, r);
}
#elif defined __powerpc64__
#define user_regs_struct pt_regs
#define PC(r)     (r).nip
#define SP(r)     (r).gpr[1]
#define RET(r)    (r).gpr[3]
#define BRK       0x7FE00008UL            /* trap */
#define BRK_MASK  0xFFFFFFFFUL
#define BRK_ASM   "trap"
#define BRK_PAST  0
#define SKIPPED_RET(r) ((r) == -ENOSYS)
static long getregs(pid_t pid, struct user_regs_struct *r) { return ptrace(PTRACE_GETREGS, pid, 0, r); }
static long setregs(pid_t pid, struct user_regs_struct *r) { return ptrace(PTRACE_SETREGS, pid, 0, r); }
static int call_nr(pid_t pid, struct user_regs_struct *r) { (void)pid; return (int)r->gpr[0]; }
static void set_call_nr(pid_t pid, struct user_regs_struct *r, int nr)
{
    r->gpr[0] = nr;
    setregs(pid, r);
}
#elif defined __s390x__
struct user_regs { unsigned long mask, pc, gpr[16]; unsigned acr[16]; unsigned long orig_gpr2; };      /* (Linux's s390_regs) */
#define user_regs_struct user_regs
#define PC(r)     (r).pc
#define SP(r)     (r).gpr[15]
#define RET(r)    (r).gpr[2]
#define BRK       0x0001000000000000UL    /* an operation there is not, of 2 bytes: gdb's */
#define BRK_MASK  0xFFFF000000000000UL
#define BRK_ASM   ".insn e, 0x0001"
#define BRK_PAST  2
#define SKIPPED_RET(r) ((r) == -ENOSYS)
static long regset(long req, pid_t pid, long type, void *p, size_t n)
{
    struct iovec io = { p, n };
    return ptrace(req, pid, (void *)type, &io);
}
static long getregs(pid_t pid, struct user_regs_struct *r) { return regset(PTRACE_GETREGSET, pid, 1, r, sizeof *r); }
static long setregs(pid_t pid, struct user_regs_struct *r) { return regset(PTRACE_SETREGSET, pid, 1, r, sizeof *r); }
/* (register 2 at the entry stop; NT_S390_SYSTEM_CALL is another thing) */
static int call_nr(pid_t pid, struct user_regs_struct *r) { (void)pid; return (int)r->gpr[2]; }
static void set_call_nr(pid_t pid, struct user_regs_struct *r, int nr)
{
    r->gpr[2] = (unsigned long)(long)nr;
    setregs(pid, r);
}
#elif defined __mips__
struct user_regs { unsigned long long r[32], lo, hi, pc, addr, status, cause; };
#define user_regs_struct user_regs
#define PC(x)     (x).pc
#define SP(x)     (x).r[29]
#define RET(x)    (x).r[2]
#define BRK       0x0000000DUL            /* break */
#define BRK_MASK  0xFFFFFFFFUL
#define BRK_ASM   "break"
#define BRK_PAST  0
#define SKIPPED_RET(r) ((r) == -ENOSYS)
static long getregs(pid_t pid, struct user_regs_struct *r) { return ptrace(PTRACE_GETREGS, pid, 0, r); }
static long setregs(pid_t pid, struct user_regs_struct *r) { return ptrace(PTRACE_SETREGS, pid, 0, r); }
static int call_nr(pid_t pid, struct user_regs_struct *r) { (void)pid; return (int)r->r[2]; }
static void set_call_nr(pid_t pid, struct user_regs_struct *r, int nr)
{
    r->r[2] = (unsigned long long)(long long)nr;
    setregs(pid, r);
}
#elif defined __arm__
#define user_regs_struct user_regs
#define PC(r)     (r).uregs[15]
#define SP(r)     (r).uregs[13]
#define RET(r)    (r).uregs[0]
#define BRK       0xE7F001F0UL            /* the undefined instruction gdb takes */
#define BRK_MASK  0xFFFFFFFFUL
#define BRK_ASM   ".inst 0xE7F001F0"
#define BRK_PAST  0
#define SKIPPED_RET(r) (1)                /* (r0: still the argument) */
static long getregs(pid_t pid, struct user_regs_struct *r) { return ptrace(PTRACE_GETREGS, pid, 0, r); }
static long setregs(pid_t pid, struct user_regs_struct *r) { return ptrace(PTRACE_SETREGS, pid, 0, r); }
static int call_nr(pid_t pid, struct user_regs_struct *r) { (void)pid; return (int)r->uregs[7]; }
static void set_call_nr(pid_t pid, struct user_regs_struct *r, int nr) { (void)r; ptrace(23, pid, 0, nr); }  /* SET_SYSCALL */
#else
#ifdef __i386__
#define PCREG     eip
#define SP(r)     (r).esp
#define RET(r)    (r).eax
#else
#define PCREG     rip
#define SP(r)     (r).rsp
#define RET(r)    (r).rax
#endif
#define PC(r)     (r).PCREG
#define BRK       0xCCUL
#define BRK_MASK  0xFFUL
#ifdef __i386__
#define ORIG      orig_eax
#else
#define ORIG      orig_rax
#endif
#define BRK_ASM   "int3"
#define BRK_PAST  1
#define SKIPPED_RET(r) ((r) == -ENOSYS)
static long getregs(pid_t pid, struct user_regs_struct *r) { return ptrace(PTRACE_GETREGS, pid, 0, r); }
static long setregs(pid_t pid, struct user_regs_struct *r) { return ptrace(PTRACE_SETREGS, pid, 0, r); }
static int call_nr(pid_t pid, struct user_regs_struct *r) { (void)pid; return (int)r->ORIG; }
static void set_call_nr(pid_t pid, struct user_regs_struct *r, int nr)
{
    r->ORIG = nr;
    setregs(pid, r);
}
#endif

#ifdef SYS_fork
#define FORK syscall(SYS_fork)
#else
#define FORK syscall(SYS_clone, SIGCHLD, 0, 0, 0, 0)
#endif

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("ptracetest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static volatile long target = 1234;
static volatile int handled;
static char secret[32] = "the secret";

static void on_usr(int sig)
{
    handled = sig;
}

static volatile int thread_tid, thread_go;

__attribute__((noinline)) static int bp_here(int x)
{
    __asm__ volatile("" : "+r"(x));
    return x + 1;
}

static void *a_thread(void *arg)
{
    (void)arg;
    thread_tid = gettid();
    while (!thread_go)
        usleep(1000);
    return 0;
}

/* /proc/<pid>/task, and /proc/<tid>: there, but not in /proc's listing */
static void task_dirs(void)
{
    pthread_t th;
    pthread_create(&th, 0, a_thread, 0);
    while (!thread_tid)
        usleep(1000);
    int me = getpid(), tasks = 0, seen_me = 0, seen_t = 0, listed_t = 0;
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/task", me);
    DIR *d = opendir(path);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        tasks++;
        seen_me |= atoi(e->d_name) == me;
        seen_t |= atoi(e->d_name) == thread_tid;
    }
    if (d)
        closedir(d);
    check("task dir", tasks == 2 && seen_me && seen_t);
    d = opendir("/proc");
    while (d && (e = readdir(d)))
        listed_t |= atoi(e->d_name) == thread_tid;
    if (d)
        closedir(d);
    check("tid not listed", !listed_t);
    snprintf(path, sizeof path, "/proc/%d/task/%d/status", me, thread_tid);
    check("task status", access(path, R_OK) == 0);
    snprintf(path, sizeof path, "/proc/%d/comm", thread_tid);
    check("tid dir", access(path, R_OK) == 0);
    snprintf(path, sizeof path, "/proc/%d/task/%d/mem", me, me);
    int fd = open(path, O_RDONLY);
    long v = 0;
    check("task mem", fd >= 0 && pread(fd, &v, sizeof v, (off_t)(uintptr_t)&target) == sizeof v &&
                      v == target);
    close(fd);
    thread_go = 1;
    pthread_join(th, 0);
}

/* the child stops itself, for the tracer to look */
static void traceme_stop(void)
{
    ptrace(PTRACE_TRACEME, 0, 0, 0);
    raise(SIGSTOP);
}

static int stopped_with(int pid, int sig)
{
    int st;
    if (waitpid(pid, &st, __WALL) != pid)
        return 0;
    return WIFSTOPPED(st) && WSTOPSIG(st) == sig;
}

static void finish(int pid, const char *what, int code)
{
    int st;
    ptrace(PTRACE_CONT, pid, 0, 0);
    check(what, waitpid(pid, &st, __WALL) == pid && WIFEXITED(st) && WEXITSTATUS(st) == code);
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "exec-child") == 0)
        return 7;
    task_dirs();

    /* TRACEME, a stop, memory and registers */
    int pid = fork();
    if (pid == 0) {
        traceme_stop();
        _exit(target == 5678 ? 0 : 1);
    }
    siginfo_t si;
    memset(&si, 0, sizeof si);
    check("waitid of a traced stop", waitid(P_PID, (id_t)pid, &si, WSTOPPED | WNOWAIT) == 0 && si.si_code == CLD_TRAPPED &&
                                     si.si_status == SIGSTOP);
    check("traceme stop", stopped_with(pid, SIGSTOP));
    errno = 0;
    long v = ptrace(PTRACE_PEEKDATA, pid, (void *)&target, 0);
    check("peekdata", errno == 0 && v == 1234);
    check("pokedata", ptrace(PTRACE_POKEDATA, pid, (void *)&target, (void *)5678L) == 0);
    struct user_regs_struct regs;
    check("getregs", getregs(pid, &regs) == 0 && PC(regs) != 0 && SP(regs) != 0);
#ifdef __riscv
    struct { double f[32]; unsigned fcsr, pad; } fp;    /* (Linux's __riscv_d_ext_state) */
    struct iovec fio = { &fp, sizeof fp };
    check("fp regset", ptrace(PTRACE_GETREGSET, pid, (void *)2, &fio) == 0 && fio.iov_len == sizeof fp &&
                       ptrace(PTRACE_SETREGSET, pid, (void *)2, &fio) == 0);
#elif defined __loongarch__
    struct { double f[32]; unsigned long fcc; unsigned fcsr, pad; } fp;         /* (Linux's user_fp_state) */
    struct iovec fio = { &fp, sizeof fp };
    check("fp regset", ptrace(PTRACE_GETREGSET, pid, (void *)2, &fio) == 0 && fio.iov_len == sizeof fp &&
                       ptrace(PTRACE_SETREGSET, pid, (void *)2, &fio) == 0);
#elif defined __powerpc64__
    errno = 0;
    v = ptrace(PTRACE_PEEKUSER, pid, (void *)(32 * 8), 0);
    check("peekuser nip", errno == 0 && (unsigned long)v == regs.nip);
    double fp[33];
    struct iovec fio = { fp, sizeof fp };
    check("fp regset", ptrace(PTRACE_GETREGSET, pid, (void *)2, &fio) == 0 && fio.iov_len == sizeof fp &&
                       ptrace(PTRACE_SETREGSET, pid, (void *)2, &fio) == 0);
    unsigned long vr[34 * 2];
    struct iovec vio = { vr, sizeof vr };
    check("vmx regset", ptrace(PTRACE_GETREGSET, pid, (void *)0x100, &vio) == 0 && vio.iov_len == sizeof vr);
#elif defined __arm__
    errno = 0;
    v = ptrace(PTRACE_PEEKUSER, pid, (void *)60, 0);
    check("peekuser pc", errno == 0 && (unsigned long)v == regs.uregs[15]);
    unsigned long long vfp[33];
    struct iovec fio = { vfp, sizeof vfp };
    check("vfp regset", ptrace(PTRACE_GETREGSET, pid, (void *)0x400, &fio) == 0 && fio.iov_len == 260 &&
                        ptrace(PTRACE_SETREGSET, pid, (void *)0x400, &fio) == 0);
    check("getvfpregs", ptrace(27, pid, 0, vfp) == 0);
    unsigned long tls = 0;
    check("tls", ptrace(22, pid, 0, &tls) == 0 && tls == (unsigned long)__builtin_thread_pointer());
#elif defined __s390x__
    errno = 0;
    v = ptrace(PTRACE_PEEKUSER, pid, (void *)8, 0);
    check("peekuser pc", errno == 0 && (unsigned long)v == regs.pc);
    struct { unsigned fpc, pad; double f[16]; } fp;
    check("fp regset", regset(PTRACE_GETREGSET, pid, 2, &fp, sizeof fp) == 0 && regset(PTRACE_SETREGSET, pid, 2, &fp, sizeof fp) == 0);
    unsigned was = fp.fpc;
    int modes = 1;
    for (unsigned m = 0; m < 9; m++) {  /* control words the CPU refuses: the kernel lives, and the child runs */
        unsigned asked = fp.fpc = m < 8 ? m : 0xFFFFFFFF;
        regset(PTRACE_SETREGSET, pid, 2, &fp, sizeof fp);
        usleep(1000);
        modes = modes && regset(PTRACE_GETREGSET, pid, 2, &fp, sizeof fp) == 0 && 
                (fp.fpc == asked || (((fp.fpc & 7) < 4 || (fp.fpc & 7) == 7) && !(fp.fpc & 0x03030088)));       /* (Linux: as asked, until it is loaded) */
    }
    fp.fpc = was;
    check("fpc", modes && regset(PTRACE_SETREGSET, pid, 2, &fp, sizeof fp) == 0);
    unsigned long area[sizeof regs / 8];
    struct { unsigned len; unsigned long at, to; } a = { sizeof area, 0, (unsigned long)area };       /* ptrace_area */
    check("peekusr_area", ptrace(0x5000, pid, &a, 0) == 0 && area[1] == regs.pc && area[2 + 15] == regs.gpr[15]);
    check("tls", ((unsigned long)regs.acr[0] << 32 | regs.acr[1]) == (unsigned long)__builtin_thread_pointer());
#elif defined __mips__
    errno = 0;
    v = ptrace(PTRACE_PEEKUSER, pid, (void *)64, 0);
    check("peekuser pc", errno == 0 && (unsigned long)v == (unsigned long)regs.pc);
    unsigned long long fp[33];
    check("getfpregs", ptrace(14, pid, 0, fp) == 0 && ptrace(15, pid, 0, fp) == 0);
    unsigned long greg[45];
    struct iovec gio = { greg, sizeof greg };
    check("prstatus", ptrace(PTRACE_GETREGSET, pid, (void *)1, &gio) == 0 && gio.iov_len == sizeof greg &&
                      greg[40] == (unsigned long)regs.pc && greg[6 + 29] == (unsigned long)regs.r[29]);
    unsigned long tls = 0;
    check("tls", ptrace(25, pid, 0, &tls) == 0 && tls == (unsigned long)__builtin_thread_pointer());
#elif !defined __aarch64__              /* (none of the older requests on arm64) */
    errno = 0;
    v = ptrace(PTRACE_PEEKUSER, pid, (void *)offsetof(struct user, regs) + offsetof(struct user_regs_struct, PCREG), 0);
    check("peekuser rip", errno == 0 && (unsigned long)v == (unsigned long)PC(regs));
    struct user_fpregs_struct fp;
    check("getfpregs", ptrace(PTRACE_GETFPREGS, pid, 0, &fp) == 0 && (fp.cwd & 0xFFFF) == 0x37F);
#else
    struct user_fpsimd_struct fp;
    struct iovec fio = { &fp, sizeof fp };
    check("fp regset", ptrace(PTRACE_GETREGSET, pid, (void *)2, &fio) == 0 && fio.iov_len == sizeof fp &&
                       ptrace(PTRACE_SETREGSET, pid, (void *)2, &fio) == 0);
    unsigned long tls = 0;
    struct iovec tio = { &tls, sizeof tls };
    check("tls regset", ptrace(PTRACE_GETREGSET, pid, (void *)0x401, &tio) == 0 &&
                        tls == (unsigned long)__builtin_thread_pointer());
#endif
#ifdef __mips__
#define SET_SIZE  (45 * 4)                /* (a core file's set: not GETREGS's) */
#else
#define SET_SIZE  sizeof regs
#endif
    check("setregs", setregs(pid, &regs) == 0);
    struct iovec io = { &regs, sizeof regs };
    check("getregset", ptrace(PTRACE_GETREGSET, pid, (void *)1, &io) == 0 && io.iov_len == SET_SIZE);
    check("not stopped: esrch", ptrace(PTRACE_CONT, getpid(), 0, 0) == -1 && errno == ESRCH);

    /* TracerPid */
    char path[64], line[256];
    snprintf(path, sizeof path, "/proc/%d/status", pid);
    FILE *f = fopen(path, "r");
    int tracer = -1;
    while (f && fgets(line, sizeof line, f))
        if (sscanf(line, "TracerPid: %d", &tracer) == 1)
            break;
    if (f)
        fclose(f);
    check("TracerPid", tracer == getpid());

    /* process_vm_readv/writev */
    char got[32] = "";
    struct iovec l = { got, sizeof got }, r = { secret, sizeof secret };
    check("process_vm_readv", syscall(SYS_process_vm_readv, pid, &l, 1, &r, 1, 0) == sizeof secret &&
                              strcmp(got, "the secret") == 0);
    strcpy(got, "changed");
    check("process_vm_writev", syscall(SYS_process_vm_writev, pid, &l, 1, &r, 1, 0) == sizeof secret);
    /* /proc/<pid>/mem: read, and write (into text too, as a debugger) */
    snprintf(path, sizeof path, "/proc/%d/mem", pid);
    int mfd = open(path, O_RDWR);
    long word = 0;
    check("mem open", mfd >= 0);
    check("mem read", pread(mfd, &word, sizeof word, (off_t)(uintptr_t)&target) == sizeof word &&
                      word == 5678);
    unsigned char code[4], back[4];
    check("mem text read", pread(mfd, code, 4, (off_t)(uintptr_t)on_usr) == 4);
    unsigned char changed[4] = { code[0] ^ 0xFF, code[1], code[2], code[3] };
    check("mem text write", pwrite(mfd, changed, 4, (off_t)(uintptr_t)on_usr) == 4 &&
                            pread(mfd, back, 4, (off_t)(uintptr_t)on_usr) == 4 && back[0] == changed[0] &&
                            pwrite(mfd, code, 4, (off_t)(uintptr_t)on_usr) == 4);
    check("mem unmapped", pread(mfd, &word, sizeof word, 0x1000) == -1 && errno == EIO);
    close(mfd);
    check("own text kept", ((unsigned char *)on_usr)[0] == code[0]);
    finish(pid, "poked value seen", 0);

    /* a breakpoint the tracer puts in the text, through POKETEXT and
       through /proc/<pid>/mem */
    for (int how = 0; how < 2; how++) {
        pid = fork();
        if (pid == 0) {
            traceme_stop();
            _exit(bp_here(41) == 42 ? 0 : 1);
        }
        check("poke bp: stop", stopped_with(pid, SIGSTOP));
        uintptr_t at = (uintptr_t)bp_here;
        errno = 0;
        long orig = ptrace(PTRACE_PEEKTEXT, pid, (void *)at, 0);
        long with = (long)(((unsigned long)orig & ~BRK_MASK) | BRK);
        if (how == 0) {
            check("poketext", ptrace(PTRACE_POKETEXT, pid, (void *)at, (void *)with) == 0);
        } else {
            snprintf(path, sizeof path, "/proc/%d/mem", pid);
            int mfd = open(path, O_RDWR);
#ifdef __s390x__
            unsigned long cc = BRK;     /* (its first bytes) */
#else
            unsigned int cc = BRK;
#endif
            check("mem bp", mfd >= 0 && pwrite(mfd, &cc, BRK_PAST ? BRK_PAST : 4, (off_t)at) > 0);
            close(mfd);
        }
        ptrace(PTRACE_CONT, pid, 0, 0);
        check(how ? "mem bp hit" : "poke bp hit", stopped_with(pid, SIGTRAP));
        getregs(pid, &regs);
        check("bp rip", PC(regs) == at + BRK_PAST);
        ptrace(PTRACE_POKETEXT, pid, (void *)at, (void *)orig);
        PC(regs) = at;
        setregs(pid, &regs);
        finish(pid, "bp child", 0);
    }
    check("own text intact", bp_here(1) == 2);

    /* exec: a SIGTRAP */
    pid = fork();
    if (pid == 0) {
        ptrace(PTRACE_TRACEME, 0, 0, 0);
        execl("/proc/self/exe", "ptracetest", "exec-child", (char *)0);
        _exit(99);
    }
    check("exec sigtrap", stopped_with(pid, SIGTRAP));
    finish(pid, "exec child exit", 7);

    /* syscall stops: getpid skipped, its result set; getppid seen whole */
    pid = fork();
    if (pid == 0) {
        traceme_stop();
        long a = syscall(SYS_getpid);
        long b = syscall(SYS_getppid);
        _exit(a == 4242 && b == getppid() ? 0 : 1);
    }
    check("syscall: stop", stopped_with(pid, SIGSTOP));
    check("setoptions", ptrace(PTRACE_SETOPTIONS, pid, 0, (void *)PTRACE_O_TRACESYSGOOD) == 0);
    int st, entries = 0, skipped = 0, set = 0, info_ok = 0, ppid_seen = 0, inside = 0;
    for (;;) {
        ptrace(PTRACE_SYSCALL, pid, 0, 0);
        if (waitpid(pid, &st, __WALL) != pid || !WIFSTOPPED(st))
            break;
        if (WSTOPSIG(st) != (SIGTRAP | 0x80))
            continue;
        getregs(pid, &regs);
        struct ptrace_syscall_info si;
        long n = ptrace(PTRACE_GET_SYSCALL_INFO, pid, (void *)sizeof si, &si);
        if (!inside) {
            entries++;
            int nr = call_nr(pid, &regs);
            if (nr == SYS_getpid) {
                info_ok = n > 0 && si.op == PTRACE_SYSCALL_INFO_ENTRY && si.entry.nr == SYS_getpid;
                set_call_nr(pid, &regs, -1);    /* skip it */
                skipped = 1;
            }
            if (nr == SYS_getppid)
                ppid_seen = 1;
        } else if (skipped && !set) {
            info_ok = info_ok && n > 0 && si.op == PTRACE_SYSCALL_INFO_EXIT && SKIPPED_RET(si.exit.rval);
            RET(regs) = 4242;
#ifdef __mips__
            regs.r[7] = 0;              /* (no error) */
#endif
#ifdef __powerpc64__
            regs.ccr &= ~0x10000000UL;  /* (no error) */
#endif
            setregs(pid, &regs);
            set = 1;
        }
        inside = !inside;
    }
    check("syscall stops", entries >= 2 && skipped && set && ppid_seen);
    check("syscall info", info_ok);
    check("syscall child", WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* single steps */
    pid = fork();
    if (pid == 0) {
        traceme_stop();
        for (volatile int i = 0; i < 100; i++)
            ;
        _exit(0);
    }
    check("step: stop", stopped_with(pid, SIGSTOP));
    siginfo_t sinfo;
#if defined __riscv || defined __loongarch__ || defined __arm__ || defined __mips__   /* (none in the architecture; not done yet) */
    check("no single step: eio", ptrace(PTRACE_SINGLESTEP, pid, 0, 0) == -1 && errno == EIO);
    ptrace(PTRACE_CONT, pid, 0, 0);
#else
    unsigned long last = 0;
    int moved = 0, steps;
    for (steps = 0; steps < 20; steps++) {
        if (ptrace(PTRACE_SINGLESTEP, pid, 0, 0) != 0 || !stopped_with(pid, SIGTRAP))
            break;
        getregs(pid, &regs);
        moved += PC(regs) != last;
        last = PC(regs);
    }
    check("step siginfo", ptrace(PTRACE_GETSIGINFO, pid, 0, &sinfo) == 0 && sinfo.si_signo == SIGTRAP);
    check("single steps", steps == 20 && moved >= 10);
    check("step: eflags clean", getregs(pid, &regs) == 0);
#endif
    finish(pid, "step child", 0);

    /* a breakpoint, and signal-delivery-stops */
    pid = fork();
    if (pid == 0) {
        signal(SIGUSR1, on_usr);
        signal(SIGUSR2, on_usr);
        traceme_stop();
        __asm__ volatile(BRK_ASM);
        raise(SIGUSR1);                 /* suppressed */
        int a = handled;
        raise(SIGUSR1);                 /* turned into SIGUSR2 */
        _exit(a == 0 && handled == SIGUSR2 ? 0 : 1);
    }
    check("bp: stop", stopped_with(pid, SIGSTOP));
    ptrace(PTRACE_CONT, pid, 0, 0);
    check("int3", stopped_with(pid, SIGTRAP));
    getregs(pid, &regs);
    errno = 0;
    v = ptrace(PTRACE_PEEKTEXT, pid, (void *)(PC(regs) - BRK_PAST), 0);
    check("int3 rip", errno == 0 && ((unsigned long)v & BRK_MASK) == BRK);
    if (!BRK_PAST) {                    /* over it */
        PC(regs) += 4;
        setregs(pid, &regs);
    }
    ptrace(PTRACE_CONT, pid, 0, 0);
    check("usr1 stop", stopped_with(pid, SIGUSR1));
    check("usr1 siginfo", ptrace(PTRACE_GETSIGINFO, pid, 0, &sinfo) == 0 && sinfo.si_signo == SIGUSR1 &&
                          sinfo.si_pid == pid);
    ptrace(PTRACE_CONT, pid, 0, 0);     /* suppress */
    check("usr1 again", stopped_with(pid, SIGUSR1));
    ptrace(PTRACE_CONT, pid, 0, (void *)SIGUSR2);
    int got_st;
    check("substituted", waitpid(pid, &got_st, __WALL) == pid && WIFEXITED(got_st) &&
                         WEXITSTATUS(got_st) == 0);

    /* SEIZE: fork and exit events, INTERRUPT */
    int go[2];
    check("pipe", pipe(go) == 0);
    pid = fork();
    if (pid == 0) {
        char c;
        if (read(go[0], &c, 1) != 1)
            _exit(2);
        int g = (int)FORK; /* (the fork syscall itself, as pxx's library makes it: */
        if (g == 0)                     /* flags 0 had been reported as a clone, not a fork) */
            _exit(3);
        int gst;
        waitpid(g, &gst, 0);
        _exit(WIFEXITED(gst) && WEXITSTATUS(gst) == 3 ? 5 : 1);
    }
    check("seize", ptrace(PTRACE_SEIZE, pid, 0,
                          (void *)(PTRACE_O_TRACEFORK | PTRACE_O_TRACEEXIT)) == 0);
    usleep(50000);                      /* the child blocked in read: the interrupt ends that */
    check("interrupt", ptrace(PTRACE_INTERRUPT, pid, 0, 0) == 0);
    check("interrupt stop", waitpid(pid, &st, __WALL) == pid && WIFSTOPPED(st) &&
                            WSTOPSIG(st) == SIGTRAP && (st >> 16) == PTRACE_EVENT_STOP);
    ptrace(PTRACE_CONT, pid, 0, 0);
    check("go", write(go[1], "x", 1) == 1);
    check("fork event", waitpid(pid, &st, __WALL) == pid && WIFSTOPPED(st) &&
                        (st >> 8) == (SIGTRAP | (PTRACE_EVENT_FORK << 8)));
    unsigned long g = 0;
    check("eventmsg", ptrace(PTRACE_GETEVENTMSG, pid, 0, &g) == 0 && g > 0);
    check("grandchild stop", waitpid((int)g, &st, __WALL) == (int)g && WIFSTOPPED(st) &&
                             (st >> 16) == PTRACE_EVENT_STOP);
    ptrace(PTRACE_CONT, pid, 0, 0);
    ptrace(PTRACE_CONT, (int)g, 0, 0);
    int child_exit = 0, grand_exit = 0, gone = 0;
    while (gone < 2) {
        int w = waitpid(-1, &st, __WALL);
        if (w < 0)
            break;
        if (WIFSTOPPED(st) && (st >> 16) == PTRACE_EVENT_EXIT) {
            unsigned long code = 0;
            ptrace(PTRACE_GETEVENTMSG, w, 0, &code);
            if (w == pid)
                child_exit = WEXITSTATUS(code) == 5;
            else if (w == (int)g)
                grand_exit = WEXITSTATUS(code) == 3;
            ptrace(PTRACE_CONT, w, 0, 0);
        } else if (WIFSTOPPED(st)) {
            ptrace(PTRACE_CONT, w, 0, (void *)(long)(WSTOPSIG(st) == SIGCHLD ? SIGCHLD : 0));
        } else if (w == pid) {
            gone++;
            check("seized child exit", WIFEXITED(st) && WEXITSTATUS(st) == 5);
        } else {
            gone++;                     /* the grandchild, seen by its tracer */
        }
    }
    check("exit events", child_exit && grand_exit);

    /* attach to someone else's: refused for a non-child of another user is
       not testable as root; attach to oneself is */
    check("attach self", ptrace(PTRACE_ATTACH, getpid(), 0, 0) == -1 && errno == EPERM);

    /* an attach to a child stopped already (a group stop): it is in a
       ptrace-stop when the attach returns, so PEEKUSER works at once, not
       ESRCH (LTP's ptrace08, 10); a debug register twice, a kernel
       address EINVAL */
    {
        pid_t c = fork();
        if (c == 0) {
            raise(SIGSTOP);
            _exit(0);
        }
        int st;
        waitpid(c, &st, WUNTRACED);
        check("attach stopped", ptrace(PTRACE_ATTACH, c, 0, 0) == 0);
        errno = 0;
        ptrace(PTRACE_PEEKUSER, c, 0, 0);
        check("peek after attach to stopped", errno == 0);
#ifdef __x86_64__
        long dr0 = offsetof(struct user, u_debugreg[0]);
        check("dr0 once", ptrace(PTRACE_POKEUSER, c, dr0, 1) == 0);
        check("dr0 twice", ptrace(PTRACE_POKEUSER, c, dr0, 2) == 0 && ptrace(PTRACE_PEEKUSER, c, dr0, 0) == 2);
        errno = 0;
        check("dr0 kernel address EINVAL", ptrace(PTRACE_POKEUSER, c, dr0, 0xffff800000000000UL) == -1 && errno == EINVAL);
#endif
        check("detach", ptrace(PTRACE_DETACH, c, 0, 0) == 0);
        kill(c, SIGCONT);
        waitpid(c, &st, 0);
        check("stopped child ends", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }

    if (!bad)
        printf("ptracetest: ok\n");
    return bad;
}
