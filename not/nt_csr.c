/* NOT: the CSR server's part (ticket 0084). ReactOS's kernel32 (and
   later user32) talk to CSRSS over LPC: connect to \Windows\ApiPort,
   then each request a message through NtRequestWaitReplyPort. NOT is
   that server, as NT 3.51's CSRSS was the server of its Win32 side: it
   answers the port itself, no LPC underneath.

   The port's shared memory (the client's section for capture buffers)
   is one mapping in the client; its "server view" is the same address
   (the pointer delta 0), so pointers in a message are the client's own
   and NOT reads and writes them in place.

   Layouts: x64, from ReactOS's sdk/include/reactos/subsys (csrmsg.h,
   base.h, conmsg.h) and ndk (lpctypes.h). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#include "not.h"
#include "kusd.h"                       /* (winver) */

/* CSR_API_MESSAGE: PORT_MESSAGE (0x28), CsrCaptureData 0x28, ApiNumber
   0x30, Status 0x34, Data 0x40; CSR_CLIENT_CONNECT in Data: ServerId
   0x40, ConnectionInfo 0x48, ConnectionInfoSize 0x50 */
#define MSG_API     0x30
#define MSG_STATUS  0x34
#define MSG_DATA    0x40
#define MSG_SIZE    0x178
/* (a WoW64 caller's, 0200: i386's CSR_API_MESSAGE, PORT_MESSAGE 0x18: ApiNumber 0x1C, Status 0x20, Data 0x28; its
   handles and pointers 4 bytes. M_API(c) etc. pick by c->wow) */
#define M_API(c)    ((c)->wow ? 0x1C : MSG_API)
#define M_STATUS(c) ((c)->wow ? 0x20 : MSG_STATUS)
#define M_DATA(c)   ((c)->wow ? 0x28 : MSG_DATA)
#define P(c)        ((c)->wow ? 4 : 8)          /* a pointer's, a handle's size */

#define BASESRV 1
#define CONSRV  2
#define USERSRV 3                       /* (winsrv: the user server, its calls from 1024) */

/* the static server data block, per process: [0] the array
   ReadOnlyStaticServerData points at (one pointer per server DLL), 0x100
   BASE_STATIC_SERVER_DATA, 0x2000 its strings */
#define BLOCK 0x4000

static void put_ustr(uint8_t *blk, uint64_t client, uint32_t off, uint32_t *str_at, const char *s)
{
    size_t n = strlen(s);
    uint16_t *w = (uint16_t *)(blk + *str_at);
    for (size_t i = 0; i < n; i++)
        w[i] = (uint8_t)s[i];
    w[n] = 0;
    *(uint16_t *)(blk + off) = (uint16_t)(2 * n);
    *(uint16_t *)(blk + off + 2) = (uint16_t)(2 * n + 2);
    *(uint64_t *)(blk + off + 8) = client + *str_at;
    *str_at += (uint32_t)(2 * n + 2 + 7) & ~7u;
}

static void put_ustr32(uint8_t *blk, uint64_t client, uint32_t off, uint32_t *str_at, const char *s)
{
    size_t n = strlen(s);
    uint16_t *w = (uint16_t *)(blk + *str_at);
    for (size_t i = 0; i < n; i++)
        w[i] = (uint8_t)s[i];
    w[n] = 0;
    *(uint16_t *)(blk + off) = (uint16_t)(2 * n);
    *(uint16_t *)(blk + off + 2) = (uint16_t)(2 * n + 2);
    *(uint32_t *)(blk + off + 4) = (uint32_t)(client + *str_at);
    *str_at += (uint32_t)(2 * n + 2 + 7) & ~7u;
}

/* (WoW64's: i386's BASE_STATIC_SERVER_DATA, 0x1AC8; offsets measured from ReactOS's headers with clang-cl i686) */
static int static_data32(struct call *c, uint64_t at)
{
    uint8_t *blk = calloc(1, BLOCK);
    if (!blk)
        return -1;
    *(uint32_t *)(blk + 4 * BASESRV) = (uint32_t)(at + 0x100);
    uint8_t *b = blk + 0x100;
    uint32_t s = 0x2000;
    put_ustr32(blk, at, 0x100 + 0x00, &s, "C:\\ReactOS");                /* WindowsDirectory */
    put_ustr32(blk, at, 0x100 + 0x08, &s, "C:\\ReactOS\\system32");      /* WindowsSystemDirectory (wow64 redirects it) */
    put_ustr32(blk, at, 0x100 + 0x10, &s, "\\BaseNamedObjects");         /* NamedObjectDirectory */
    uint32_t wv[4];
    winver(wv);                                 /* (kusd.h: NOT_WINVER, else 6.1.7601 SP1) */
    *(uint16_t *)(b + 0x18) = (uint16_t)wv[0];                /* WindowsMajorVersion, WindowsMinorVersion, BuildNumber, CSDNumber */
    *(uint16_t *)(b + 0x1A) = (uint16_t)wv[1];
    *(uint16_t *)(b + 0x1C) = (uint16_t)wv[2];
    *(uint16_t *)(b + 0x1E) = (uint16_t)(wv[3] << 8);
    char csd[24] = "";
    if (wv[3])
        snprintf(csd, sizeof csd, "Service Pack %u", wv[3]);
    for (int i = 0; csd[i]; i++)
        *(uint16_t *)(b + 0x22 + 2 * i) = (uint8_t)csd[i];             /* CSDVersion */
    uint8_t si[0x40];                           /* SysInfo: x86's SYSTEM_BASIC_INFORMATION from x64's */
    sys_basic_info(si);
    memcpy(b + 0x124, si, 0x1C);
    *(uint32_t *)(b + 0x124 + 0x1C) = (uint32_t)*(uint64_t *)(si + 0x20);
    *(uint32_t *)(b + 0x124 + 0x20) = 0x7FFEFFFF;
    *(uint32_t *)(b + 0x124 + 0x24) = (uint32_t)*(uint64_t *)(si + 0x30);
    b[0x124 + 0x28] = si[0x38];
    put_ustr32(blk, at, 0x100 + 0x19F8, &s, "C:\\ReactOS\\syswow64");    /* WindowsSys32x86Directory */
    *(uint32_t *)(b + 0x1ABC) = 0xFFFFFFFF;     /* TermsrvClientTimeZoneId: TIME_ZONE_ID_INVALID (as the x64 one's) */
    int bad = poke(c->q.pid, at, blk, BLOCK);
    free(blk);
    return bad;
}

static int static_data(struct call *c, uint64_t at)
{
    if (c->wow)
        return static_data32(c, at);
    uint8_t *blk = calloc(1, BLOCK);
    if (!blk)
        return -1;
    *(uint64_t *)(blk + 8 * BASESRV) = at + 0x100;
    uint8_t *b = blk + 0x100;
    uint32_t s = 0x2000;
    put_ustr(blk, at, 0x100 + 0x00, &s, "C:\\ReactOS");                 /* WindowsDirectory */
    put_ustr(blk, at, 0x100 + 0x10, &s, "C:\\ReactOS\\system32");       /* WindowsSystemDirectory */
    put_ustr(blk, at, 0x100 + 0x20, &s, "\\BaseNamedObjects");          /* NamedObjectDirectory */
    uint32_t wv[4];
    winver(wv);                                 /* (kusd.h: NOT_WINVER, else 6.1.7601 SP1) */
    *(uint16_t *)(b + 0x30) = (uint16_t)wv[0];                /* WindowsMajorVersion */
    *(uint16_t *)(b + 0x32) = (uint16_t)wv[1];                /* WindowsMinorVersion */
    *(uint16_t *)(b + 0x34) = (uint16_t)wv[2];             /* BuildNumber */
    *(uint16_t *)(b + 0x36) = (uint16_t)(wv[3] << 8);            /* CSDNumber */
    char csd[24] = "";
    if (wv[3])
        snprintf(csd, sizeof csd, "Service Pack %u", wv[3]);
    for (int i = 0; csd[i]; i++)
        *(uint16_t *)(b + 0x3A + 2 * i) = (uint8_t)csd[i];             /* CSDVersion */
    sys_basic_info(b + 0x140);                  /* SysInfo */
    *(uint32_t *)(b + 0x1AFC) = 0xFFFFFFFF;     /* TermsrvClientTimeZoneId: TIME_ZONE_ID_INVALID, no terminal server's
                                                   zone (else kernel32 takes ktTermsrvClientBias, 0, for the local time) */
    int bad = poke(c->q.pid, at, blk, BLOCK);
    free(blk);
    return bad;
}

/* ---- NtConnectPort(port*, name, qos, clientview, serverview, maxlen*, info, infolen*)
        NtSecureConnectPort(port*, name, qos, clientview, sid, serverview, maxlen*, info, infolen*) ----
   v: 0 the arguments' shift (1 for the secure one), 1 the view's base, 2 its size */

static int a_(struct call *c, int i) { return i < 4 ? i : i + (int)c->v[0]; }

static void connect_done(struct call *c, int64_t r)
{
    if (r < 0 && r > -4096) {
        done(c, STATUS_NO_MEMORY);
        return;
    }
    if (static_data(c, (uint64_t)r)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    /* CSR_API_CONNECTINFO: ObjectDirectory, SharedSectionBase, SharedStaticServerData,
       SharedSectionHeap, DebugFlags, SizeOfPebData, SizeOfTebData, NumberOfServerDllNames, ServerProcessId */
    uint8_t ci[0x38] = { 0 };
    uint32_t cin = sizeof ci;
    if (c->wow) {                       /* (i386's, 0x24: SharedSectionBase 4, SharedStaticServerData 8, the count 0x1C,
                                           ServerProcessId 0x20) */
        *(uint32_t *)(ci + 0x04) = (uint32_t)r;
        *(uint32_t *)(ci + 0x08) = (uint32_t)r;
        *(uint32_t *)(ci + 0x1C) = 3;
        *(uint32_t *)(ci + 0x20) = (uint32_t)NT_ID(getpid());
        cin = 0x24;
    } else {
        *(uint64_t *)(ci + 0x08) = (uint64_t)r;
        *(uint64_t *)(ci + 0x10) = (uint64_t)r;
        *(uint32_t *)(ci + 0x2C) = 3;
        *(uint64_t *)(ci + 0x30) = NT_ID(getpid());
    }
    uint64_t info = arg(c, a_(c, 6)), infolen = arg(c, a_(c, 7));
    if (info && poke(c->q.pid, info, ci, cin)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (infolen)
        poke(c->q.pid, infolen, &cin, 4);
    uint64_t cv = arg(c, 3);            /* PORT_VIEW: ViewBase 0x20, ViewRemoteBase 0x28 (i386's: 0x10, 0x14) */
    if (cv && c->v[1] && (poke(c->q.pid, cv + (c->wow ? 0x10 : 0x20), &c->v[1], P(c)) ||
                          poke(c->q.pid, cv + (c->wow ? 0x14 : 0x28), &c->v[1], P(c)))) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (arg(c, a_(c, 5))) {
        uint32_t maxlen = 0x200;
        poke(c->q.pid, arg(c, a_(c, 5)), &maxlen, 4);
    }
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_PORT, &h);
    if (!hv || poke(c->q.pid, arg(c, 0), &hv, P(c))) {
        done(c, hv ? STATUS_ACCESS_VIOLATION : STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    h->name = strdup("\\Windows\\ApiPort");
    done(c, STATUS_SUCCESS);
}

static void connect_view(struct call *c, int64_t r)
{
    if (r < 0 && r > -4096) {
        done(c, STATUS_NO_MEMORY);
        return;
    }
    c->v[1] = (uint64_t)r;
    delegate(c, connect_done, L_mmap, 0, BLOCK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | (c->wow ? MAP_32BIT : 0),
             (uint64_t)-1, 0);
}

static void connect_port(struct call *c, int secure)
{
    char name[512];
    c->v[0] = (uint64_t)secure;
    uint32_t us32[2];
    if (c->wow ? peek(c->q.pid, arg(c, 1), us32, 8) || read_wstr(c, us32[1], us32[0] & 0xFFFF, name, sizeof name)
               : read_ustr(c, arg(c, 1), name, sizeof name)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    size_t n = strlen(name);
    if (n < 8 || strcmp(name + n - 8, "\\ApiPort")) {     /* (any other: an LPC port, nt_port.c's) */
        lpc_connect(c, name, secure);   /* (a 32-bit program's too: nt_port.c reads its layouts, 0219) */
        return;
    }
    /* the client's view of its section: PORT_VIEW Length 0, SectionHandle 8, SectionOffset 0x10, ViewSize 0x18 */
    uint64_t cv = arg(c, 3), sect = 0, size = 0;        /* (i386's PORT_VIEW: 4, 8, 0xC) */
    if (cv && (peek(c->q.pid, cv + (c->wow ? 4 : 8), &sect, P(c)) || peek(c->q.pid, cv + (c->wow ? 0xC : 0x18), &size, P(c)))) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (cv && sect) {
        if (!handle_get(c->q.pid, sect, H_SECTION)) {
            done(c, STATUS_INVALID_HANDLE);
            return;
        }
        c->v[2] = (size + 0xFFF) & ~0xFFFull;
        delegate(c, connect_view, L_mmap, 0, c->v[2], PROT_READ | PROT_WRITE,
                 MAP_SHARED | MAP_ANONYMOUS | (c->wow ? MAP_32BIT : 0), (uint64_t)-1, 0);
        return;
    }
    connect_view(c, 0);
}

void nt_connect_port(struct call *c) { connect_port(c, 0); }
void nt_secure_connect_port(struct call *c) { connect_port(c, 1); }

/* ---- NtRequestWaitReplyPort(port, request, reply): a CSR call ---- */

static uint32_t client_connect(struct call *c, const uint8_t *m)
{
    uint32_t server = *(const uint32_t *)(m + M_DATA(c));     /* CSR_CLIENT_CONNECT: ServerId, ConnectionInfo, its size */
    uint64_t info = c->wow ? *(const uint32_t *)(m + M_DATA(c) + 4) : *(const uint64_t *)(m + MSG_DATA + 8);
    uint32_t size = *(const uint32_t *)(m + M_DATA(c) + 2 * P(c));
    if (verbose)
        fprintf(stderr, "not:   csr: connect to server %u (%u bytes of connection info)\n", server, size);
    if (server == BASESRV)
        return STATUS_SUCCESS;
    if (server == CONSRV) {
        /* CONSOLE_START_INFO: ConsoleHandle, InputWaitHandle, Input-, Output-, ErrorHandle.
           NOT is the console server: no console object yet; the standard
           handles are the process's fds 0, 1, 2 (handles 4, 8, 12); its
           start is over at once (INIT_SUCCESS set) */
        /* ConsoleHandle: the parent's (inherited: kernel32 then keeps the standard handles it was given), else a
           new one (a handle of its own: kernel32 then takes 4, 8, 12 as its standard handles) */
        uint64_t had = 0;
        uint8_t app = 0;
        uint32_t o_app = c->wow ? 252 : 296, o_ctrl = c->wow ? 256 : 304;   /* (i386's CONSOLE_START_INFO: 0xFC) */
        if (size < 7 * (uint32_t)P(c) || peek(c->q.pid, info, &had, P(c)))
            return STATUS_INVALID_PARAMETER;
        uint64_t ctrl = 0;
        if (size > o_app)               /* (CONSRV_API_CONNECTINFO's IsConsoleApp) */
            peek(c->q.pid, info + o_app, &app, 1);
        if (size >= o_ctrl + 2 * P(c))  /* (its CtrlRoutine: run on Ctrl+C) */
            peek(c->q.pid, info + o_ctrl, &ctrl, P(c));
        uint64_t h[7] = { 0, 0, 4, 8, 12, 0, 0 };
        if (!con_connect(c->q.pid, had, app, ctrl, h))   /* (a terminal's console, nt_con.c; else none: Linux's fds.
                                                           A 32-bit program's too, its control routine i386's: run
                                                           on a WoW64 thread, thread_inject's, 0225) */
            h[0] = had ? had : event_new(c->q.pid, 0, 1);
        h[5] = event_new(c->q.pid, 1, 1), h[6] = event_new(c->q.pid, 0, 1);    /* InitEvents: success set */
        uint32_t h32[7];
        for (int i = 0; i < 7; i++)
            h32[i] = (uint32_t)h[i];
        if (c->wow ? poke(c->q.pid, info, h32, sizeof h32) : poke(c->q.pid, info, h, sizeof h))
            return STATUS_INVALID_PARAMETER;
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_PARAMETER;
}

void nt_request_wait_reply_port(struct call *c)
{
    if (port_handle_is_lpc(c->q.pid, arg(c, 0))) {
        nt_request_wait_reply_port_lpc(c);
        return;
    }
    if (!handle_get(c->q.pid, arg(c, 0), H_PORT)) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    uint8_t m[MSG_SIZE];
    if (peek(c->q.pid, arg(c, 1), m, M_DATA(c) + 0x18)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    uint32_t api = *(uint32_t *)(m + M_API(c)), st;
    if (api == 0)                       /* CSRSRV's CsrpClientConnect */
        st = client_connect(c, m);
    else if (api == (BASESRV << 16 | 0)) {      /* BasepCreateProcess: NOT made it already (nt_spawn.c); its
                                                   process group noted (ClientId's process, CreationFlags) */
        uint64_t child = c->wow ? *(uint32_t *)(m + M_DATA(c) + 8) : *(uint64_t *)(m + MSG_DATA + 16);
        uint32_t flags = *(uint32_t *)(m + M_DATA(c) + (c->wow ? 16 : 32));   /* (i386's: two handles, ClientId, flags) */
        if (child)
            con_new_process((int)(child >> 2), c->q.pid, (flags & 0x200 /* CREATE_NEW_PROCESS_GROUP */) != 0);
        st = STATUS_SUCCESS;
    } else if (api == (BASESRV << 16 | 1)) {      /* BasepCreateThread: NOT made it already */
        st = STATUS_SUCCESS;
    } else if (api == (BASESRV << 16 | 3)) {    /* BasepExitProcess: noted (the exit is the process's own) */
        st = STATUS_SUCCESS;
    } else if (api == (BASESRV << 16 | 2)) {    /* BasepGetTempFile: UniqueID (Data + 0), 1..65535 round, never 0 (the
                                                   caller retries 0), as basesrv's counter */
        static uint32_t temp_id;
        uint32_t id = (++temp_id & 0xFFFF) ? temp_id & 0xFFFF : (++temp_id & 0xFFFF);
        uint64_t reply = arg(c, 2) ? arg(c, 2) : arg(c, 1);
        st = poke(c->q.pid, reply + M_DATA(c), &id, 4) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS;
    } else if (api == (BASESRV << 16 | 12) || api == (BASESRV << 16 | 13)) {
        /* BasepSetProcessShutdownParam / BasepGetProcessShutdownParam: ShutdownLevel, ShutdownFlags (Data + 0, + 4),
           kept per process (Windows' default 0x280, 0); nothing shuts processes down in this order here yet */
        static struct { int pid; uint32_t v[2]; } sd[64];
        int k = -1, fr = -1;
        for (int i = 0; i < 64; i++) {
            if (sd[i].pid == c->q.pid)
                k = i;
            if (fr < 0 && (!sd[i].pid || kill(sd[i].pid, 0)))
                fr = i;
        }
        uint64_t reply = arg(c, 2) ? arg(c, 2) : arg(c, 1);
        uint32_t v[2] = { 0x280, 0 };
        if (k >= 0)
            memcpy(v, sd[k].v, sizeof v);
        if ((api & 0xFFFF) == 12) {
            st = peek(c->q.pid, arg(c, 1) + M_DATA(c), v, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS;
            if (!st && (k >= 0 || (k = fr) >= 0)) {
                sd[k].pid = c->q.pid;
                memcpy(sd[k].v, v, sizeof v);
            }
        } else
            st = poke(c->q.pid, reply + M_DATA(c), v, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS;
    } else if ((api >> 16) == CONSRV && con_call(c, api) > 0) {
        return;                         /* (one of NOT's consoles: answered there, now or later) */
    } else if (api == (CONSRV << 16 | 575) || api == (CONSRV << 16 | 576)) {
        /* ConsolepGetCP (575) / ConsolepSetCP (576): ConsoleHandle, CodePage (Data + 8), OutputCP (Data + 12).
           Kept per process (its console's, later); OEM's 437 at first, as Windows (UTF-8 would be truer to a Linux terminal, but programs pass
           WideCharToMultiByte a default character, which it refuses for UTF-8: xcopy printed nothing) */
        uint8_t d[8];
        uint64_t reply = arg(c, 2) ? arg(c, 2) : arg(c, 1);
        st = peek(c->q.pid, arg(c, 1) + M_DATA(c) + P(c), d, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS;
        int out = *(uint32_t *)(d + 4) != 0;
        uint32_t *cp = console_cp(c->q.pid, out);
        if (verbose)
            fprintf(stderr, "not:   csr: %s console %s code page %u\n", (api & 0xFFFF) == 576 ? "set" : "get",
                    out ? "output" : "input", (api & 0xFFFF) == 576 ? *(uint32_t *)d : cp ? *cp : 0);
        if (!st && cp) {
            if ((api & 0xFFFF) == 576)
                *cp = *(uint32_t *)d;
            else
                st = poke(c->q.pid, reply + M_DATA(c) + P(c), cp, 4) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS;
        }
    } else if (api == (CONSRV << 16 | 595)) {   /* ConsolepGetSelectionInfo: ConsoleHandle, Info (Data + 8): flags 0,
                                                   CONSOLE_NO_SELECTION (NOT's consoles: the terminal's own selection, 0161) */
        uint8_t info[12] = { 0 };
        uint64_t reply = arg(c, 2) ? arg(c, 2) : arg(c, 1);
        st = poke(c->q.pid, reply + M_DATA(c) + P(c), info, sizeof info) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS;
    } else if (api == (CONSRV << 16 | 593)) {   /* ConsolepGetLangId: ConsoleHandle, LangId (Data + 8): en-US */
        uint16_t lang = 0x409;
        uint64_t reply = arg(c, 2) ? arg(c, 2) : arg(c, 1);
        st = poke(c->q.pid, reply + M_DATA(c) + P(c), &lang, 2) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS;
    } else if (api == (CONSRV << 16 | 512) || api == (CONSRV << 16 | 520) || api == (CONSRV << 16 | 529) ||
               api == (CONSRV << 16 | 542) || api == (CONSRV << 16 | 522) || api == (CONSRV << 16 | 523) ||
               api == (CONSRV << 16 | 524) || api == (CONSRV << 16 | 550) || api == (CONSRV << 16 | 552) ||
               api == (CONSRV << 16 | 594)) {
        /* ConsolepOpenConsole, GetMode, SetMode, WriteConsole; GetNumberOfInputEvents, GetScreenBufferInfo,
           GetCursorInfo (the probes a program makes of a redirected handle: Windows' answer, ERROR_INVALID_HANDLE;
           ripgrep, 0193); GetTitle (Node, 0195); CreateScreenBuffer (Far's, nt_con.c's once a console is there); Attach (AttachConsole: Firefox's):
           declined while there is no console
           object (the standard handles are Linux's fds): programs then take them as files and use
           ReadFile/WriteFile; claiming a console would send them to WriteConsole */
        if (verbose)
            fprintf(stderr, "not:   csr: console call %u declined (no console object yet)\n", api & 0xFFFF);
        st = STATUS_INVALID_HANDLE;
    } else if (api == (CONSRV << 16 | 547)) {   /* ConsolepVerifyIoHandle: IsValid (Data + 0): no console objects in
                                                   NOT, so none is a console's (kernel32 asks it for its handles) */
        uint32_t no = 0;
        uint64_t reply = arg(c, 2) ? arg(c, 2) : arg(c, 1);
        st = poke(c->q.pid, reply + M_DATA(c), &no, 4) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS;
    } else if (api == (CONSRV << 16 | 582)) {   /* ConsolepGetConsoleWindow: ConsoleHandle, WindowHandle (Data + a
                                                   pointer): none, no console (Qt's GUI programs ask, VLC) */
        uint64_t none = 0, reply = arg(c, 2) ? arg(c, 2) : arg(c, 1);
        st = poke(c->q.pid, reply + M_DATA(c) + P(c), &none, P(c)) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS;
    } else if (api == (CONSRV << 16 | 549)) {   /* ConsolepFree (FreeConsole): nothing kept for it */
        st = STATUS_SUCCESS;
    } else if (api == (USERSRV << 16 | 1029)) {        /* UserpGetThreadConsoleDesktop: ThreadId, ConsoleDesktop
                                                       (Data + 8): none (GetThreadDesktop's first step, since
                                                       ReactOS's 2026 user32) */
        uint64_t none = 0, reply = arg(c, 2) ? arg(c, 2) : arg(c, 1);
        st = poke(c->q.pid, reply + M_DATA(c) + P(c), &none, P(c)) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS;
    } else if (api == (USERSRV << 16 | 1027)) {        /* UserpRegisterServicesProcess: ProcessId (Data + 0); once */
        static uint32_t services_pid;
        uint32_t pid = *(uint32_t *)(m + M_DATA(c));
        st = services_pid ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
        if (!services_pid)
            services_pid = pid;
        if (verbose)
            fprintf(stderr, "not:   csr: services process %u\n", pid);
    } else {
        fprintf(stderr, "not: csr: server %u call %u not implemented\n", api >> 16, api & 0xFFFF);
        st = STATUS_NOT_IMPLEMENTED;
    }
    uint64_t reply = arg(c, 2) ? arg(c, 2) : arg(c, 1);
    if (reply != arg(c, 1) && poke(c->q.pid, reply, m, M_DATA(c))) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, poke(c->q.pid, reply + M_STATUS(c), &st, 4) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

void nt_register_thread_terminate_port(struct call *c)
{
    done(c, handle_get(c->q.pid, arg(c, 0), H_PORT) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE);
}

/* ---- NtWow64Call(kind, args): a 32-bit program's calls that Wine's wow64 has no thunk for (WoW64, 0200) ----
   notext's Wow64SystemServiceEx sends them here: kind 1 NtConnectPort, 2 NtSecureConnectPort, 3
   NtRequestWaitReplyPort, 4 NtRegisterThreadTerminatePort (CSR's: no LPC thunks in Wine), 5 NtCreateThread
   (nt_thread.c: Wine's is a stub), 7 NtCreateProcessEx (nt_spawn.c: Wine 11's a stub too); 8-16 an LPC server's
   (nt_port.c, 0219: Wine's stubs): NtCreatePort, NtCreateWaitablePort, NtListenPort, NtAcceptConnectPort,
   NtCompleteConnectPort, NtReplyPort, NtReplyWaitReceivePort, ...Ex, NtRequestPort; args the 32-bit call's
   arguments (ULONGs, in the client). They become the call's own (zero-extended), the structures behind them read
   in i386's layouts (c->wow) */
void nt_wow64_call(struct call *c)
{
    uint32_t kind = (uint32_t)arg(c, 0), a32[16];
    if ((kind & 0xFF) == 6) {           /* (win32k's: kind 6 | its i386 number << 8, its arguments at arg 1) */
        uint64_t at6 = arg(c, 1);
        if (!at6 || peek(c->q.pid, at6, a32, sizeof a32)) {
            done_value(c, 0);
            return;
        }
        wow64_w32k(c, kind >> 8, a32, 16);
        return;
    }
    uint64_t at = arg(c, 1);
    if (!at || peek(c->q.pid, at, a32, sizeof a32)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    for (int i = 0; i < 4; i++)
        c->q.arg[i] = a32[i];
    for (int i = 0; i < 12; i++)
        c->sa[i] = a32[4 + i];
    c->sa_n = 12;
    c->wow = 1;
    switch (kind) {
    case 1: nt_connect_port(c); return;
    case 2: nt_secure_connect_port(c); return;
    case 3: nt_request_wait_reply_port(c); return;
    case 4: nt_register_thread_terminate_port(c); return;
    case 5: nt_wow64_create_thread(c); return;
    case 7: nt_create_process_ex(c); return;
    case 8: case 9: nt_create_port(c); return;
    case 10: nt_listen_port(c); return;
    case 11: nt_accept_connect_port(c); return;
    case 12: nt_complete_connect_port(c); return;
    case 13: nt_reply_port(c); return;
    case 14: nt_reply_wait_receive_port(c); return;
    case 15: nt_reply_wait_receive_port_ex(c); return;
    case 16: nt_request_port(c); return;
    }
    done(c, STATUS_INVALID_PARAMETER);
}
