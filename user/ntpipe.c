/* ntpipe: pipes under NOT (ticket 0084): CreatePipe's; a message pipe served by a thread (ConnectNamedPipe,
   WaitNamedPipe, TransactNamedPipe, message bounds, DisconnectNamedPipe); overlapped ConnectNamedPipe and
   ReadFile. Prints "ntpipe: ... right" for each part that behaves as Windows does. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

#define NAME L"\\\\.\\pipe\\notpipe"
#define NAME2 L"\\\\.\\pipe\\notpipe-overlapped"

static HANDLE srv;

static DWORD WINAPI server(void *p)
{
    (void)p;
    DWORD n;
    char buf[64];
    BOOL c = ConnectNamedPipe(srv, 0) || GetLastError() == ERROR_PIPE_CONNECTED;
    BOOL r = ReadFile(srv, buf, sizeof buf, &n, 0);     /* "ping": answered "pong:ping" */
    char ans[64];
    int an = snprintf(ans, sizeof ans, "pong:%.*s", (int)n, buf);
    BOOL w = WriteFile(srv, ans, (DWORD)an, &n, 0);
    BOOL w2 = WriteFile(srv, "ab", 2, &n, 0) && WriteFile(srv, "cde", 3, &n, 0);
    BOOL r2 = ReadFile(srv, buf, sizeof buf, &n, 0);    /* (the client's "bye") */
    printf("ntpipe: server connect %d read %d write %d %d bye %d\n", c, r, w, w2, r2 && n == 3);
    DisconnectNamedPipe(srv);
    return 0;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    char buf[64];
    DWORD n = 0, avail = 0;
    /* CreatePipe: bytes written read back; after the writer closes, ERROR_BROKEN_PIPE */
    HANDLE r, w;
    BOOL cp = CreatePipe(&r, &w, 0, 0);
    BOOL wr = cp && WriteFile(w, "hello", 5, &n, 0);
    BOOL pk = cp && PeekNamedPipe(r, 0, 0, 0, &avail, 0);
    memset(buf, 0, sizeof buf);
    BOOL rd = cp && ReadFile(r, buf, sizeof buf, &n, 0);
    CloseHandle(w);
    BOOL rd2 = ReadFile(r, buf + 10, 10, &n, 0);
    DWORD e2 = GetLastError();
    CloseHandle(r);
    printf("ntpipe: anonymous %d %d peek %d %lu read %d %s; after close %d %lu\n", cp, wr, pk, avail, rd, buf, rd2, e2);
    if (cp && wr && pk && avail == 5 && rd && !strcmp(buf, "hello") && !rd2 && e2 == ERROR_BROKEN_PIPE)
        printf("ntpipe: anonymous pipe right\n");

    /* a message pipe, its server a thread */
    srv = CreateNamedPipeW(NAME, PIPE_ACCESS_DUPLEX, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, 1, 4096, 4096,
                           0, 0);
    HANDLE t = srv != INVALID_HANDLE_VALUE ? CreateThread(0, 0, server, 0, 0, 0) : 0;
    BOOL wt = WaitNamedPipeW(NAME, 2000);
    HANDLE c = CreateFileW(NAME, GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    HANDLE busy = CreateFileW(NAME, GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);   /* (its one instance taken) */
    DWORD busy_err = GetLastError();
    DWORD mode = PIPE_READMODE_MESSAGE;
    BOOL sm = SetNamedPipeHandleState(c, &mode, 0, 0);
    memset(buf, 0, sizeof buf);
    BOOL tr = TransactNamedPipe(c, "ping", 4, buf, sizeof buf, &n, 0);
    char one[8] = { 0 }, two[8] = { 0 }, three[8] = { 0 };
    DWORD n1 = 0, n2 = 0, n3 = 0;
    BOOL m1 = ReadFile(c, one, sizeof one, &n1, 0);
    BOOL m2 = ReadFile(c, two, 2, &n2, 0);
    DWORD more = GetLastError();
    BOOL m3 = ReadFile(c, three, sizeof three, &n3, 0);
    DWORD wn;
    WriteFile(c, "bye", 3, &wn, 0);
    if (t)
        WaitForSingleObject(t, 5000);
    BOOL after = ReadFile(c, three, sizeof three, &n3, 0);     /* (the server disconnected it) */
    DWORD after_err = GetLastError();
    CloseHandle(c);
    CloseHandle(srv);
    printf("ntpipe: message pipe wait %d busy %d (%lu) state %d transact %d %s; reads %d %s, %d %s (%lu), %d %s; after %d %lu\n",
           wt, busy == INVALID_HANDLE_VALUE, busy_err, sm, tr, buf, m1, one, m2, two, more, m3, three, after, after_err);
    if (wt && busy == INVALID_HANDLE_VALUE && busy_err == ERROR_PIPE_BUSY && sm && tr && !strcmp(buf, "pong:ping") && m1 &&
        !strcmp(one, "ab") && !m2 && more == ERROR_MORE_DATA && !strcmp(two, "cd") && m3 && !strcmp(three, "e") && !after &&
        after_err == ERROR_PIPE_NOT_CONNECTED)
        printf("ntpipe: message pipe right\n");

    /* overlapped: ConnectNamedPipe pending until a client comes; a read pending until data comes */
    HANDLE s2 = CreateNamedPipeW(NAME2, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE | PIPE_WAIT, 1, 4096,
                                 4096, 0, 0);
    OVERLAPPED ov = { 0 };
    ov.hEvent = CreateEventW(0, TRUE, FALSE, 0);
    BOOL co = ConnectNamedPipe(s2, &ov);
    DWORD pend = GetLastError();
    DWORD early = WaitForSingleObject(ov.hEvent, 0);
    HANDLE c2 = CreateFileW(NAME2, GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    DWORD came = WaitForSingleObject(ov.hEvent, 2000);
    BOOL got = GetOverlappedResult(s2, &ov, &n, FALSE);
    ResetEvent(ov.hEvent);
    char rb[16] = { 0 };
    BOOL ro = ReadFile(s2, rb, sizeof rb, 0, &ov);
    DWORD rpend = GetLastError();
    WriteFile(c2, "xyz", 3, &wn, 0);
    DWORD rcame = WaitForSingleObject(ov.hEvent, 2000);
    DWORD rn = 0;
    BOOL rgot = GetOverlappedResult(s2, &ov, &rn, FALSE);
    printf("ntpipe: overlapped connect %d %lu early %lu came %lu %d; read %d %lu came %lu %d %lu %s\n", co, pend, early, came,
           got, ro, rpend, rcame, rgot, rn, rb);
    if (!co && pend == ERROR_IO_PENDING && early == WAIT_TIMEOUT && came == WAIT_OBJECT_0 && got && !ro &&
        rpend == ERROR_IO_PENDING && rcame == WAIT_OBJECT_0 && rgot && rn == 3 && !strcmp(rb, "xyz"))
        printf("ntpipe: overlapped right\n");
    CloseHandle(c2);
    CloseHandle(s2);
    CloseHandle(ov.hEvent);
    return 0;
}
