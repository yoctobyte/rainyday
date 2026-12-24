/* NOT's win32k (ticket 0084, M4; the owner's 12-07 direction: our own,
   against ReactOS's interface, so ReactOS's user32 and gdi32 run
   unmodified). The calls numbered from 0x1000 (not/w32ksvc.lst), and the
   memory win32k shares with every GUI process, which user32 and gdi32
   read directly: the SERVERINFO (gpsi), USER's handle table, GDI's
   handle table. Their layouts: not/w32k_layout.h, generated from
   ReactOS's headers (tools/w32k-layout.sh).

   The shared area: one file ($NOT_WIN32K, default /run/not-win32k), NOT's
   view read-write, each client's read-only, mapped into it (delegated) at
   its first win32k call, wherever its mmap puts it. As on Windows, the
   pointers inside it are "server" addresses (W32K_SERVER + offset) that
   user32 turns into its own with SHAREDINFO's ulSharedDelta; only the
   top ones (psi, aheList, the PEB's GdiSharedHandleTable) are the
   client's own.

   So far: what user32's and gdi32's DllMains need (no windows yet). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "nt_font.h"
#include "w32k.h"
#include "w32k_backend.h"
#include "w32k_layout32.h"

#define W32K_PATH "/run/not-win32k"
_Static_assert(OFF_HE + N_HE * W32K_USER_HANDLE_ENTRY_SIZE <= OFF_GDI, "USER's handles overlap GDI's");
_Static_assert(OFF_GDI + W32K_GDI_SHARED_HANDLE_TABLE_SIZE <= OFF_DESK, "GDI's handles overlap the desktop");

#define USER_VERSION 0x00050000u                /* (MAKELONG(0, 5): ReactOS's, Windows 2003's) */

uint8_t *w32k_area;                             /* NOT's view; 0: no win32k */
#define area w32k_area
static char area_path[256];

#define SET32(off, v) (*(uint32_t *)(area + (off)) = (uint32_t)(v))
#define SET64(off, v) (*(uint64_t *)(area + (off)) = (uint64_t)(v))

/* the system's metrics and colours: a 1024x768 screen, Windows' classic look */
static const struct { int i, v; } met[] = {     /* (at 96 dpi) */
    { 0, 1024 }, { 1, 768 },                /* SM_CXSCREEN, SM_CYSCREEN */
    { 2, 16 }, { 3, 16 },                   /* SM_CXVSCROLL, SM_CYHSCROLL */
    { 4, 18 },                              /* SM_CYCAPTION */
    { 5, 1 }, { 6, 1 },                     /* SM_CXBORDER, SM_CYBORDER */
    { 7, 3 }, { 8, 3 },                     /* SM_CXDLGFRAME, SM_CYDLGFRAME */
    { 9, 16 }, { 10, 16 },                  /* SM_CYVTHUMB, SM_CXHTHUMB */
    { 11, 32 }, { 12, 32 },                 /* SM_CXICON, SM_CYICON */
    { 13, 32 }, { 14, 32 },                 /* SM_CXCURSOR, SM_CYCURSOR */
    { 15, 18 },                             /* SM_CYMENU */
    { 16, 1024 }, { 17, 768 - 28 },         /* SM_CXFULLSCREEN, SM_CYFULLSCREEN */
    { 19, 1 },                              /* SM_MOUSEPRESENT */
    { 20, 16 }, { 21, 16 },                 /* SM_CYVSCROLL, SM_CXHSCROLL */
    { 28, 112 }, { 29, 27 },                /* SM_CXMIN, SM_CYMIN */
    { 30, 16 }, { 31, 16 },                 /* SM_CXSIZE, SM_CYSIZE */
    { 32, 4 }, { 33, 4 },                   /* SM_CXFRAME, SM_CYFRAME */
    { 34, 112 }, { 35, 27 },                /* SM_CXMINTRACK, SM_CYMINTRACK */
    { 36, 4 }, { 37, 4 },                   /* SM_CXDOUBLECLK, SM_CYDOUBLECLK */
    { 38, 75 }, { 39, 75 },                 /* SM_CXICONSPACING, SM_CYICONSPACING */
    { 43, 3 },                              /* SM_CMOUSEBUTTONS */
    { 45, 2 }, { 46, 2 },                   /* SM_CXEDGE, SM_CYEDGE */
    { 47, 160 }, { 48, 24 },                /* SM_CXMINSPACING, SM_CYMINSPACING */
    { 49, 16 }, { 50, 16 },                 /* SM_CXSMICON, SM_CYSMICON */
    { 51, 15 }, { 52, 15 }, { 53, 15 },     /* SM_CYSMCAPTION, SM_CXSMSIZE, SM_CYSMSIZE */
    { 54, 18 }, { 55, 18 },                 /* SM_CXMENUSIZE, SM_CYMENUSIZE */
    { 56, 8 },                              /* SM_ARRANGE: ARW_HIDE */
    { 57, 160 }, { 58, 24 },                /* SM_CXMINIMIZED, SM_CYMINIMIZED */
    { 59, 1036 }, { 60, 780 },              /* SM_CXMAXTRACK, SM_CYMAXTRACK */
    { 61, 1032 }, { 62, 776 },              /* SM_CXMAXIMIZED, SM_CYMAXIMIZED */
    { 63, 3 },                              /* SM_NETWORK */
    { 68, 4 }, { 69, 4 },                   /* SM_CXDRAG, SM_CYDRAG */
    { 71, 13 }, { 72, 13 },                 /* SM_CXMENUCHECK, SM_CYMENUCHECK */
    { 75, 1 },                              /* SM_MOUSEWHEELPRESENT */
    { 78, 1024 }, { 79, 768 },              /* SM_CXVIRTUALSCREEN, SM_CYVIRTUALSCREEN */
    { 80, 1 }, { 81, 1 },                   /* SM_CMONITORS, SM_SAMEDISPLAYFORMAT */
    { 83, 2 }, { 84, 2 },                   /* SM_CXFOCUSBORDER, SM_CYFOCUSBORDER */
};


/* the metrics that are sizes of NOT's own UI (captions, frames, scroll bars, menus, icons) scale with the host's
   DPI (the owner, 12-22); the screen's, counts, flags and the one-pixel lines (borders, edges, focus) do not. On a
   change, windows made from then on get the new frames; the ones there are repainted. */
static int met_scaled(int i)
{
    switch (i) {
    case 0: case 1: case 5: case 6: case 16: case 17: case 19: case 36: case 37: case 43: case 45: case 46:
    case 56: case 59: case 60: case 61: case 62: case 63: case 68: case 69: case 75: case 78: case 79: case 80:
    case 81: case 83: case 84:
        return 0;
    }
    return 1;
}

void metrics_dpi(void)
{
    uint32_t si = OFF_SI;
    for (size_t i = 0; i < sizeof met / sizeof met[0]; i++)
        SET32(si + W32K_SERVERINFO_aiSysMet + 4 * met[i].i, met_scaled(met[i].i) ? dpi_px(met[i].v) : met[i].v);
    {   /* icon spacing for the UI face's line (75 for Tahoma -11's 13 pixels, as Windows; NOT's own face is
           taller and wider: two lines of an icon's title fit, as Windows') */
        struct logfont lf = { .height = dpi_px(-11), .weight = 400 };
        static const char t[] = "Tahoma";
        for (int i = 0; t[i]; i++)
            lf.face[i] = (uint16_t)t[i];
        struct font *f = font_realize(&lf);
        int32_t line = f ? font_metrics(f)->height : dpi_px(13), sp = 75 * line / 13;
        if (sp > dpi_px(75)) {
            SET32(si + W32K_SERVERINFO_aiSysMet + 4 * 38, (uint32_t)sp);
            SET32(si + W32K_SERVERINFO_aiSysMet + 4 * 39, (uint32_t)sp);
        }
    }
    SET32(si + W32K_SERVERINFO_dpiSystem, host_dpi);
    *(uint16_t *)(area + si + W32K_SERVERINFO_dmLogPixels) = (uint16_t)host_dpi;
}

static void serverinfo_fill(void)
{
    uint32_t si = OFF_SI;
    metrics_dpi();
    static const uint32_t rgb[31] = {           /* COLOR_SCROLLBAR.. : the classic scheme, 0x00BBGGRR */
        0xC8D0D4, 0x985A3A, 0x6A240A, 0x808080, 0xC8D0D4, 0xFFFFFF, 0x000000, 0x000000,
        0x000000, 0xFFFFFF, 0xC8D0D4, 0xC8D0D4, 0x808080, 0x6A240A, 0xFFFFFF, 0xC8D0D4,
        0x808080, 0x808080, 0x000000, 0xC8D0D4, 0xFFFFFF, 0x404040, 0xC8D0D4, 0x000000,
        0xE1FFFF, 0xB5B5B5, 0x800000, 0xF0CAA6, 0xC0C0C0, 0xC8D0D4, 0xC8D0D4,
    };
    memcpy(area + si + W32K_SERVERINFO_argbSystem, rgb, sizeof rgb);
    memcpy(area + si + W32K_SERVERINFO_argbSystemUnmatched, rgb, sizeof rgb);
    SET32(si + W32K_SERVERINFO_cxSysFontChar, 7);
    SET32(si + W32K_SERVERINFO_cySysFontChar, 16);
    SET32(si + W32K_SERVERINFO_dtCaretBlink, 530);
    SET32(si + W32K_SERVERINFO_ucWheelScrollLines, 3);
    SET32(si + W32K_SERVERINFO_ucWheelScrollChars, 3);
    SET32(si + W32K_SERVERINFO_dtScroll, 50);
    SET32(si + W32K_SERVERINFO_dtLBSearch, 1000);
    SET32(si + W32K_SERVERINFO_uCaretWidth, 1);
    SET32(si + W32K_SERVERINFO_rcScreenReal + 8, 1024);
    SET32(si + W32K_SERVERINFO_rcScreenReal + 12, 768);
    *(uint16_t *)(area + si + W32K_SERVERINFO_BitCount) = 32;
    area[si + W32K_SERVERINFO_Planes] = 1;
    area[si + W32K_SERVERINFO_BitsPixel] = 32;
    *(uint16_t *)(area + si + W32K_SERVERINFO_UILangID) = host_ui_lang();   /* (the host's: 0117) */
    SET64(si + W32K_SERVERINFO_cHandleEntries, N_HE);
    SET32(si + W32K_SERVERINFO_cbHandleTable, N_HE * W32K_USER_HANDLE_ENTRY_SIZE);
    for (int i = 0; i < 256; i++) {             /* (OEM and ANSI the same: the terminal is UTF-8) */
        area[si + W32K_SERVERINFO_acOemToAnsi + i] = (uint8_t)i;
        area[si + W32K_SERVERINFO_acAnsiToOem + i] = (uint8_t)i;
    }
    SET64(OFF_HT + W32K_USER_HANDLE_TABLE_handles, W32K_SERVER + OFF_HE);
    SET32(OFF_HT + W32K_USER_HANDLE_TABLE_nb_handles, 0);
    SET32(OFF_HT + W32K_USER_HANDLE_TABLE_allocated_handles, N_HE);
}

/* the area made, NOT's view of it; once, at start; without it no GUI calls */
void w32k_init(void)
{
    const char *p = getenv("NOT_WIN32K") ? getenv("NOT_WIN32K") : W32K_PATH;
    char tmp[300];
    snprintf(area_path, sizeof area_path, "%s", p);
    snprintf(tmp, sizeof tmp, "%s.%d", p, (int)getpid());
    int fd = open(tmp, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || ftruncate(fd, W32K_SIZE) < 0) {
        fprintf(stderr, "not: win32k's shared area %s: %s\n", tmp, strerror(errno));
        if (fd >= 0)
            close(fd);
        return;
    }
    void *m = mmap(0, W32K_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED || rename(tmp, p) < 0) {
        fprintf(stderr, "not: win32k's shared area %s: %s\n", p, strerror(errno));
        if (m != MAP_FAILED)
            munmap(m, W32K_SIZE);
        unlink(tmp);
        return;
    }
    area = m;
    serverinfo_fill();
    win_init();
    gdi_init();
    {                                   /* (the system font's own metrics, once its face can be read) */
        int32_t cx = 7, cy = 16;
        gdi_system_font_info(area + OFF_SI + W32K_SERVERINFO_tmSysFont, &cx, &cy);
        A32(OFF_SI + W32K_SERVERINFO_cxSysFontChar) = (uint32_t)cx;
        A32(OFF_SI + W32K_SERVERINFO_cySysFontChar) = (uint32_t)cy;
    }
    display_init();
}

/* ---- each GUI process's view ---- */

#define NPROC 64
static struct { int pid, wow; uint64_t base; } procs[NPROC];

uint64_t w32k_view(int pid)
{
    for (int i = 0; i < NPROC; i++)
        if (procs[i].pid == pid)
            return procs[i].base;
    return 0;
}

int w32k_wow(int pid)
{
    for (int i = 0; i < NPROC; i++)
        if (procs[i].pid == pid)
            return procs[i].wow;
    return 0;
}

uint64_t w32k_server(int pid)
{
    return w32k_wow(pid) ? W32K_SERVER32 : W32K_SERVER;
}

int w32k_procs(void)                    /* (the processes with the area mapped: NOT_STATS says) */
{
    int n = 0;
    for (int i = 0; i < NPROC; i++)
        n += procs[i].pid != 0;
    return n;
}

void w32k_gone(int pid)
{
    win_gone(pid);
    gdi_gone(pid);
    for (int i = 0; i < NPROC; i++)
        if (procs[i].pid == pid)
            procs[i].pid = 0;
}

/* c->v[9]: what follows (attached), v[10]: the fd */
typedef void then_fn(struct call *c, uint64_t base);

static void attach_closed(struct call *c, int64_t r)
{
    (void)r;
    then_fn *then = (then_fn *)(uintptr_t)c->v[9];
    then(c, w32k_view(c->q.pid));
}

static void attach_mapped(struct call *c, int64_t r)
{
    if (r < 0 && r > -4096) {
        fprintf(stderr, "not: win32k: mapping into %d: %s\n", c->q.pid, strerror((int)-r));
    } else {
        for (int i = 0; i < NPROC; i++)
            if (!procs[i].pid) {
                procs[i].pid = c->q.pid;
                procs[i].base = (uint64_t)r;
                procs[i].wow = (int)c->v[8];
                break;
            }
        /* the PEB's GdiSharedHandleTable (the client's view) and the batch limit gdi32 takes from
           GdiDCAttributeList: there from the start, as Windows has them (user32 sets gdi32 up,
           GdiProcessSetup, before gdi32's own NtGdiInit) */
        uint64_t peb = peb_of(c), t = (uint64_t)r + OFF_GDI;
        uint32_t batch = 20, peb32 = 0, t32 = (uint32_t)t;
        if (c->v[8] && c->q.teb && !peek(c->q.pid, c->q.teb + W32K_TEB32_OFFSET + W32K32_TEB_ProcessEnvironmentBlock,
                                          &peb32, 4) && peb32) {    /* (a WoW64 process: its PEB32's, gdi32's) */
            poke(c->q.pid, peb32 + W32K32_PEB_GdiSharedHandleTable, &t32, 4);
            poke(c->q.pid, peb32 + W32K32_PEB_GdiDCAttributeList, &batch, 4);
        }
        if (peb) {
            poke(c->q.pid, peb + W32K_PEB_GdiSharedHandleTable, &t, 8);
            poke(c->q.pid, peb + W32K_PEB_GdiDCAttributeList, &batch, 4);
        }
    }
    delegate(c, attach_closed, L_close, c->v[10], 0, 0, 0, 0, 0);
}

static void attach_opened(struct call *c, int64_t r)
{
    if (r < 0) {
        fprintf(stderr, "not: win32k: %s in %d: %s\n", area_path, c->q.pid, strerror((int)-r));
        ((then_fn *)(uintptr_t)c->v[9])(c, 0);
        return;
    }
    c->v[10] = (uint64_t)r;
    delegate(c, attach_mapped, L_mmap, 0, W32K_SIZE, PROT_READ, MAP_SHARED, (uint64_t)r, 0);
}

/* the client's view of the area (mapped at its first call), to then; base 0: none */
static void attach(struct call *c, then_fn *then)
{
    uint64_t b = w32k_view(c->q.pid);
    if (b || !area) {
        then(c, b);
        return;
    }
    c->v[9] = (uint64_t)(uintptr_t)then;
    c->v[8] = (uint64_t)c->wow;          /* (a 32-bit user32's call maps the i386 area: nt_w32k32.c. A 64-bit user32 in a WoW64 process would get the x64 one: none loads there) */
    if (c->v[8] && !w32k32_init(area_path)) {
        then(c, 0);
        return;
    }
    const char *path = c->v[8] ? w32k_area32_path : area_path;
    uint64_t p = scratch(c, 0, path, strlen(path) + 1);
    delegate(c, attach_opened, L_openat, (uint64_t)-100 /* AT_FDCWD */, p, O_RDONLY | O_CLOEXEC, 0, 0, 0);
}

/* ---- the calls ---- */

/* NtGdiInit(): gdi32's first call: the process's attribute file (nt_gdi.c),
   mapped read-write: v[10] its fd. (The PEB's GDI fields: at attach) */
static void gdi_file_closed(struct call *c, int64_t r)
{
    (void)r;
    done_value(c, 1);
}

static void gdi_file_mmapped(struct call *c, int64_t r)
{
    if (r < 0 && r > -4096) {
        fprintf(stderr, "not: gdi: mapping into %d: %s\n", c->q.pid, strerror((int)-r));
        gdi_file_mapped(c->q.pid, 0);
    } else
        gdi_file_mapped(c->q.pid, (uint64_t)r);
    delegate(c, gdi_file_closed, L_close, c->v[10], 0, 0, 0, 0, 0);
}

static void gdi_file_opened(struct call *c, int64_t r)
{
    if (r < 0) {
        fprintf(stderr, "not: gdi: its file in %d: %s\n", c->q.pid, strerror((int)-r));
        done_value(c, 0);
        return;
    }
    c->v[10] = (uint64_t)r;
    delegate(c, gdi_file_mmapped, L_mmap, 0, 1u << 20, PROT_READ | PROT_WRITE, MAP_SHARED, (uint64_t)r, 0);
}

static void gdi_init_attached(struct call *c, uint64_t base)
{
    if (!base) {
        done_value(c, 0);
        return;
    }
    const char *f = gdi_file_open(c->q.pid);
    if (!f) {
        done_value(c, 0);
        return;
    }
    uint64_t p = scratch(c, 0, f, strlen(f) + 1);
    delegate(c, gdi_file_opened, L_openat, (uint64_t)-100 /* AT_FDCWD */, p, O_RDWR | O_CLOEXEC, 0, 0, 0);
}

void nt_gdi_init(struct call *c)
{
    attach(c, gdi_init_attached);
}

/* NtUserProcessConnect(process, USERCONNECT *, size): the SHAREDINFO */
static void connect_attached(struct call *c, uint64_t base)
{
    uint64_t uc = arg(c, 1);
    if (!base) {
        done(c, STATUS_UNSUCCESSFUL);
        return;
    }
    if (w32k_wow(c->q.pid)) {           /* (i386's USERCONNECT, its pointers 32-bit) */
        uint8_t b[W32K32_USERCONNECT_SIZE];
        memset(b, 0, sizeof b);
        uint8_t *si = b + W32K32_USERCONNECT_siClient;
        *(uint32_t *)(b + W32K32_USERCONNECT_ulVersion) = USER_VERSION;
        *(uint32_t *)(b + W32K32_USERCONNECT_ulCurrentVersion) = USER_VERSION;
        *(uint32_t *)(si + W32K32_SHAREDINFO_psi) = (uint32_t)(base + OFF_SI);
        *(uint32_t *)(si + W32K32_SHAREDINFO_aheList) = (uint32_t)(base + OFF_HT);
        *(uint32_t *)(si + W32K32_SHAREDINFO_ulSharedDelta) = W32K_SERVER32 - (uint32_t)base;
        w32k32_mirror();
        done(c, poke(c->q.pid, uc, b, sizeof b) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
        return;
    }
    uint8_t b[W32K_USERCONNECT_SIZE];
    memset(b, 0, sizeof b);
    uint8_t *si = b + W32K_USERCONNECT_siClient;
    *(uint32_t *)(b + W32K_USERCONNECT_ulVersion) = USER_VERSION;
    *(uint32_t *)(b + W32K_USERCONNECT_ulCurrentVersion) = USER_VERSION;
    *(uint64_t *)(si + W32K_SHAREDINFO_psi) = base + OFF_SI;
    *(uint64_t *)(si + W32K_SHAREDINFO_aheList) = base + OFF_HT;
    *(uint64_t *)(si + W32K_SHAREDINFO_ulSharedDelta) = W32K_SERVER - base;
    done(c, poke(c->q.pid, uc, b, sizeof b) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

void nt_user_process_connect(struct call *c)
{
    if ((uint32_t)arg(c, 2) != (c->wow ? W32K32_USERCONNECT_SIZE : W32K_USERCONNECT_SIZE)) {
        done(c, STATUS_INFO_LENGTH_MISMATCH);
        return;
    }
    attach(c, connect_attached);
}

/* NtUserInitializeClientPfnArrays(pfnClientA, pfnClientW, pfnClientWorker,
   hmodUser): user32's window procedures, into the SERVERINFO (which
   user32 reads them back from); the first process's, as Windows */
uint64_t user32_hmod;

void nt_user_initialize_client_pfn_arrays(struct call *c)
{
    static int set;
    if (c->wow) {                       /* (a 32-bit user32's: the i386 SERVERINFO's, nt_w32k32.c) */
        uint8_t a[92], w[92], k[44];
        if (peek(c->q.pid, arg(c, 0), a, sizeof a) || peek(c->q.pid, arg(c, 1), w, sizeof w) ||
            peek(c->q.pid, arg(c, 2), k, sizeof k)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
        w32k32_client_pfns(a, w, k);
        done(c, STATUS_SUCCESS);
        return;
    }
    if (area && !set) {
        uint8_t a[184], w[184], k[88];
        if (peek(c->q.pid, arg(c, 0), a, sizeof a) || peek(c->q.pid, arg(c, 1), w, sizeof w) ||
            peek(c->q.pid, arg(c, 2), k, sizeof k)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
        memcpy(area + OFF_SI + W32K_SERVERINFO_apfnClientA, a, sizeof a);
        memcpy(area + OFF_SI + W32K_SERVERINFO_apfnClientW, w, sizeof w);
        memcpy(area + OFF_SI + W32K_SERVERINFO_apfnClientWorker, k, sizeof k);
        user32_hmod = arg(c, 3);
        set = 1;
    }
    done(c, STATUS_SUCCESS);
}

/* NtUserCallOneParam(param, routine): user32's many small calls, by routine.
   NOT's own test routine (with NOT_TEST set): a callback, KernelCallbackTable[param >> 48](&param, 8),
   whose result (its first 8 bytes, else its status) the call returns */
#define ROUTINE_NOT_TEST 0x7E57

static void test_back(struct call *c, void *state, const void *result, uint32_t len, uint32_t status)
{
    (void)state;
    callback_finish(c, len >= 8 ? *(const uint64_t *)result : status);
}

void nt_user_call_one_param(struct call *c)
{
    uint64_t param = arg(c, 0);
    uint32_t routine = (uint32_t)arg(c, 1);
    if (routine == ROUTINE_NOT_TEST && getenv("NOT_TEST")) {
        user_callback(c, (uint32_t)(param >> 48), &param, 8, test_back, 0);
        return;
    }
    if (win_call_one_param(c, param, routine))
        return;
    fprintf(stderr, "not: NtUserCallOneParam: routine %#x not implemented\n", routine);
    done_value(c, 0);
}

