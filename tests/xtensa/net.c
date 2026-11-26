/* Rainyday on the ESP32-S3 (ticket 0068): the network through QEMU's
   openeth (-nic user,model=open_eth): a TCP connection to the host
   (10.0.2.2, QEMU's user network), a request sent, the reply read to the
   end; then a UDP datagram to the host and its echo. The host side is
   tools/esp32test.sh's, on the host's loopback: TCP 47071 answers with
   more than a segment ending in "RAINYDAY-NET", UDP 47072 echoes a
   datagram in capitals. */
#define NR_close 9
#define NR_write 13
#define NR_socket 96
#define NR_connect 101
#define NR_sendto 110
#define NR_recvfrom 111
#define NR_exit 118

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

static long slen(const char *s)
{
    long n = 0;
    while (s[n])
        n++;
    return n;
}

static void say(const char *s) { sc(NR_write, 1, (long)s, slen(s), 0, 0, 0); }

static int bad;

static void check(int ok, const char *what)
{
    if (!ok) {
        say("net: FAILED: ");
        say(what);
        say("\n");
        bad = 1;
    }
}

static int has(const char *b, long n, const char *w)
{
    long k = slen(w);
    for (long i = 0; i + k <= n; i++) {
        long j = 0;
        while (j < k && b[i + j] == w[j])
            j++;
        if (j == k)
            return 1;
    }
    return 0;
}

struct sin { unsigned short family, port; unsigned char addr[4]; unsigned char zero[8]; };

static char buf[2048];
#define PORT(p) (unsigned short)((p) >> 8 | ((p) & 255) << 8)
static struct sin host = { 2, PORT(47071), { 10, 0, 2, 2 }, { 0 } };
static struct sin echo = { 2, PORT(47072), { 10, 0, 2, 2 }, { 0 } };

void _start(void)
{
    long s = sc(NR_socket, 2, 1, 0, 0, 0, 0);           /* AF_INET, SOCK_STREAM */
    check(s >= 0, "socket");
    long r = sc(NR_connect, s, (long)&host, sizeof host, 0, 0, 0);
    check(r == 0, "connect to 10.0.2.2:47071");
    static const char req[] = "GET /net HTTP/1.0\r\n\r\n";
    check(sc(NR_sendto, s, (long)req, sizeof req - 1, 0, 0, 0) == sizeof req - 1, "send the request");
    long got = 0, n;
    while (got < (long)sizeof buf && (n = sc(NR_recvfrom, s, (long)buf + got, sizeof buf - got, 0, 0, 0)) > 0)
        got += n;
    check(has(buf, got, "RAINYDAY-NET"), "the reply (RAINYDAY-NET) read to its end");
    sc(NR_close, s, 0, 0, 0, 0, 0);
    if (!bad)
        say("net: TCP to the host ok\n");

    long u = sc(NR_socket, 2, 2, 0, 0, 0, 0);           /* SOCK_DGRAM */
    check(u >= 0, "socket (UDP)");
    static const char ping[] = "rainyday-udp";
    check(sc(NR_sendto, u, (long)ping, sizeof ping - 1, 0, (long)&echo, sizeof echo) == sizeof ping - 1, "sendto");
    n = sc(NR_recvfrom, u, (long)buf, sizeof buf, 0, 0, 0);
    check(n == sizeof ping - 1 && has(buf, n, "RAINYDAY-UDP"), "the datagram's echo");
    say(bad ? "net: FAILED\n" : "net: ok\n");
    sc(NR_exit, 0, 0, 0, 0, 0, 0);
}
