/* Rainyday: the dynamic linker a program names (PT_INTERP) is a file its
   user must be allowed to run (kernel/elf.c). Any file can be named there,
   one only root may read too: loaded, its bytes would be the user's to
   see. Two ELF files made here, one naming the other; the user (1000)
   runs the first under ptrace and looks at the second's text. Root.
   "interptest: ok". The same on Linux. */
#define _GNU_SOURCE
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mount.h>
#include <sys/ptrace.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
#define CHECK(c, ...) do { if (!(c)) { printf("interptest: FAIL " __VA_ARGS__); printf("\n"); bad = 1; } } while (0)

#define LD_AT   0x10000000ul
#define PROG_AT 0x20000000ul
#define TEXT    1024
static const char secret[32] = "only for who may read it";

/* an ELF file at a fixed address, one segment, all of it; interp: what it names */
static void elf(const char *path, unsigned long at, const char *interp)
{
    static union { char b[4096]; ElfW(Ehdr) h; } u;
    ElfW(Ehdr) me;
    memset(&u, 0, sizeof u);
    int fd = open("/proc/self/exe", O_RDONLY);
    if (read(fd, &me, sizeof me) != sizeof me)
        CHECK(0, "its own header");
    close(fd);
    memcpy(u.h.e_ident, me.e_ident, EI_NIDENT);
    u.h.e_type = ET_EXEC, u.h.e_machine = me.e_machine, u.h.e_version = 1, u.h.e_flags = me.e_flags;
    u.h.e_entry = at + TEXT, u.h.e_phoff = sizeof u.h, u.h.e_ehsize = sizeof u.h;
    u.h.e_phentsize = sizeof(ElfW(Phdr)), u.h.e_phnum = interp ? 2 : 1;
    ElfW(Phdr) *p = (void *)(u.b + sizeof u.h);
    if (interp) {
        strcpy(u.b + 512, interp);
        p->p_type = PT_INTERP, p->p_flags = PF_R, p->p_offset = 512, p->p_vaddr = p->p_paddr = at + 512;
        p->p_filesz = p->p_memsz = strlen(interp) + 1, p->p_align = 1;
        p++;
    }
    p->p_type = PT_LOAD, p->p_flags = PF_R | PF_X, p->p_vaddr = p->p_paddr = at;
    p->p_filesz = p->p_memsz = sizeof u.b, p->p_align = 0x10000;
    memcpy(u.b + TEXT, secret, sizeof secret);
    unlink(path);
    fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0755);
    CHECK(write(fd, u.b, sizeof u.b) == sizeof u.b, "%s made", path);
    close(fd);
    chmod(path, 0755);
}

enum { SEEN = 1000, HIDDEN = 1001 };

/* the user runs prog: its errno, or whether its dynamic linker's text is seen */
static int run(const char *prog)
{
    int st, p[2], got = -1;
    if (pipe(p) < 0)
        return -1;
    pid_t pid = fork();
    if (pid == 0) {
        if (setgid(1000) < 0 || setuid(1000) < 0)
            _exit(1);
        pid_t t = fork();
        if (t == 0) {
            ptrace(PTRACE_TRACEME, 0, 0, 0);
            execl(prog, prog, (char *)0);
            _exit(errno);
        }
        waitpid(t, &st, 0);
        if (WIFSTOPPED(st)) {           /* (before its first instruction) */
            long want;
            memcpy(&want, secret, sizeof want);
            errno = 0;
            long w = ptrace(PTRACE_PEEKDATA, t, (void *)(LD_AT + TEXT), 0);
            got = errno == 0 && w == want ? SEEN : HIDDEN;
            kill(t, SIGKILL);
            waitpid(t, &st, 0);
        } else if (WIFEXITED(st)) {
            got = WEXITSTATUS(st);
        }
        if (write(p[1], &got, sizeof got) != sizeof got)
            _exit(1);
        _exit(0);
    }
    close(p[1]);
    if (read(p[0], &got, sizeof got) != sizeof got)
        got = -2;
    close(p[0]);
    waitpid(pid, &st, 0);
    return got;
}

int main(void)
{
    char dir[] = "/tmp/interptestXXXXXX", ld[64];
    int r;
    mkdir("/tmp", 0777);
    if (!mkdtemp(dir) || chdir(dir) < 0) {
        perror("interptest: a directory");
        return 1;
    }
    chmod(dir, 0755);
    snprintf(ld, sizeof ld, "%s/ld", dir);
    elf("ld", LD_AT, 0);
    elf("prog", PROG_AT, ld);
    r = run("./prog");
    CHECK(r == SEEN, "one that may be read: %d", r);
    chmod("ld", 0711);
    r = run("./prog");
    CHECK(r == HIDDEN, "one that may be run and not read is seen: %d", r);
    chmod("ld", 0700);
    r = run("./prog");
    CHECK(r == EACCES, "root's own: %d, not EACCES", r);
    chmod("ld", 0644);
    r = run("./prog");
    CHECK(r == EACCES, "one that is no program: %d, not EACCES", r);
    chmod("ld", 0755);
    int fd = open("ld", O_WRONLY);
    r = run("./prog");
    CHECK(r == ETXTBSY, "one open for writing: %d, not ETXTBSY", r);
    close(fd);
    unlink("ld");
    r = run("./prog");
    CHECK(r == ENOENT, "none: %d, not ENOENT", r);
    mkfifo("ld", 0777);
    chmod("ld", 0777);
    r = run("./prog");
    CHECK(r == EACCES, "a FIFO: %d, not EACCES", r);
    unlink("ld");
    mkdir("ld", 0755);
    CHECK(mount("t", "ld", "tmpfs", MS_NOEXEC, "mode=755") == 0, "a noexec mount");
    elf("ld/ld", LD_AT, 0);
    snprintf(ld, sizeof ld, "%s/ld/ld", dir);
    elf("prog", PROG_AT, ld);
    r = run("./prog");
    CHECK(r == EACCES, "one on a noexec mount: %d, not EACCES", r);
    umount("ld");
    rmdir("ld");
    elf("ld", LD_AT, 0);
    elf("prog", PROG_AT, "ld");
    r = run("./prog");
    CHECK(r == SEEN, "a relative name, from the current directory: %d", r);
    unlink("ld");
    unlink("prog");
    if (chdir("/") == 0)
        rmdir(dir);
    if (!bad)
        printf("interptest: ok\n");
    return bad;
}
