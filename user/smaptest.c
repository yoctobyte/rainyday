/* Rainyday: SMAP and SMEP stop the kernel at user memory (ticket 0030).
   With selftest.probe=1 the kernel has /proc/sys/debug/probe: "smap ADDR"
   makes it read a user address the way a bug would (not through its copy
   routines), "smep ADDR" makes it call one. With the protection on, each
   faults and the process that asked is killed (SIGSEGV); with it off the
   probe says ENODEV (and smep then never calls anything). Cases, each in a
   child:
     smap      a read of the child's own buffer
     smap AC   the same, with RFLAGS.AC set by the program just before the
               syscall (AC is what opens user memory to the kernel under
               SMAP: the syscall entry must clear it)
     smep      a call of a page of the child's holding a ret
   On the other arches what does the same there: PAN and PXN (ARM; domains on
   ARMv6), SUM (RISC-V), the radix tables' keys (POWER); no "smap AC".
   A CPU without SMAP (or SMEP) prints so and passes that case: run under
   QEMU's -cpu max (TCG) to see both. No probe file: nothing to test.
   Prints "smaptest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define PROBE "/proc/sys/debug/probe"

static int bad;
static char note[128];

/* the probe's write, by a raw syscall; with ac, RFLAGS.AC set just before */
static long probe(const char *text, int ac)
{
    int fd = open(PROBE, O_WRONLY);
    if (fd < 0)
        return -errno;
    long r, n = (long)strlen(text);
    if (ac) {
#ifdef __x86_64__
        __asm__ volatile ("pushfq; orq $0x40000, (%%rsp); popfq; syscall"
                          : "=a"(r) : "0"((long)SYS_write), "D"((long)fd), "S"(text), "d"(n)
                          : "rcx", "r11", "memory");
#elif defined __i386__
        __asm__ volatile ("pushfl; orl $0x40000, (%%esp); popfl; int $0x80"
                          : "=a"(r) : "0"((long)SYS_write), "b"((long)fd), "c"(text), "d"(n) : "memory");
#else
        r = -ENODEV;
#endif
    } else {
        r = syscall(SYS_write, fd, text, n);
        if (r < 0)
            r = -errno;
    }
    close(fd);
    return r;
}

/* a child asks for the probe at addr; it must die of SIGSEGV, or the
   protection is off here (ENODEV) */
static void one(const char *what, const char *kind, void *addr, int ac)
{
    pid_t kid = fork();
    if (kid == 0) {
        char text[64];
        snprintf(text, sizeof text, "%s %lx\n", kind, (unsigned long)addr);
        long r = probe(text, ac);
        _exit(r == -ENODEV ? 3 : 4);
    }
    int st;
    waitpid(kid, &st, 0);
    if (WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV)
        return;
    if (WIFEXITED(st) && WEXITSTATUS(st) == 3) {
        snprintf(note + strlen(note), sizeof note - strlen(note), "%s%s off", note[0] ? ", " : " (", kind);
        return;
    }
    printf("smaptest: FAIL %s: the kernel touched user memory unstopped (status %#x)\n", what, st);
    bad = 1;
}

int main(void)
{
    if (access(PROBE, W_OK) != 0) {
        printf("smaptest: ok (no %s: boot with selftest.probe=1)\n", PROBE);
        return 0;
    }
    static char buf[64] = "user data";
    one("smap", "smap", buf, 0);
#if defined __x86_64__ || defined __i386__
    if (!strstr(note, "smap off"))
        one("smap with AC set", "smap", buf, 1);
    static const unsigned char ret[] = { 0xC3 };
#elif defined __aarch64__
    static const unsigned int ret[] = { 0xD65F03C0 };
#elif defined __arm__
    static const unsigned int ret[] = { 0xE12FFF1E };
#elif defined __riscv
    static const unsigned int ret[] = { 0x00008067 };
#elif defined __loongarch__
    static const unsigned int ret[] = { 0x4C000020 };
#elif defined __powerpc__
    static const unsigned int ret[] = { 0x4E800020 };
#elif defined __s390x__
    static const unsigned short ret[] = { 0x07FE };
#elif defined __mips__
    static const unsigned int ret[] = { 0x03E00008, 0 };
#endif
    unsigned char *code = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED) {
        printf("smaptest: FAIL mmap (errno %d)\n", errno);
        return 1;
    }
    memcpy(code, ret, sizeof ret);
    __builtin___clear_cache((char *)code, (char *)code + sizeof ret);
    one("smep", "smep", code, 0);
    if (bad)
        return 1;
    printf("smaptest: ok%s%s\n", note, note[0] ? ")" : "");
    return 0;
}
