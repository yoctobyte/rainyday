/* ntsock: Winsock under NOT (ticket 0084): ReactOS's ws2_32 and msafd over NOT's AFD (nt_afd.c), on the
   loopback: TCP (connect, accept, send, receive, shutdown), select and non-blocking sockets, a refused
   connection, UDP, WSAEventSelect, WSAAsyncSelect (msafd's thread and a completion port). Prints
   "ntsock: ... right" for each part that behaves as Windows does. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

static struct sockaddr_in loop_addr(int port)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return a;
}

/* a listener on 127.0.0.1, its port in *port */
static SOCKET listener(int *port)
{
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a = loop_addr(0);
    int n = sizeof a;
    if (s == INVALID_SOCKET || bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 5) ||
        getsockname(s, (struct sockaddr *)&a, &n)) {
        printf("ntsock: listener: error %d\n", WSAGetLastError());
        return INVALID_SOCKET;
    }
    *port = ntohs(a.sin_port);
    return s;
}

static int recv_all(SOCKET s, char *b, int n)
{
    int k = 0;
    while (k < n) {
        int r = recv(s, b + k, n - k, 0);
        if (r <= 0)
            return k;
        k += r;
    }
    return k;
}

static int tcp_port;
static int client_ok;

static DWORD WINAPI client(void *p)
{
    (void)p;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a = loop_addr(tcp_port);
    char b[64] = "";
    int c = connect(s, (struct sockaddr *)&a, sizeof a);
    int w = send(s, "hello", 5, 0);
    int r = recv_all(s, b, 10);
    int sh = shutdown(s, SD_SEND);
    int r2 = recv(s, b + 10, 10, 0);   /* (the server closed: 0) */
    printf("ntsock: client connect %d send %d recv %d \"%.10s\" shutdown %d end %d\n", c, w, r, b, sh, r2);
    client_ok = !c && w == 5 && r == 10 && !memcmp(b, "pong:hello", 10) && !sh && r2 == 0;
    closesocket(s);
    return 0;
}

static void tcp(void)
{
    SOCKET l = listener(&tcp_port);
    HANDLE t = CreateThread(0, 0, client, 0, 0, 0);
    struct sockaddr_in peer;
    int pl = sizeof peer;
    SOCKET a = accept(l, (struct sockaddr *)&peer, &pl);
    char b[16] = "";
    int r = a == INVALID_SOCKET ? -1 : recv_all(a, b, 5);
    int w = send(a, "pong:", 5, 0) + send(a, b, 5, 0);
    int r2 = recv(a, b + 5, 5, 0);      /* (the client's shutdown: 0) */
    int e2 = r2 < 0 ? WSAGetLastError() : 0;
    closesocket(a);
    WaitForSingleObject(t, 20000);
    closesocket(l);
    printf("ntsock: server accept %s:%d recv %d send %d end %d", inet_ntoa(peer.sin_addr), ntohs(peer.sin_port),
           r, w, r2);
    if (r2 < 0)
        printf(" (%d)", e2);
    printf("\n");
    if (a != INVALID_SOCKET && peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK) && r == 5 && !memcmp(b, "hello", 5) &&
        w == 10 && r2 == 0 && client_ok)
        printf("ntsock: tcp right\n");
}

static void nonblocking(void)
{
    int port;
    SOCKET l = listener(&port), s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    u_long one = 1, avail = 0;
    struct sockaddr_in a = loop_addr(port);
    ioctlsocket(s, FIONBIO, &one);
    int c = connect(s, (struct sockaddr *)&a, sizeof a), ce = WSAGetLastError();
    fd_set wf, rf;
    FD_ZERO(&wf);
    FD_SET(s, &wf);
    struct timeval tv = { 5, 0 }, zero = { 0, 0 };
    int sw = select(0, 0, &wf, 0, &tv), isw = FD_ISSET(s, &wf);
    SOCKET x = accept(l, 0, 0);
    char b[8];
    int r0 = recv(s, b, sizeof b, 0), r0e = WSAGetLastError();
    FD_ZERO(&rf);
    FD_SET(s, &rf);
    int s0 = select(0, &rf, 0, 0, &zero);
    send(x, "xyz", 3, 0);
    FD_ZERO(&rf);
    FD_SET(s, &rf);
    int sr = select(0, &rf, 0, 0, &tv), isr = FD_ISSET(s, &rf);
    Sleep(50);
    ioctlsocket(s, FIONREAD, &avail);
    int r = recv(s, b, sizeof b, 0);
    printf("ntsock: non-blocking connect %d (%d) select write %d %d, recv %d (%d), select %d, read %d %d, "
           "FIONREAD %lu, recv %d\n", c, ce, sw, isw, r0, r0e, s0, sr, isr, avail, r);
    if (c == SOCKET_ERROR && ce == WSAEWOULDBLOCK && sw == 1 && isw && x != INVALID_SOCKET && r0 == SOCKET_ERROR &&
        r0e == WSAEWOULDBLOCK && s0 == 0 && sr == 1 && isr && avail == 3 && r == 3 && !memcmp(b, "xyz", 3))
        printf("ntsock: select and non-blocking right\n");
    closesocket(x);
    closesocket(s);
    closesocket(l);
}

static void refused(void)
{
    int port;
    SOCKET l = listener(&port);
    closesocket(l);                     /* (its port: nobody listens now) */
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a = loop_addr(port);
    int c = connect(s, (struct sockaddr *)&a, sizeof a), e = WSAGetLastError();
    printf("ntsock: connect to a closed port %d, error %d\n", c, e);
    if (c == SOCKET_ERROR && e == WSAECONNREFUSED)
        printf("ntsock: refused right\n");
    closesocket(s);
}

static void udp(void)
{
    SOCKET u1 = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP), u2 = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a1 = loop_addr(0), a2 = loop_addr(0), from;
    int n = sizeof a1, fl = sizeof from;
    bind(u1, (struct sockaddr *)&a1, sizeof a1);
    getsockname(u1, (struct sockaddr *)&a1, &n);
    n = sizeof a2;
    bind(u2, (struct sockaddr *)&a2, sizeof a2);
    getsockname(u2, (struct sockaddr *)&a2, &n);
    int w = sendto(u1, "dgram", 5, 0, (struct sockaddr *)&a2, sizeof a2);
    char b[16];
    int r = recvfrom(u2, b, sizeof b, 0, (struct sockaddr *)&from, &fl);
    w += sendto(u2, "toolong", 7, 0, (struct sockaddr *)&a1, sizeof a1);
    int r2 = recv(u1, b + 8, 3, 0), e2 = WSAGetLastError();    /* (a datagram longer than the buffer) */
    printf("ntsock: udp send %d recv %d from %s:%d (sender's port %d), short buffer %d (%d)\n", w, r,
           inet_ntoa(from.sin_addr), ntohs(from.sin_port), ntohs(a1.sin_port), r2, e2);
    if (w == 12 && r == 5 && !memcmp(b, "dgram", 5) && fl == sizeof from && from.sin_port == a1.sin_port &&
        r2 == SOCKET_ERROR && e2 == WSAEMSGSIZE)
        printf("ntsock: udp right\n");
    closesocket(u1);
    closesocket(u2);
}

static void event_select(void)
{
    int port;
    SOCKET l = listener(&port), c = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a = loop_addr(port);
    connect(c, (struct sockaddr *)&a, sizeof a);
    SOCKET s = accept(l, 0, 0);
    WSAEVENT ev = WSACreateEvent();
    WSANETWORKEVENTS ne;
    int es = WSAEventSelect(s, ev, FD_READ | FD_CLOSE);
    DWORD w0 = WaitForSingleObject(ev, 100);   /* (nothing yet) */
    send(c, "e", 1, 0);
    DWORD w1 = WaitForSingleObject(ev, 5000);
    int e1 = WSAEnumNetworkEvents(s, ev, &ne);
    long got1 = ne.lNetworkEvents;
    char b[4];
    int r = recv(s, b, sizeof b, 0);
    closesocket(c);
    DWORD w2 = WaitForSingleObject(ev, 5000);
    memset(&ne, 0, sizeof ne);
    int e2 = WSAEnumNetworkEvents(s, ev, &ne);
    printf("ntsock: event select %d, waits %lu %lu %lu, events %#lx then %#lx (close error %d), recv %d\n", es,
           w0, w1, w2, got1, ne.lNetworkEvents, ne.iErrorCode[FD_CLOSE_BIT], r);
    if (!es && w0 == WAIT_TIMEOUT && w1 == 0 && !e1 && (got1 & FD_READ) && r == 1 && w2 == 0 && !e2 &&
        (ne.lNetworkEvents & FD_CLOSE) && !ne.iErrorCode[FD_CLOSE_BIT])
        printf("ntsock: event select right\n");
    WSACloseEvent(ev);
    closesocket(s);
    closesocket(l);
}

#define WM_LISTENER (WM_USER + 1)
#define WM_CONN (WM_USER + 2)
static long async_seen[2];

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_LISTENER || m == WM_CONN) {
        async_seen[m - WM_LISTENER] |= WSAGETSELECTEVENT(lp);
        if (WSAGETSELECTERROR(lp))
            printf("ntsock: async select: event %#x error %d\n", WSAGETSELECTEVENT(lp), WSAGETSELECTERROR(lp));
        return 0;
    }
    return DefWindowProcA(h, m, wp, lp);
}

/* messages till want is in async_seen[i], at most ms */
static int pump(int i, long want, DWORD ms)
{
    DWORD end = GetTickCount() + ms;
    MSG msg;
    while ((async_seen[i] & want) != want && (LONG)(end - GetTickCount()) > 0) {
        MsgWaitForMultipleObjects(0, 0, FALSE, 50, QS_ALLINPUT);
        while (PeekMessageA(&msg, 0, 0, 0, PM_REMOVE))
            DispatchMessageA(&msg);
    }
    return (async_seen[i] & want) == want;
}

static void async_select(void)
{
    WNDCLASSA wc = { 0 };
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleA(0);
    wc.lpszClassName = "ntsock";
    RegisterClassA(&wc);
    HWND h = CreateWindowA("ntsock", "ntsock", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, 0, 0, wc.hInstance, 0);
    int port;
    SOCKET l = listener(&port), c = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int a1 = WSAAsyncSelect(l, h, WM_LISTENER, FD_ACCEPT);
    struct sockaddr_in a = loop_addr(port);
    int cc = connect(c, (struct sockaddr *)&a, sizeof a);
    int acc = pump(0, FD_ACCEPT, 5000);
    SOCKET s = accept(l, 0, 0);
    int a2 = WSAAsyncSelect(s, h, WM_CONN, FD_READ | FD_CLOSE);
    send(c, "q", 1, 0);
    int rd = pump(1, FD_READ, 5000);
    char b[4];
    int r = recv(s, b, sizeof b, 0);
    closesocket(c);
    int cl = pump(1, FD_CLOSE, 5000);
    printf("ntsock: async select %d %d, connect %d, accept seen %d, read seen %d (recv %d), close seen %d\n", a1, a2,
           cc, acc, rd, r, cl);
    if (!a1 && !a2 && !cc && acc && s != INVALID_SOCKET && rd && r == 1 && cl)
        printf("ntsock: async select right\n");
    closesocket(s);
    closesocket(l);
    DestroyWindow(h);
}

/* names: numeric ones as getaddrinfo, getnameinfo and WSAAddressToString give them back */
static void names(void)
{
    struct addrinfo hints, *ai = 0;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_CANONNAME;
    int g = getaddrinfo("127.0.0.1", "23", &hints, &ai);
    char host[64] = "", str[64] = "";
    DWORD sl = sizeof str;
    int n = -1, w = -1;
    if (!g && ai) {
        n = getnameinfo(ai->ai_addr, (socklen_t)ai->ai_addrlen, host, sizeof host, 0, 0, NI_NUMERICHOST);
        w = WSAAddressToStringA(ai->ai_addr, (DWORD)ai->ai_addrlen, 0, str, &sl);
    }
    printf("ntsock: getaddrinfo %d, family %d, canonical \"%s\", getnameinfo %d \"%s\", WSAAddressToString %d \"%s\"\n",
           g, ai ? ai->ai_family : -1, ai && ai->ai_canonname ? ai->ai_canonname : "(none)", n, host, w, str);
    if (!g && ai && ai->ai_family == AF_INET && !n && !strcmp(host, "127.0.0.1") && !w && !strcmp(str, "127.0.0.1:23") &&
        (!ai->ai_canonname || !strcmp(ai->ai_canonname, "127.0.0.1")))
        printf("ntsock: names right\n");
    if (ai)
        freeaddrinfo(ai);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    WSADATA wd;
    int e = WSAStartup(MAKEWORD(2, 2), &wd);
    printf("ntsock: WSAStartup %d, version %#x, \"%s\"\n", e, wd.wVersion, e ? "" : wd.szDescription);
    if (e)
        return 1;
    const char *only = argc > 1 ? argv[1] : "";
    if (!*only || !strcmp(only, "tcp"))
        tcp();
    if (!*only || !strcmp(only, "nb"))
        nonblocking();
    if (!*only || !strcmp(only, "refused"))
        refused();
    if (!*only || !strcmp(only, "udp"))
        udp();
    if (!*only || !strcmp(only, "event"))
        event_select();
    if (!*only || !strcmp(only, "async"))
        async_select();
    if (!*only || !strcmp(only, "names"))
        names();
    WSACleanup();
    printf("ntsock: done\n");
    return 0;
}
