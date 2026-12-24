/* ntsock32: a 32-bit program's sockets under NOT's WoW64 (0200 child 5: AFD's structures with pointers and
   handles, i386's). Over 127.0.0.1: a listener, a client connected to it, the accepted socket; a send and a
   receive of two buffers (WSASend/WSARecv: the WSABUF arrays), a select with two sockets, an overlapped receive
   (its IO_STATUS_BLOCK32 written when it ends), a UDP datagram there and back (sendto/recvfrom's addresses).
   No C runtime: clang-cl /GS-, its own imports (rulswtest.sh). */

typedef unsigned long DWORD;
typedef void *HANDLE;
typedef unsigned int SOCKET;
typedef unsigned short WORD;

__declspec(dllimport) HANDLE __stdcall GetStdHandle(DWORD);
__declspec(dllimport) int __stdcall WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
__declspec(dllimport) void __stdcall ExitProcess(DWORD);
__declspec(dllimport) HANDLE __stdcall CreateEventW(void *, int, int, const unsigned short *);
__declspec(dllimport) DWORD __stdcall WaitForSingleObject(HANDLE, DWORD);

typedef struct { WORD wVersion, wHighVersion; char d[400]; } WSADATA;
struct in_addr4 { unsigned char b[4]; };
struct sockaddr_in4 { short family; unsigned short port; struct in_addr4 addr; char zero[8]; };
typedef struct { unsigned long len; char *buf; } WSABUF;
typedef struct { DWORD Internal, InternalHigh, Offset, OffsetHigh; HANDLE hEvent; } OVERLAPPED;
typedef struct { unsigned int fd_count; SOCKET fd_array[64]; } fd_set;
struct timeval { long tv_sec, tv_usec; };

__declspec(dllimport) int __stdcall WSAStartup(WORD, WSADATA *);
__declspec(dllimport) SOCKET __stdcall socket(int, int, int);
__declspec(dllimport) int __stdcall bind(SOCKET, const void *, int);
__declspec(dllimport) int __stdcall listen(SOCKET, int);
__declspec(dllimport) int __stdcall getsockname(SOCKET, void *, int *);
__declspec(dllimport) int __stdcall connect(SOCKET, const void *, int);
__declspec(dllimport) SOCKET __stdcall accept(SOCKET, void *, int *);
__declspec(dllimport) int __stdcall WSASend(SOCKET, WSABUF *, DWORD, DWORD *, DWORD, OVERLAPPED *, void *);
__declspec(dllimport) int __stdcall WSARecv(SOCKET, WSABUF *, DWORD, DWORD *, DWORD *, OVERLAPPED *, void *);
__declspec(dllimport) int __stdcall WSAGetOverlappedResult(SOCKET, OVERLAPPED *, DWORD *, int, DWORD *);
__declspec(dllimport) int __stdcall select(int, fd_set *, fd_set *, fd_set *, const struct timeval *);
__declspec(dllimport) int __stdcall send(SOCKET, const char *, int, int);
__declspec(dllimport) int __stdcall sendto(SOCKET, const char *, int, int, const void *, int);
__declspec(dllimport) int __stdcall recvfrom(SOCKET, char *, int, int, void *, int *);
__declspec(dllimport) int __stdcall WSAGetLastError(void);
__declspec(dllimport) int __stdcall closesocket(SOCKET);

/* (the compiler's own zeroing of the structures below calls memset: no C runtime, so here; volatile, or it would
   become a memset call itself) */
void *memset(void *d, int c, unsigned n)
{
    volatile unsigned char *p = d;
    while (n--)
        *p++ = (unsigned char)c;
    return d;
}

static void say_n(const char *m, DWORD l)
{
    DWORD n = 0;
    WriteFile(GetStdHandle((DWORD)-11), m, l, &n, 0);
}
#define say(m) say_n(m, sizeof m - 1)

static void hex(const char *m, unsigned l, DWORD v)
{
    char b[16];
    say_n(m, l);
    for (int i = 0; i < 8; i++)
        b[i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15];
    b[8] = '\n';
    say_n(b, 9);
}
#define fail(m, v) (hex("ntsock32: " m " failed: ", sizeof "ntsock32: " m " failed: " - 1, (DWORD)(v)), ExitProcess(1))

static int same(const char *a, const char *b, int n)
{
    for (int i = 0; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

void start(void)
{
    WSADATA wd;
    if (WSAStartup(0x0202, &wd))
        fail("WSAStartup", 0);
    struct sockaddr_in4 sa = { 2, 0, { { 127, 0, 0, 1 } }, { 0 } }, got;
    int len = sizeof got;
    SOCKET l = socket(2, 1, 6), cl = socket(2, 1, 6);
    if (l == (SOCKET)~0u || cl == (SOCKET)~0u)
        fail("socket", WSAGetLastError());
    if (bind(l, &sa, sizeof sa) || listen(l, 4) || getsockname(l, &got, &len))
        fail("listen", WSAGetLastError());
    if (connect(cl, &got, sizeof got))
        fail("connect", WSAGetLastError());
    SOCKET sv = accept(l, 0, 0);
    if (sv == (SOCKET)~0u)
        fail("accept", WSAGetLastError());
    say("ntsock32: connected\n");

    /* two buffers each way: the WSABUF arrays, 8 bytes an entry */
    char a1[] = "hello ", a2[] = "32-bit", r1[4], r2[16];
    WSABUF sb[2] = { { 6, a1 }, { 6, a2 } }, rb[2] = { { 4, r1 }, { 16, r2 } };
    DWORD sent = 0, recvd = 0, fl = 0;
    if (WSASend(cl, sb, 2, &sent, 0, 0, 0) || sent != 12)
        fail("WSASend", sent);
    if (WSARecv(sv, rb, 2, &recvd, &fl, 0, 0) || recvd != 12 || !same(r1, "hell", 4) || !same(r2, "o 32-bit", 8))
        fail("WSARecv", recvd);
    say("ntsock32: buffers ok\n");

    /* a select over two sockets, one of them readable */
    if (send(cl, "x", 1, 0) != 1)
        fail("send", WSAGetLastError());
    fd_set rs = { 2, { sv, l } };
    struct timeval tv = { 2, 0 };
    int n = select(0, &rs, 0, 0, &tv);
    if (n != 1 || rs.fd_count != 1 || rs.fd_array[0] != sv)
        fail("select", (DWORD)n | rs.fd_count << 8);
    char x;
    WSABUF xb = { 1, &x };
    fl = 0;
    if (WSARecv(sv, &xb, 1, &recvd, &fl, 0, 0) || recvd != 1 || x != 'x')
        fail("WSARecv x", recvd);
    say("ntsock32: select ok\n");

    /* an overlapped receive that waits: its status written when the data comes */
    OVERLAPPED ov = { 0, 0, 0, 0, CreateEventW(0, 1, 0, 0) };
    char ob[8];
    WSABUF obb = { 8, ob };
    fl = 0;
    int r = WSARecv(sv, &obb, 1, 0, &fl, &ov, 0);
    if (r && WSAGetLastError() != 997 /* WSA_IO_PENDING */)
        fail("overlapped WSARecv", WSAGetLastError());
    if (send(cl, "late", 4, 0) != 4)
        fail("send late", WSAGetLastError());
    if (WaitForSingleObject(ov.hEvent, 5000))
        fail("overlapped wait", 0);
    DWORD on = 0, of = 0;
    if (!WSAGetOverlappedResult(sv, &ov, &on, 0, &of) || on != 4 || !same(ob, "late", 4))
        fail("overlapped result", on | ov.Internal << 8);
    say("ntsock32: overlapped ok\n");

    /* UDP there and back: sendto's and recvfrom's addresses */
    SOCKET u1 = socket(2, 2, 17), u2 = socket(2, 2, 17);
    struct sockaddr_in4 ua = { 2, 0, { { 127, 0, 0, 1 } }, { 0 } }, ub, from;
    len = sizeof ub;
    if (bind(u1, &ua, sizeof ua) || getsockname(u1, &ub, &len))
        fail("udp bind", WSAGetLastError());
    if (sendto(u2, "dgram", 5, 0, &ub, sizeof ub) != 5)
        fail("sendto", WSAGetLastError());
    char db[16];
    int fl2 = sizeof from;
    n = recvfrom(u1, db, sizeof db, 0, &from, &fl2);
    if (n != 5 || !same(db, "dgram", 5) || fl2 != sizeof from || from.family != 2 || from.addr.b[0] != 127)
        fail("recvfrom", (DWORD)n);
    say("ntsock32: udp ok\n");
    closesocket(u1), closesocket(u2), closesocket(sv), closesocket(cl), closesocket(l);
    ExitProcess(0);
}
