/* ntpipe: pipes under NOT (ticket 0084): CreatePipe's; a message pipe served by a thread (ConnectNamedPipe,
   WaitNamedPipe, TransactNamedPipe, message bounds, DisconnectNamedPipe); overlapped ConnectNamedPipe and
   ReadFile. Prints "ntpipe: ... right" for each part that behaves as Windows does. */
#include <windows.h>
#include <shellapi.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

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

/* LPC: ntdll's port calls (not in the SDK's headers) */
typedef struct { USHORT Length, MaximumLength; PWSTR Buffer; } USTR;
typedef struct { ULONG Length; HANDLE RootDirectory; USTR *ObjectName; ULONG Attributes; PVOID SD, SQOS; } OATTR;
typedef struct {
    USHORT DataLength, TotalLength, Type, DataInfoOffset;
    ULONG_PTR Process, Thread;
    ULONG MessageId;
    SIZE_T ClientViewSize;
    ULONG Data[16];
} LPCMSG;
typedef LONG (NTAPI *create_port_t)(HANDLE *, OATTR *, ULONG, ULONG, ULONG);
typedef LONG (NTAPI *listen_t)(HANDLE, LPCMSG *);
typedef LONG (NTAPI *accept_t)(HANDLE *, PVOID, LPCMSG *, BOOLEAN, PVOID, PVOID);
typedef LONG (NTAPI *complete_t)(HANDLE);
typedef LONG (NTAPI *connect_t)(HANDLE *, USTR *, PVOID, PVOID, PVOID, ULONG *, PVOID, ULONG *);
typedef LONG (NTAPI *rwr_t)(HANDLE, PVOID *, LPCMSG *, LPCMSG *);
typedef LONG (NTAPI *req_t)(HANDLE, LPCMSG *, LPCMSG *);
typedef LONG (NTAPI *close_t)(HANDLE);
static listen_t p_listen;
static accept_t p_accept;
static complete_t p_complete;
static rwr_t p_rwr;
static HANDLE lpc_srv;
static int lpc_seen[4];                 /* the request's context right, its value, the close seen, info seen */

static DWORD WINAPI lpc_server(void *p)
{
    (void)p;
    LPCMSG m = { 0 };
    if (p_listen(lpc_srv, &m) || m.Type != 10 || memcmp(m.Data, "hello", 5))
        return 1;
    lpc_seen[3] = 1;
    memcpy(m.Data, "HELLO", 5);
    HANDLE comm = 0;
    if (p_accept(&comm, (PVOID)0x1234, &m, TRUE, 0, 0) || p_complete(comm))
        return 2;
    LPCMSG *reply = 0, r;
    for (int i = 0; i < 4; i++) {
        PVOID ctx = 0;
        LPCMSG in = { 0 };
        if (p_rwr(lpc_srv, &ctx, reply, &in))
            return 3;
        if (in.Type == 1) {             /* LPC_REQUEST: its number doubled */
            lpc_seen[0] = ctx == (PVOID)0x1234;
            lpc_seen[1] = (int)in.Data[0];
            r = in;
            r.Data[0] = in.Data[0] * 2;
            reply = &r;
        } else if (in.Type == 5) {      /* LPC_PORT_CLOSED */
            lpc_seen[2] = ctx == (PVOID)0x1234;
            break;
        } else
            reply = 0;
    }
    CloseHandle(comm);
    return 0;
}

static HANDLE iocp_port, work_done;
static DWORD WINAPI iocp_taker(void *p)
{
    (void)p;
    DWORD n = 0;
    ULONG_PTR key = 0;
    OVERLAPPED *ov = 0;
    BOOL ok = GetQueuedCompletionStatus(iocp_port, &n, &key, &ov, 5000);
    return ok && n == 9 && key == 11 ? 0 : 1;
}
/* "leaderless": the process's first thread ends (ExitThread, as lsass's main does) and this one goes on: a file
   opened, its type, size and first bytes, the volume's name and free space, memory allocated and written */
static DWORD WINAPI leaderless(void *p)
{
    (void)p;
    Sleep(400);
    char me[MAX_PATH], mz[2] = { 0 }, vol[64] = "";
    DWORD n = 0, serial = 0;
    ULARGE_INTEGER fr;
    GetModuleFileNameA(0, me, MAX_PATH);
    HANDLE f = CreateFileA(me, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
    DWORD type = GetFileType(f), size = GetFileSize(f, 0);
    BOOL rd = ReadFile(f, mz, 2, &n, 0);
    BOOL vi = GetVolumeInformationA("C:\\", vol, sizeof vol, &serial, 0, 0, 0, 0);
    BOOL df = GetDiskFreeSpaceExA("C:\\", &fr, 0, 0);
    char *m = VirtualAlloc(0, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (m)
        strcpy(m, "kept");
    printf("ntpipe: leaderless: file %d type %lu size %d read %d %.2s volume %d serial %d free %d memory %s\n",
           f != INVALID_HANDLE_VALUE, type, size > 1000, rd && n == 2, mz, vi, serial != 0, df, m ? m : "-");
    ExitProcess(f != INVALID_HANDLE_VALUE && type == FILE_TYPE_DISK && rd && mz[0] == 'M' && vi && serial && df && m ? 9 : 8);
}

/* run in the "target" child by the parent's CreateRemoteThread: the string the parent wrote, an answer after it */
static DWORD WINAPI remote_fn(void *p)
{
    char *s = p;
    strcpy(s + 64, "remote ran");
    return (DWORD)strlen(s);
}

static DWORD WINAPI fp_state(void *p)   /* a new thread's x87 control word and MXCSR */
{
    unsigned short cw = 0;
    unsigned mx = 0;
    __asm__ volatile("fnstcw %0; stmxcsr %1" : "=m"(cw), "=m"(mx));
    ((unsigned *)p)[0] = cw, ((unsigned *)p)[1] = mx;
    return 0;
}

static DWORD WINAPI work_item(void *p)
{
    SetEvent((HANDLE)p);
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    if (argc > 2 && !strcmp(argv[1], "pipechild")) {   /* (bInheritHandles: an event at its parent's value) */
        HANDLE ev = (HANDLE)(ULONG_PTR)strtoull(argv[2], 0, 0);
        printf("ntpipe: piped child: event %lu\n", WaitForSingleObject(ev, 0));
        ExitProcess(7);
    }
    if (argc > 1 && !strcmp(argv[1], "leaderless")) {
        CloseHandle(CreateThread(0, 0, leaderless, 0, 0, 0));
        ExitThread(0);
    }
    if (argc > 1 && !strcmp(argv[1], "target")) {     /* waits till ended (its memory and a thread made by the parent) */
        WaitForSingleObject(CreateEventA(0, TRUE, FALSE, 0), 20000);
        ExitProcess(3);
    }
    if (argc > 2 && !strcmp(argv[1], "child")) {        /* (CreateProcess's: see below) */
        const char *v = getenv("NOTSPAWN");
        printf("ntpipe: child: %s %s\n", argv[2], v ? v : "-");
        ExitProcess(42);
    }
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
    {   /* an overlapped listen clears its (set) event as it starts; an overlapped read cancelled (CancelIo:
           ERROR_OPERATION_ABORTED); a file's buffers flushed */
        HANDLE ps = CreateNamedPipeW(L"\\\\.\\pipe\\notpipe-cancel", PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                     PIPE_TYPE_BYTE, 1, 512, 512, 0, 0);
        OVERLAPPED o = { 0 };
        o.hEvent = CreateEventW(0, TRUE, TRUE, 0);
        BOOL lc = ConnectNamedPipe(ps, &o);
        DWORD le = GetLastError(), lw = WaitForSingleObject(o.hEvent, 0);
        HANDLE pc = CreateFileW(L"\\\\.\\pipe\\notpipe-cancel", GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
        WaitForSingleObject(o.hEvent, 2000);
        char cb[8];
        OVERLAPPED ro = { 0 };
        ro.hEvent = CreateEventW(0, TRUE, FALSE, 0);
        BOOL rr = ReadFile(ps, cb, sizeof cb, 0, &ro);
        DWORD re = GetLastError();
        BOOL cx = CancelIo(ps);
        DWORD n2 = 0;
        BOOL gr = GetOverlappedResult(ps, &ro, &n2, TRUE);
        DWORD ge = GetLastError();
        WCHAR tmp[MAX_PATH], tf[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        GetTempFileNameW(tmp, L"nfl", 0, tf);
        HANDLE fh = CreateFileW(tf, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
        DWORD fw;
        WriteFile(fh, "data", 4, &fw, 0);
        BOOL fl = FlushFileBuffers(fh);
        CloseHandle(fh);
        DeleteFileW(tf);
        CloseHandle(pc);
        CloseHandle(ps);
        CloseHandle(o.hEvent);
        CloseHandle(ro.hEvent);
        printf("ntpipe: cancel: listen %d %lu event %lu; read %d %lu cancel %d result %d %lu; flush %d\n", lc, le, lw, rr, re,
               cx, gr, ge, fl);
        if (!lc && le == ERROR_IO_PENDING && lw == WAIT_TIMEOUT && !rr && re == ERROR_IO_PENDING && cx && !gr &&
            ge == ERROR_OPERATION_ABORTED && fl)
            printf("ntpipe: cancel and flush right\n");
    }
    {   /* an overlapped listen with no event: the pipe handle itself waited on (services.exe's control pipes) */
        HANDLE ps = CreateNamedPipeW(L"\\\\.\\pipe\\notpipe-fobj", PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                     PIPE_TYPE_BYTE, 1, 512, 512, 0, 0);
        OVERLAPPED o = { 0 };
        BOOL lc = ConnectNamedPipe(ps, &o);
        DWORD le = GetLastError(), w0 = WaitForSingleObject(ps, 0);
        HANDLE pc = CreateFileW(L"\\\\.\\pipe\\notpipe-fobj", GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
        DWORD w1 = WaitForSingleObject(ps, 2000), n = 0;
        BOOL gr = GetOverlappedResult(ps, &o, &n, FALSE);
        CloseHandle(pc);
        CloseHandle(ps);
        printf("ntpipe: handle waited: listen %d %lu; before %lu after %lu result %d\n", lc, le, w0, w1, gr);
        if (!lc && le == ERROR_IO_PENDING && w0 == WAIT_TIMEOUT && w1 == WAIT_OBJECT_0 && gr)
            printf("ntpipe: pipe handle waited on\n");
    }
    {   /* CreateProcess: this program again ("child"), the environment as set here, its output to ours (the
           standard handle duplicated into it); its process and thread waited on, its exit status */
        WCHAR me[MAX_PATH], cmd[MAX_PATH + 32];
        GetModuleFileNameW(0, me, MAX_PATH);
        wsprintfW(cmd, L"\"%s\" child \"two words\"", me);
        SetEnvironmentVariableW(L"NOTSPAWN", L"inherited");
        STARTUPINFOW si = { sizeof si };
        PROCESS_INFORMATION pi = { 0 };
        BOOL ok = CreateProcessW(0, cmd, 0, 0, FALSE, 0, 0, 0, &si, &pi);
        DWORD ce = GetLastError(), pw = WAIT_FAILED, tw = WAIT_FAILED, code = 0, tcode = 0;
        if (ok) {
            pw = WaitForSingleObject(pi.hProcess, 10000);
            tw = WaitForSingleObject(pi.hThread, 1000);
            GetExitCodeProcess(pi.hProcess, &code);
            GetExitCodeThread(pi.hThread, &tcode);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        printf("ntpipe: create process %d %lu id %d; waited %lu %lu; exit %lu %lu\n", ok, ce, pi.dwProcessId != 0, pw,
               tw, code, tcode);
        if (ok && pi.dwProcessId && pw == WAIT_OBJECT_0 && tw == WAIT_OBJECT_0 && code == 42 && tcode == 42)
            printf("ntpipe: process made, waited, its status\n");
        /* STARTUPINFOEX: an attribute list (its size asked first) with a handle list, as Crashpad's (ReactOS 0070) */
        {
            SIZE_T asz = 0;
            BOOL a0 = InitializeProcThreadAttributeList(0, 1, 0, &asz);
            DWORD ae = GetLastError();
            STARTUPINFOEXW sx = { { sizeof sx } };
            sx.lpAttributeList = asz ? HeapAlloc(GetProcessHeap(), 0, asz) : 0;
            SECURITY_ATTRIBUTES sa = { sizeof sa, 0, TRUE };
            HANDLE ih = CreateEventW(&sa, TRUE, FALSE, 0);
            BOOL a1 = sx.lpAttributeList && InitializeProcThreadAttributeList(sx.lpAttributeList, 1, 0, &asz);
            BOOL a2 = a1 && UpdateProcThreadAttribute(sx.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &ih,
                                                      sizeof ih, 0, 0);
            BOOL a3 = a2 && !UpdateProcThreadAttribute(sx.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &ih,
                                                       sizeof ih, 0, 0);   /* (no room for a second) */
            PROCESS_INFORMATION xi = { 0 };
            DWORD xcode = 0;
            BOOL xok = a2 && CreateProcessW(0, cmd, 0, 0, TRUE, EXTENDED_STARTUPINFO_PRESENT, 0, 0, &sx.StartupInfo, &xi);
            if (xok) {
                WaitForSingleObject(xi.hProcess, 10000);
                GetExitCodeProcess(xi.hProcess, &xcode);
                CloseHandle(xi.hThread);
                CloseHandle(xi.hProcess);
            }
            if (a1)
                DeleteProcThreadAttributeList(sx.lpAttributeList);
            HeapFree(GetProcessHeap(), 0, sx.lpAttributeList);
            CloseHandle(ih);
            printf("ntpipe: attribute list %d %lu %d %d %d %d; exit %lu\n", a0, ae, asz > 0, a1, a2, a3, xcode);
            if (!a0 && ae == ERROR_INSUFFICIENT_BUFFER && a1 && a2 && a3 && xok && xcode == 42)
                printf("ntpipe: attribute list's process made\n");
        }
        /* a process whose first thread ends before its other one: that one's files and memory still served */
        wsprintfW(cmd, L"\"%s\" leaderless", me);
        PROCESS_INFORMATION li = { 0 };
        DWORD lc = 0;
        if (CreateProcessW(0, cmd, 0, 0, FALSE, 0, 0, 0, &si, &li)) {
            WaitForSingleObject(li.hProcess, 10000);
            GetExitCodeProcess(li.hProcess, &lc);
            CloseHandle(li.hThread);
            CloseHandle(li.hProcess);
        }
        printf("ntpipe: leaderless child exit %lu\n", lc);
        /* another running process's memory and a thread in it: VirtualAllocEx, WriteProcessMemory,
           VirtualProtectEx, VirtualQueryEx, CreateRemoteThread, ReadProcessMemory, VirtualFreeEx */
        wsprintfW(cmd, L"\"%s\" target", me);
        PROCESS_INFORMATION ti = { 0 };
        if (CreateProcessW(0, cmd, 0, 0, FALSE, 0, 0, 0, &si, &ti)) {
            Sleep(500);
            char *ra = VirtualAllocEx(ti.hProcess, 0, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE), back[80] = "";
            SIZE_T wn = 0, rn = 0;
            DWORD old = 0, rc = 0, tw = WAIT_FAILED, tid = 0;
            MEMORY_BASIC_INFORMATION mbi = { 0 };
            BOOL wm = ra && WriteProcessMemory(ti.hProcess, ra, "written from outside", 21, &wn);
            BOOL vp = ra && VirtualProtectEx(ti.hProcess, ra, 4096, PAGE_EXECUTE_READWRITE, &old);
            SIZE_T vq = ra ? VirtualQueryEx(ti.hProcess, ra, &mbi, sizeof mbi) : 0;
            HANDLE th = ra ? CreateRemoteThread(ti.hProcess, 0, 0, remote_fn, ra, 0, &tid) : 0;
            if (th) {
                tw = WaitForSingleObject(th, 10000);
                GetExitCodeThread(th, &rc);
                CloseHandle(th);
            }
            BOOL rm = ra && ReadProcessMemory(ti.hProcess, ra + 64, back, 11, &rn);
            BOOL vf = ra && VirtualFreeEx(ti.hProcess, ra, 0, MEM_RELEASE);
            printf("ntpipe: remote: alloc %d write %d protect %d old %#lx query %d %#lx %#lx thread %d %lu exit %lu "
                   "read %d %s free %d\n", ra != 0, wm, vp, old, vq != 0, mbi.State, mbi.Protect, th != 0, tw, rc, rm,
                   back, vf);
            if (ra && wm && vp && old == PAGE_READWRITE && vq && mbi.State == MEM_COMMIT &&
                mbi.Protect == PAGE_EXECUTE_READWRITE && th && tw == WAIT_OBJECT_0 && rc == 20 && rm &&
                !strcmp(back, "remote ran") && vf)
                printf("ntpipe: another process's memory and a thread in it\n");
            TerminateProcess(ti.hProcess, 1);
            CloseHandle(ti.hThread);
            CloseHandle(ti.hProcess);
        }
        if (lc == 9)
            printf("ntpipe: first thread gone, the other one served\n");
    }
    {   /* SMBIOS (GetSystemFirmwareTable 'RSMB': RawSMBIOSData): the BIOS vendor, type 0's first string */
        UINT (WINAPI *gsft)(DWORD, DWORD, PVOID, DWORD) =
            (void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetSystemFirmwareTable");
        UINT need = gsft ? gsft(0x52534D42, 0, 0, 0) : 0;
        BYTE *raw = need ? HeapAlloc(GetProcessHeap(), 0, need) : 0;
        UINT got = raw ? gsft(0x52534D42, 0, raw, need) : 0;
        char vendor[64] = "";
        if (got >= 8 + 4) {
            DWORD tl = *(DWORD *)(raw + 4);
            BYTE *t = raw + 8;
            for (DWORD at = 0; at + 4 <= tl && !vendor[0];) {
                BYTE ty = t[at], hl = t[at + 1];
                DWORD e = at + hl;
                if (ty == 0 && hl > 4 && t[at + 4]) {
                    const char *p = (const char *)t + e;
                    for (int i = 1; i < t[at + 4]; i++)
                        p += strlen(p) + 1;
                    lstrcpynA(vendor, p, sizeof vendor);
                }
                while (e + 1 < tl && (t[e] || t[e + 1]))
                    e++;
                at = e + 2;
            }
        }
        printf("ntpipe: smbios %u bytes, version %u.%u, BIOS vendor \"%s\"\n", got, got ? raw[1] : 0, got ? raw[2] : 0, vendor);
        if (got == need && got > 8 && vendor[0])
            printf("ntpipe: SMBIOS read\n");
    }
    {   /* the access token: the user's SID (S-1-5-21-...), an administrator (CheckTokenMembership: NtDuplicateToken,
           NtAccessCheck), a privilege enabled and checked, then disabled; HKCU the user's key under HKEY_USERS
           (and .DEFAULT's), its ProfileList entry */
        HANDLE t = 0;
        BYTE b[512];
        DWORD rl = 0;
        char sid[96] = "";
        BOOL op = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES, &t);
        if (op && GetTokenInformation(t, TokenUser, b, sizeof b, &rl)) {
            PSID s = ((TOKEN_USER *)b)->User.Sid;
            SID_IDENTIFIER_AUTHORITY *ia = GetSidIdentifierAuthority(s);
            int n = snprintf(sid, sizeof sid, "S-1-%u", ia->Value[5]);
            for (int i = 0; i < *GetSidSubAuthorityCount(s); i++)
                n += snprintf(sid + n, sizeof sid - (size_t)n, "-%lu", *GetSidSubAuthority(s, (DWORD)i));
        }
        SID_IDENTIFIER_AUTHORITY nt = { SECURITY_NT_AUTHORITY };
        PSID adm = 0;
        BOOL is = FALSE, ck = AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
                                                       0, 0, 0, 0, 0, 0, &adm) && CheckTokenMembership(0, adm, &is);
        TOKEN_PRIVILEGES tp = { 1, { { { 19 /* SeShutdownPrivilege */, 0 }, SE_PRIVILEGE_ENABLED } } };
        PRIVILEGE_SET ps = { 1, PRIVILEGE_SET_ALL_NECESSARY, { { { 19, 0 }, 0 } } };
        BOOL on = FALSE, off = TRUE;
        BOOL adj = AdjustTokenPrivileges(t, FALSE, &tp, 0, 0, 0) && GetLastError() == 0 && PrivilegeCheck(t, &ps, &on);
        tp.Privileges[0].Attributes = 0;
        ps.Privilege[0].Attributes = 0;
        adj = adj && AdjustTokenPrivileges(t, FALSE, &tp, 0, 0, 0) && PrivilegeCheck(t, &ps, &off);
        HKEY k = 0, u = 0, p = 0;
        DWORD v = 7, got = 0, gl = 4;
        char path[200];
        LONG cr = RegCreateKeyExA(HKEY_CURRENT_USER, "Software\\NtpipeToken", 0, 0, 0, KEY_ALL_ACCESS, 0, &k, 0);
        if (!cr) {
            RegSetValueExA(k, "v", 0, REG_DWORD, (BYTE *)&v, 4);
            RegCloseKey(k);
        }
        snprintf(path, sizeof path, "%s\\Software\\NtpipeToken", sid);
        LONG ur = RegOpenKeyExA(HKEY_USERS, path, 0, KEY_READ, &u);
        if (!ur)
            RegQueryValueExA(u, "v", 0, 0, (BYTE *)&got, &gl);
        snprintf(path, sizeof path, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList\\%s", sid);
        char img[MAX_PATH] = "";
        DWORD il = sizeof img;
        LONG pr = RegOpenKeyExA(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &p);
        if (!pr)
            RegQueryValueExA(p, "ProfileImagePath", 0, 0, (BYTE *)img, &il);
        printf("ntpipe: token open %d sid %.9s admin %d %d privilege %d %d %d hkcu %ld %ld %lu profile %s\n", op, sid,
               ck, is, adj, on, off, cr, ur, got, img);
        if (op && !strncmp(sid, "S-1-5-21-", 9) && ck && is && adj && on && !off && !cr && !ur && got == 7 &&
            !strcmp(img, "%SystemDrive%\\Users\\Default"))
            printf("ntpipe: token right\n");
        if (adm)
            FreeSid(adm);
        RegCloseKey(u);
        RegCloseKey(p);
        CloseHandle(t);
    }
    {   /* bInheritHandles: an inheritable pipe's write end as the child's output (STARTF_USESTDHANDLES), its read
           end kept back (SetHandleInformation), an inheritable event at the same value in the child; EOF when
           the child is gone */
        SECURITY_ATTRIBUTES sa = { sizeof sa, 0, TRUE };
        HANDLE r = 0, w = 0, ev = CreateEventW(&sa, TRUE, TRUE, 0);
        BOOL cp = CreatePipe(&r, &w, &sa, 0);
        SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
        DWORD fr = 9, fw = 9;
        GetHandleInformation(r, &fr);
        GetHandleInformation(w, &fw);
        WCHAR me[MAX_PATH], cmd[MAX_PATH + 48];
        GetModuleFileNameW(0, me, MAX_PATH);
        wsprintfW(cmd, L"\"%s\" pipechild %Iu", me, (ULONG_PTR)ev);
        STARTUPINFOW si = { sizeof si };
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE), si.hStdOutput = w, si.hStdError = w;
        PROCESS_INFORMATION pi = { 0 };
        BOOL ok = CreateProcessW(0, cmd, 0, 0, TRUE, 0, 0, 0, &si, &pi);
        CloseHandle(w);
        char got[256];
        DWORD n = 0, at = 0;
        while (ok && at < sizeof got - 1 && ReadFile(r, got + at, sizeof got - 1 - at, &n, 0) && n)
            at += n;
        DWORD eof = GetLastError(), code = 0;
        got[at] = 0;
        if (ok) {
            WaitForSingleObject(pi.hProcess, 5000);
            GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
        }
        CloseHandle(r);
        CloseHandle(ev);
        char *nl = strchr(got, '\r') ? strchr(got, '\r') : strchr(got, '\n');
        if (nl)
            *nl = 0;
        printf("ntpipe: inherited: pipe %d flags %lu %lu; made %d; read \"%s\" then %lu; exit %lu\n", cp, fr, fw, ok, got, eof,
               code);
        if (cp && fr == 0 && fw == 1 && ok && !strcmp(got, "ntpipe: piped child: event 0") && eof == ERROR_BROKEN_PIPE &&
            code == 7)
            printf("ntpipe: handles inherited, the pipe's end at the child's exit\n");
    }
    {   /* the volume's size (GetDiskFreeSpaceEx: FileFsFullSizeInformation), locally unique ids */
        ULARGE_INTEGER avail, total, freeb;
        BOOL ds = GetDiskFreeSpaceExW(L"C:\\", &avail, &total, &freeb);
        DWORD spc = 0, bps = 0, fc = 0, tc = 0;
        BOOL d2 = GetDiskFreeSpaceW(L"C:\\", &spc, &bps, &fc, &tc);
        LONG (WINAPI *luid)(LARGE_INTEGER *) =
            (LONG (WINAPI *)(LARGE_INTEGER *))GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtAllocateLocallyUniqueId");
        LARGE_INTEGER l1 = { 0 }, l2 = { 0 };
        LONG s1 = luid ? luid(&l1) : -1, s2 = luid ? luid(&l2) : -1;
        printf("ntpipe: disk %d %d %d; %d %lu %lu; luid %ld %ld %d\n", ds, total.QuadPart > 0, avail.QuadPart <= total.QuadPart,
               d2, bps, tc, s1, s2, l1.QuadPart != l2.QuadPart);
        if (ds && total.QuadPart > 0 && avail.QuadPart <= total.QuadPart && d2 && bps == 512 && tc && !s1 && !s2 &&
            l1.QuadPart != l2.QuadPart)
            printf("ntpipe: disk space, unique ids\n");
    }
    {   /* a real handle to itself: OpenProcess of its own id, the pseudo-handle duplicated (Crashpad hands one to
           its handler): not -1, its id, not signalled, its memory read through it */
        HANDLE o = OpenProcess(PROCESS_ALL_ACCESS, FALSE, GetCurrentProcessId()), d = 0;
        BOOL dd = DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &d, 0, FALSE,
                                  DUPLICATE_SAME_ACCESS);
        static const char probe[] = "self";
        char got[8] = { 0 };
        SIZE_T rd = 0;
        BOOL rp = o && ReadProcessMemory(o, probe, got, 5, &rd);
        DWORD w = o ? WaitForSingleObject(o, 0) : WAIT_FAILED, w2 = dd ? WaitForSingleObject(d, 0) : WAIT_FAILED;
        DWORD i1 = o ? GetProcessId(o) : 0, i2 = dd ? GetProcessId(d) : 0, me = GetCurrentProcessId();
        printf("ntpipe: own handle %d %d; ids %d %d; waits %lu %lu; read %d %d\n", o && o != INVALID_HANDLE_VALUE,
               dd && d != INVALID_HANDLE_VALUE && d != GetCurrentProcess(), i1 == me, i2 == me, w, w2, rp,
               rp && rd == 5 && !strcmp(got, "self"));
        if (o && o != INVALID_HANDLE_VALUE && dd && d != GetCurrentProcess() && i1 == me && i2 == me &&
            w == WAIT_TIMEOUT && w2 == WAIT_TIMEOUT && rp && rd == 5 && !strcmp(got, "self"))
            printf("ntpipe: own process's real handle right\n");
        if (o)
            CloseHandle(o);
        if (dd)
            CloseHandle(d);
    }
    {   /* GetLogicalProcessorInformation (SystemLogicalProcessorInformation, 0x49: Inno Setup asks): a core per
           CPU GetSystemInfo tells, one package; a short buffer: the size told */
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        DWORD need = 0, cores = 0, pkgs = 0;
        BOOL s0 = GetLogicalProcessorInformation(0, &need);
        DWORD e0 = GetLastError();
        SYSTEM_LOGICAL_PROCESSOR_INFORMATION *lp = need ? malloc(need) : 0;
        BOOL s1 = lp && GetLogicalProcessorInformation(lp, &need);
        for (DWORD i = 0; s1 && i < need / sizeof *lp; i++)
            cores += lp[i].Relationship == RelationProcessorCore, pkgs += lp[i].Relationship == RelationProcessorPackage;
        free(lp);
        printf("ntpipe: logical processors %d %lu %d %lu %lu of %lu\n", s0, e0, s1, pkgs, cores, si.dwNumberOfProcessors);
        if (!s0 && e0 == ERROR_INSUFFICIENT_BUFFER && s1 && pkgs == 1 && cores == si.dwNumberOfProcessors)
            printf("ntpipe: logical processors right\n");
    }
    if (argc > 2 && !strncmp(argv[1], "--", 2)) {   /* (0224: run as from a shell, --opt-a C:/apps/x.mp3: what VLC 3.0
           gets, GetCommandLineW split by shell32's CommandLineToArgvW, as the CRT's argv) */
        int wn = 0;
        LPWSTR *wv = CommandLineToArgvW(GetCommandLineW(), &wn);
        char last[260] = "";
        if (wv && wn > 0)
            WideCharToMultiByte(CP_UTF8, 0, wv[wn - 1], -1, last, sizeof last, 0, 0);
        printf("ntpipe: command line %d %d %s\n", argc, wn, last);
        if (wv && wn == argc && !strcmp(last, argv[argc - 1]) && !strcmp(last, "C:/apps/x.mp3"))
            printf("ntpipe: command line split right\n");
        LocalFree(wv);
    }
    {   /* a new thread's FP state at NT's defaults, every exception masked (0200: kernel32 gives CONTEXT_FULL
           with FltSave zero; VLC's Qt thread died of a 0xc0000090): x87 control word 0x27F, MXCSR 0x1F80 */
        unsigned st[2] = { 0, 0 };
        HANDLE t = CreateThread(0, 0, fp_state, st, 0, 0);
        WaitForSingleObject(t, 5000);
        CloseHandle(t);
        printf("ntpipe: thread fp %#x %#x\n", st[0], st[1]);
        if ((st[0] & 0x3F) == 0x3F && (st[1] & 0x1F80) == 0x1F80)
            printf("ntpipe: thread fp state right\n");
    }
    {   /* I/O completion ports: a packet posted and taken; none: a timeout; a thread waiting woken by one; the
           thread pool's work item run */
        iocp_port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, 0, 0, 1);
        BOOL p1 = PostQueuedCompletionStatus(iocp_port, 5, 7, (OVERLAPPED *)0x1000);
        DWORD n = 0;
        ULONG_PTR key = 0;
        OVERLAPPED *ov = 0;
        BOOL g1 = GetQueuedCompletionStatus(iocp_port, &n, &key, &ov, 1000);
        int right1 = g1 && n == 5 && key == 7 && ov == (OVERLAPPED *)0x1000;
        BOOL g2 = GetQueuedCompletionStatus(iocp_port, &n, &key, &ov, 50);
        DWORD e2 = GetLastError();
        HANDLE t = CreateThread(0, 0, iocp_taker, 0, 0, 0);
        Sleep(100);
        PostQueuedCompletionStatus(iocp_port, 9, 11, 0);
        DWORD tw = WaitForSingleObject(t, 3000), tx = 99;
        GetExitCodeThread(t, &tx);
        CloseHandle(t);
        CloseHandle(iocp_port);
        work_done = CreateEventW(0, TRUE, FALSE, 0);
        BOOL q = QueueUserWorkItem(work_item, work_done, WT_EXECUTEDEFAULT);
        DWORD ww = WaitForSingleObject(work_done, 3000);
        printf("ntpipe: completion port %d %d; %d %lu %s; waiter %lu %lu; work item %d %lu\n", p1, right1, g2, e2,
               ov ? "packet" : "none", tw, tx, q, ww);
        if (p1 && right1 && !g2 && e2 == WAIT_TIMEOUT && !ov && tw == WAIT_OBJECT_0 && tx == 0 && q && ww == WAIT_OBJECT_0)
            printf("ntpipe: completion port right\n");
    }
    {   /* LPC: a port served by a thread: the connection's information changed by the server, a request answered
           (the server's context with it), the client's close told; an unknown port's name not found */
        HMODULE nt = GetModuleHandleW(L"ntdll.dll");
        create_port_t p_create = (create_port_t)GetProcAddress(nt, "NtCreatePort");
        connect_t p_connect = (connect_t)GetProcAddress(nt, "NtConnectPort");
        req_t p_req = (req_t)GetProcAddress(nt, "NtRequestWaitReplyPort");
        close_t p_close = (close_t)GetProcAddress(nt, "NtClose");
        p_listen = (listen_t)GetProcAddress(nt, "NtListenPort");
        p_accept = (accept_t)GetProcAddress(nt, "NtAcceptConnectPort");
        p_complete = (complete_t)GetProcAddress(nt, "NtCompleteConnectPort");
        p_rwr = (rwr_t)GetProcAddress(nt, "NtReplyWaitReceivePort");
        WCHAR pn[] = L"\\NotTestPort", bad[] = L"\\NotNoSuchPort";
        USTR name = { sizeof pn - 2, sizeof pn, pn }, bname = { sizeof bad - 2, sizeof bad, bad };
        OATTR oa = { sizeof oa, 0, &name, 0, 0, 0 };
        LONG cs = p_create(&lpc_srv, &oa, 64, sizeof(LPCMSG), 0);
        HANDLE t = CreateThread(0, 0, lpc_server, 0, 0, 0);
        char info[8] = "hello";
        ULONG il = 5, ml = 0;
        SECURITY_QUALITY_OF_SERVICE q = { sizeof q, SecurityImpersonation, SECURITY_DYNAMIC_TRACKING, TRUE };
        HANDLE cl = 0, cl2 = 0;
        LONG cn = p_connect(&cl, &name, &q, 0, 0, &ml, info, &il);
        LPCMSG req = { 0 }, rep = { 0 };
        req.DataLength = 4;
        req.TotalLength = (USHORT)(offsetof(LPCMSG, Data) + 4);
        req.Data[0] = 21;
        LONG rq = p_req(cl, &req, &rep);
        p_close(cl);
        DWORD tw = WaitForSingleObject(t, 5000), tx = 99;
        GetExitCodeThread(t, &tx);
        LONG nf = p_connect(&cl2, &bname, &q, 0, 0, 0, 0, 0);
        p_close(lpc_srv);
        printf("ntpipe: lpc %lx %lx %.5s %lu %lx %lu %d %d %d %d; %lu %lu; %lx\n", (unsigned long)cs, (unsigned long)cn, info, il,
               (unsigned long)rq, rep.Data[0], lpc_seen[0], lpc_seen[1], lpc_seen[2], lpc_seen[3], tw, tx, (unsigned long)nf);
        if (!cs && !cn && !memcmp(info, "HELLO", 5) && !rq && rep.Data[0] == 42 && rep.Type == 2 && lpc_seen[0] &&
            lpc_seen[1] == 21 && lpc_seen[2] && lpc_seen[3] && tw == WAIT_OBJECT_0 && tx == 0 && nf == (LONG)0xC0000034)
            printf("ntpipe: lpc port right\n");
    }
    return 0;
}
