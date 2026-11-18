/* Rainyday on the ESP32-S3 (ticket 0014): initramfs files read in place from
   flash, and copied to RAM when they change. /data (any text over 4 KiB
   starting with "/*") is read, written at its start and in its second page,
   truncated, and read again; /init2 (another file of the archive) still
   runs afterwards. Build: tools/esp32-exec.sh init=tests/xtensa/romfile.c
   init2=tests/xtensa/hello.c data=FILE, FILE a copy of kernel/fs/ramfs.c
   under a name not ending in .c (esp32-exec.sh builds .c files) */
#define NR_close 9
#define NR_read 12
#define NR_write 13
#define NR_lseek 15
#define NR_ftruncate 23
#define NR_clone 116
#define NR_execve 117
#define NR_exit 118
#define NR_wait4 121
#define NR_openat 288

static long sc(long n, long a, long b, long c, long d)
{
    register long a2 __asm__("a2") = n;
    register long a6 __asm__("a6") = a;
    register long a3 __asm__("a3") = b;
    register long a4 __asm__("a4") = c;
    register long a5 __asm__("a5") = d;
    __asm__ volatile("syscall" : "+r"(a2) : "r"(a6), "r"(a3), "r"(a4), "r"(a5) : "memory");
    return a2;
}

static void say(const char *s)
{
    long n = 0;
    while (s[n])
        n++;
    sc(NR_write, 1, (long)s, n, 0);
}

static int bad;

static void check(int ok, const char *what)
{
    if (!ok) {
        say("romfile: FAILED: ");
        say(what);
        say("\n");
        bad = 1;
    }
}

static char buf[8192];

void _start(void)
{
    long fd = sc(NR_openat, -100, (long)"/data", 2, 0);   /* O_RDWR */
    check(fd >= 0, "open /data read-write");
    long size = sc(NR_read, fd, (long)buf, sizeof buf, 0);
    check(size > 4096 && buf[0] == '/' && buf[1] == '*', "read it (in place)");
    char second = buf[4100];
    sc(NR_lseek, fd, 0, 0, 0);
    check(sc(NR_write, fd, (long)"XY", 2, 0) == 2, "write at the start");
    sc(NR_lseek, fd, 4100, 0, 0);
    check(sc(NR_write, fd, (long)"Z", 1, 0) == 1, "write in the second page");
    sc(NR_lseek, fd, 0, 0, 0);
    long n = sc(NR_read, fd, (long)buf, sizeof buf, 0);
    check(n == size && buf[0] == 'X' && buf[1] == 'Y' && buf[2] == ' ' && buf[4100] == 'Z' &&
          buf[4101] != 0, "the changes, and the rest as it was");
    check(second != 'Z', "(the test changes a byte)");
    check(sc(NR_ftruncate, fd, 3, 0, 0) == 0, "ftruncate to 3");
    check(sc(NR_ftruncate, fd, 5000, 0, 0) == 0, "and back to 5000");
    sc(NR_lseek, fd, 0, 0, 0);
    n = sc(NR_read, fd, (long)buf, sizeof buf, 0);
    int zeros = 1;
    for (long i = 3; i < 5000; i++)
        zeros &= buf[i] == 0;
    check(n == 5000 && buf[0] == 'X' && zeros, "past the cut: zeros");
    sc(NR_close, fd, 0, 0, 0);

    long pid = sc(NR_clone, 0x4100 | 17, 0, 0, 0);
    if (pid == 0) {
        char *av[] = { (char *)"/init2", 0 };
        char *ev[] = { 0 };
        sc(NR_execve, (long)"/init2", (long)av, (long)ev, 0);
        sc(NR_exit, 127, 0, 0, 0);
    }
    int status = -1;
    sc(NR_wait4, pid, (long)&status, 0, 0);
    check(status == 0, "/init2 (in place) still runs");
    say(bad ? "romfile: FAILED\n" : "romfile: ok\n");
    sc(NR_exit, 0, 0, 0, 0);
}
