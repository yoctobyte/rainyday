/* NOT's win32k for 32-bit programs (ticket 0203, under 0200): the i386 mirror of the shared area.

   ReactOS's i386 user32 and gdi32 read win32k's shared area themselves, in i386 layouts; NOT keeps x64's
   (nt_w32k.c and on). So a second area, i386, one per NOT as the first: each WoW64 process maps it (below
   4 GiB: delegate's mmap gives it MAP_32BIT) in place of the first, and NOT converts into it what the first holds.
   Every i386 structure here is no bigger than its x64 one, so an object is mirrored at the same offset and a
   server pointer is translated by its base alone; arrays with their own stride (USER's and GDI's handle
   entries) get their i386 stride from the same base offset.

   The fields: not/w32k_mirror.h (tools/mkw32kmirror.py, from not/w32k_layout.h and not/w32k_layout32.h), and one
   rule: the same size: copied; 8 -> 4 (or an array of them): a value inside the x64 area's server range -> the
   i386 one's, else truncated (handles, a 32-bit program's own pointers, -1); the three structures with mixed
   fields (MSG, LARGE_UNICODE_STRING, DPISERVERINFO) by hand.

   Per-bitness parts are kept apart, as Windows': SERVERINFO's apfnClient* are user32's procedures, the i386
   one's the first WoW64 process's (NtUserInitializeClientPfnArrays).

   When: w32k32_mirror(), at a WoW64 process's win32k calls (their start and their answer). So far: SERVERINFO,
   USER's handle table, GDI's, DESKTOPINFO, the GUI threads' CLIENTTHREADINFO; windows, classes, menus next. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "w32k.h"
#include "w32k_layout32.h"
#include "w32k_mirror.h"

uint8_t *w32k_area32;                           /* NOT's view of the i386 area; 0: none (yet) */
char w32k_area32_path[300];

static uint8_t apfn32[W32K32_SERVERINFO_apfnClientWorker + 44 - W32K32_SERVERINFO_apfnClientA];
static int apfn32_set;

/* the i386 area made (once, at the first WoW64 process's first win32k call); 0 if it cannot be */
int w32k32_init(const char *path64)
{
    if (w32k_area32)
        return 1;
    if (!w32k_area)
        return 0;
    char tmp[320];
    snprintf(w32k_area32_path, sizeof w32k_area32_path, "%s32", path64);
    snprintf(tmp, sizeof tmp, "%s.%d", w32k_area32_path, (int)getpid());
    int fd = open(tmp, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || ftruncate(fd, W32K_SIZE) < 0) {
        fprintf(stderr, "not: win32k's i386 area %s: %s\n", tmp, strerror(errno));
        if (fd >= 0)
            close(fd);
        return 0;
    }
    void *m = mmap(0, W32K_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED || rename(tmp, w32k_area32_path) < 0) {
        fprintf(stderr, "not: win32k's i386 area %s: %s\n", w32k_area32_path, strerror(errno));
        if (m != MAP_FAILED)
            munmap(m, W32K_SIZE);
        unlink(tmp);
        return 0;
    }
    w32k_area32 = m;
    w32k32_mirror();
    return 1;
}

static uint32_t ptr32(uint64_t v)               /* (one pointer-sized value, by the rule) */
{
    if (v >= W32K_SERVER && v < W32K_SERVER + W32K_SIZE)
        return W32K_SERVER32 + (uint32_t)(v - W32K_SERVER);
    return (uint32_t)v;
}

static void bits(const uint8_t *s, uint32_t from, uint8_t *d, uint32_t to, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        uint32_t a = from + i, b = to + i;
        if (s[a >> 3] >> (a & 7) & 1)
            d[b >> 3] |= (uint8_t)(1u << (b & 7));
        else
            d[b >> 3] &= (uint8_t)~(1u << (b & 7));
    }
}

/* one structure, x64 at s to i386 at d */
void w32k32_conv(const struct mfield *mf, const uint8_t *s, uint8_t *d)
{
    for (; mf->z64; mf++) {
        const uint8_t *a = s + mf->o64;
        uint8_t *b = d + mf->o32;
        if (mf->bit) {
            bits(s, mf->o64, d, mf->o32, mf->z64);
            continue;
        }
        if (mf->z64 == mf->z32) {
            memcpy(b, a, mf->z64);
            continue;
        }
        if (mf->z64 == 2 * mf->z32 && mf->z64 % 8 == 0) {   /* (pointer-sized values, or an array of them) */
            for (unsigned i = 0; i < mf->z64 / 8u; i++) {
                uint64_t v;
                memcpy(&v, a + 8 * i, 8);
                uint32_t w = ptr32(v);
                memcpy(b + 4 * i, &w, 4);
            }
            continue;
        }
        uint32_t w[7];
        uint64_t q;
        switch (mf->z64) {
        case 16:                        /* LARGE_UNICODE_STRING: Length, MaximumLength:31 + bAnsi:1, Buffer */
            memcpy(b, a, 8);
            memcpy(&q, a + 8, 8);
            w[0] = ptr32(q);
            memcpy(b + 8, w, 4);
            break;
        case 40:                        /* DPISERVERINFO: gclBorder, hCaptionFont, hMsgFont, cx/cyMsgFontChar, wMaxBtnSize */
            memcpy(&w[0], a, 4);
            memcpy(&q, a + 8, 8), w[1] = ptr32(q);
            memcpy(&q, a + 16, 8), w[2] = ptr32(q);
            memcpy(&w[3], a + 24, 12);
            memcpy(b, w, 24);
            break;
        case 48:                        /* MSG: hwnd, message, wParam, lParam, time, pt */
            memcpy(&q, a, 8), w[0] = ptr32(q);
            memcpy(&w[1], a + 8, 4);
            memcpy(&q, a + 16, 8), w[2] = (uint32_t)q;
            memcpy(&q, a + 24, 8), w[3] = (uint32_t)q;
            memcpy(&w[4], a + 32, 12);
            memcpy(b, w, 28);
            break;
        default:
            memset(b, 0, mf->z32);
        }
    }
}

/* the i386 area brought up to the x64 one's state */
void w32k32_mirror(void)
{
    uint8_t *x = w32k_area, *y = w32k_area32;
    if (!x || !y)
        return;
    w32k32_conv(mf_SERVERINFO, x + OFF_SI, y + OFF_SI);
    if (apfn32_set)
        memcpy(y + OFF_SI + W32K32_SERVERINFO_apfnClientA, apfn32, sizeof apfn32);
    else
        memset(y + OFF_SI + W32K32_SERVERINFO_apfnClientA, 0, sizeof apfn32);
    *(uint32_t *)(y + OFF_SI + W32K32_SERVERINFO_cbHandleTable) = N_HE * W32K32_USER_HANDLE_ENTRY_SIZE;
    w32k32_conv(mf_USER_HANDLE_TABLE, x + OFF_HT, y + OFF_HT);
    for (uint32_t i = 0; i < N_HE; i++)
        w32k32_conv(mf_USER_HANDLE_ENTRY, x + OFF_HE + i * W32K_USER_HANDLE_ENTRY_SIZE,
                    y + OFF_HE + i * W32K32_USER_HANDLE_ENTRY_SIZE);
    {   /* GDI's: the entries (UserData: the owner's own address of its attribute file, below 4 GiB in a WoW64
           process), then the table's tail */
        const uint32_t n = W32K_GDI_SHARED_HANDLE_TABLE_DevCaps / W32K_GDI_TABLE_ENTRY_SIZE;
        for (uint32_t i = 0; i < n; i++)
            w32k32_conv(mf_GDI_TABLE_ENTRY, x + OFF_GDI + i * W32K_GDI_TABLE_ENTRY_SIZE,
                        y + OFF_GDI + i * W32K32_GDI_TABLE_ENTRY_SIZE);
        memcpy(y + OFF_GDI + W32K32_GDI_SHARED_HANDLE_TABLE_DevCaps, x + OFF_GDI + W32K_GDI_SHARED_HANDLE_TABLE_DevCaps,
               W32K_GDI_SHARED_HANDLE_TABLE_flDeviceUniq - W32K_GDI_SHARED_HANDLE_TABLE_DevCaps);
    }
    uint32_t di = w32k_desk_info();
    if (di)
        w32k32_conv(mf_DESKTOPINFO, x + di, y + di);
    for (int i = 0; ; i++) {
        uint32_t cti = win_cti(i);
        if (cti == (uint32_t)-1)
            break;
        if (cti)
            w32k32_conv(mf_CLIENTTHREADINFO, x + cti, y + cti);
    }
}

/* NtUserInitializeClientPfnArrays from a WoW64 process: the i386 SERVERINFO's (its own: the first one's) */
void w32k32_client_pfns(const uint8_t *a, const uint8_t *w, const uint8_t *k)
{
    if (apfn32_set)
        return;
    memcpy(apfn32, a, 92);
    memcpy(apfn32 + (W32K32_SERVERINFO_apfnClientW - W32K32_SERVERINFO_apfnClientA), w, 92);
    memcpy(apfn32 + (W32K32_SERVERINFO_apfnClientWorker - W32K32_SERVERINFO_apfnClientA), k, 44);
    apfn32_set = 1;
    w32k32_mirror();
}

/* a CLIENTINFO field of a WoW64 thread's TEB32, by its x64 offset (its i386 one from the mirror's table): the
   value n bytes as x64's, narrowed by the rule */
int w32k32_ci_poke(int pid, uint64_t teb, uint32_t o64, const void *v, uint32_t n)
{
    for (const struct mfield *f = mf_CLIENTINFO; f->z64; f++)
        if (f->o64 == o64 && !f->bit) {
            uint8_t b[256];
            memset(b, 0, sizeof b);
            if (f->z64 == f->z32 || n < f->z64)
                memcpy(b, v, n < f->z32 ? n : f->z32);
            else
                w32k32_conv(&(const struct mfield[]){ { 0, f->z64, 0, f->z32, 0 }, { 0, 0, 0, 0, 0 } }[0], v, b);
            return poke(pid, teb + W32K_TEB32_OFFSET + W32K32_TEB_Win32ClientInfo + f->o32, b,
                        n < f->z64 ? n : f->z32);
        }
    return -1;
}

int w32k32_ci_peek(int pid, uint64_t teb, uint32_t o64, void *v, uint32_t n)
{
    for (const struct mfield *f = mf_CLIENTINFO; f->z64; f++)
        if (f->o64 == o64 && !f->bit) {
            memset(v, 0, n);
            if (f->z32 == 4 && n == 8) {        /* (a pointer-sized one: widened, -1s sign-extended) */
                int32_t w;
                if (peek(pid, teb + W32K_TEB32_OFFSET + W32K32_TEB_Win32ClientInfo + f->o32, &w, 4))
                    return -1;
                int64_t q = w;
                uint32_t u = (uint32_t)w;
                if (u >= W32K_SERVER32 && u < W32K_SERVER32 + W32K_SIZE)
                    q = (int64_t)(W32K_SERVER + (u - W32K_SERVER32));
                else if (w >= -256)
                    q = w;
                else
                    q = (int64_t)u;
                memcpy(v, &q, 8);
                return 0;
            }
            return peek(pid, teb + W32K_TEB32_OFFSET + W32K32_TEB_Win32ClientInfo + f->o32, v, n < f->z32 ? n : f->z32);
        }
    return -1;
}
