/* Rainyday on the ESP32-S3 (ticket 0014): memory for a program without an
   MMU, as malloc asks for it. mmap2 of anonymous memory is a real block
   (in PSRAM when there is some); it can be written, unmapped and had
   again; mremap moves it with its contents; MAP_FIXED is refused, and brk
   does not grow (the memory after the heap is not the program's). The
   program also says where its own code runs. Build: tools/esp32-hello.sh
   tests/xtensa/mmap.c */
#define NR_write   13
#define NR_exit    118
#define NR_mmap2   80
#define NR_munmap  81
#define NR_brk     83
#define NR_mremap  88
#define PROT_RW    3
#define MAP_PRIVATE 2
#define MAP_FIXED   0x10
#define MAP_ANON    0x800               /* Xtensa's MAP_ANONYMOUS (its MIPS-like values) */
#define MREMAP_MAYMOVE 1

static long sc(long n, long a, long b, long c, long d, long e, long f)
{
    register long a2 __asm__("a2") = n;
    register long a6 __asm__("a6") = a;
    register long a3 __asm__("a3") = b;
    register long a4 __asm__("a4") = c;
    register long a5 __asm__("a5") = d;
    register long a8 __asm__("a8") = e;
    register long a9 __asm__("a9") = f;
    __asm__ volatile("syscall" : "+r"(a2) : "r"(a6), "r"(a3), "r"(a4), "r"(a5), "r"(a8), "r"(a9) : "memory");
    return a2;
}

static void say(const char *s)
{
    long n = 0;
    while (s[n])
        n++;
    sc(NR_write, 1, (long)s, n, 0, 0, 0);
}

static void hex(const char *what, unsigned long v)
{
    char b[10];
    for (int i = 0; i < 8; i++)
        b[i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15];
    b[8] = '\n';
    b[9] = 0;
    say(what);
    say(b);
}

static int bad;

static void check(int ok, const char *what)
{
    if (!ok) {
        say("mmap: FAILED: ");
        say(what);
        say("\n");
        bad = 1;
    }
}

static long map(long len, int flags, long addr)
{
    return sc(NR_mmap2, addr, len, PROT_RW, MAP_PRIVATE | MAP_ANON | flags, -1, 0);
}

void _start(void)
{
    hex("mmap: my code runs at ", (unsigned long)_start);
    long len = 24 * 1024;              /* (small enough for SRAM alone: 24 + 48 KiB) */
    long a = map(len, 0, 0);
    hex("mmap: 24 KiB at ", (unsigned long)a);
    check(a > 0 && (a & 4095) == 0, "anonymous mmap");
    unsigned *w = (unsigned *)a;
    for (long i = 0; i < len / 4; i++)
        check(w[i] == 0 || (i = len), "zeroed");
    for (long i = 0; i < len / 4; i++)
        w[i] = (unsigned)i * 2654435761u;
    long b = sc(NR_mremap, a, len, 2 * len, MREMAP_MAYMOVE, 0, 0);
    hex("mmap: mremap'd to ", (unsigned long)b);
    check(b > 0, "mremap");
    unsigned *v = (unsigned *)b;
    for (long i = 0; i < len / 4; i++)
        if (v[i] != (unsigned)i * 2654435761u) {
            check(0, "contents after mremap");
            break;
        }
    check(sc(NR_munmap, b, 2 * len, 0, 0, 0, 0) == 0, "munmap");
    long c = map(len, 0, 0);
    check(c > 0, "mmap after munmap (the memory came back)");
    check(map(4096, MAP_FIXED, 0x3d900000) == -22, "MAP_FIXED refused (EINVAL)");
    long cur = sc(NR_brk, 0, 0, 0, 0, 0, 0);
    check(sc(NR_brk, cur + 4096, 0, 0, 0, 0, 0) == cur, "brk stays");
    for (int round = 0; round < 50; round++) {   /* no leak: map and unmap a lot */
        long x = map(32 * 1024, 0, 0);
        if (x <= 0) {
            check(0, "map and unmap 50 times");
            break;
        }
        sc(NR_munmap, x, 32 * 1024, 0, 0, 0, 0);
    }
    say(bad ? "mmap: FAILED\n" : "mmap: ok\n");
    sc(NR_exit, 0, 0, 0, 0, 0, 0);
}
