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
   USER's handle table, GDI's, DESKTOPINFO, the GUI threads' CLIENTTHREADINFO; windows, classes, menus, hooks. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <math.h>
#include <stddef.h>
#include <unistd.h>

#include "w32k.h"
#include "w32k_layout32.h"
#include "w32k_mirror.h"

uint8_t *w32k_area32;                           /* NOT's view of the i386 area; 0: none (yet) */
char w32k_area32_path[300];

static uint8_t apfn32[W32K32_SERVERINFO_apfnClientWorker + 44 - W32K32_SERVERINFO_apfnClientA];
static int apfn32_set;
uint32_t w32k_gdi_hw, w32k_user_hw;
static int sh_all = 1;                  /* (the mirror converts everything this time, changed or not: w32k32_mirror) */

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
    if (v >= W32K_SERVER && v <= W32K_SERVER + W32K_SIZE)  /* (its end too: DESKTOPINFO's pvDesktopLimit) */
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

/* a window procedure, x64's at s, as the i386 mirror's at d: one of user32's (SERVERINFO's apfnClientA/W, a
   system class's) is the 32-bit user32's same one; else truncated (a 32-bit program's own; a 64-bit one's is
   no use to it either way) */
static void proc32(const uint8_t *s, uint8_t *d)
{
    uint64_t v = *(const uint64_t *)s;
    if (apfn32_set && v)
        for (int i = 0; i < 2 * 23; i++)
            if (*(const uint64_t *)(w32k_area + OFF_SI + W32K_SERVERINFO_apfnClientA + 8 * i) == v) {
                memcpy(d, apfn32 + 4 * i, 4);
                return;
            }
    uint32_t w = (uint32_t)v;
    memcpy(d, &w, 4);
}

/* FLOATOBJ: x64's an IEEE float, i386's ReactOS's EFLOAT_S { lMant, lExp }: lMant * 2^(lExp - 32), lMant normalized
   to [2^30, 2^31) (win32ss/gdi/eng/i386/floatobj.S) */
static void eflt32(const uint8_t *s, uint8_t *d)
{
    float f;
    memcpy(&f, s, 4);
    int32_t m = 0, e = 0;
    if (f != 0 && isfinite(f)) {
        int x;
        double fr = frexp((double)f, &x);       /* (fr in [0.5, 1)) */
        int64_t mm = (int64_t)llround(fr * 2147483648.0);
        if (mm >= 2147483648LL || mm <= -2147483648LL)
            mm /= 2, x++;
        m = (int32_t)mm, e = x + 1;
    }
    memcpy(d, &m, 4);
    memcpy(d + 4, &e, 4);
}

static void eflt64(const uint8_t *s, uint8_t *d)
{
    int32_t m, e;
    memcpy(&m, s, 4);
    memcpy(&e, s + 4, 4);
    float f = m ? (float)ldexp((double)m, e - 32) : 0.0f;
    memcpy(d, &f, 4);
}

/* MATRIX: efM11, efM12, efM21, efM22, efDx, efDy (FLOATOBJs), fxDx, fxDy, flAccel */
static void matrix32(const uint8_t *s, uint8_t *d)
{
    for (int i = 0; i < 6; i++)
        eflt32(s + 4 * i, d + 8 * i);
    memcpy(d + 48, s + 24, 12);
}

static void matrix64(const uint8_t *s, uint8_t *d)
{
    for (int i = 0; i < 6; i++)
        eflt64(s + 8 * i, d + 4 * i);
    memcpy(d + 24, s + 48, 12);
}

/* one structure back, i386 at s to x64 at d (what a 32-bit program writes that NOT reads: GDI's attributes):
   pointer-sized values widened (from 0xFFFFFF00 up sign-extended: -1 handles) */
void w32k32_conv_back(const struct mfield *mf, const uint8_t *s, uint8_t *d)
{
    for (; mf->z64; mf++) {
        const uint8_t *a = s + mf->o32;
        uint8_t *b = d + mf->o64;
        if (mf->bit) {
            bits(s, mf->o32, d, mf->o64, mf->z64);
            continue;
        }
        if (mf->z64 == mf->z32) {
            memcpy(b, a, mf->z64);
            continue;
        }
        if (mf->z64 == 4 && mf->z32 == 8) {
            eflt64(a, b);
            continue;
        }
        if (mf->z64 == 36 && mf->z32 == 60) {
            matrix64(a, b);
            continue;
        }
        if (mf->z64 == 2 * mf->z32 && mf->z64 % 8 == 0) {
            for (unsigned i = 0; i < mf->z64 / 8u; i++) {
                uint32_t w;
                memcpy(&w, a + 4 * i, 4);
                uint64_t v = w >= 0xFFFFFF00u ? (uint64_t)(int64_t)(int32_t)w : w;
                memcpy(b + 8 * i, &v, 8);
            }
            continue;
        }
        memset(b, 0, mf->z64);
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
        if (mf->z64 == 4 && mf->z32 == 8) {
            eflt32(a, b);
            continue;
        }
        if (mf->z64 == 36 && mf->z32 == 60) {
            matrix32(a, b);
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
/* the mirror's cost: what it converted last, x64's (sh, at the area's offsets): only what changed since is
   converted again (the tables by chunks of entries, each window, its name, its class); cleared when what the
   conversion depends on changes (the i386 apfnClient arrays) */
static uint8_t *sh;

static int changed(const uint8_t *x, uint32_t off, uint32_t n)
{
    if (!sh_all && !memcmp(sh + off, x + off, n))
        return 0;
    memcpy(sh + off, x + off, n);
    return 1;
}

/* (the 32-bit path's cost, logged each 1000 calls: the mirror's, the GDI attributes' conversions) */
uint64_t w32k32_prof_mirror, w32k32_prof_gdi, w32k32_prof_calls;

uint64_t w32k32_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static void w32k32_mirror2(void);

void w32k32_mirror(void)
{
    uint64_t t0 = w32k32_ns();
    w32k32_mirror2();
    w32k32_prof_mirror += w32k32_ns() - t0;
}

static void w32k32_mirror2(void)
{
    uint8_t *x = w32k_area, *y = w32k_area32;
    if (!x || !y)
        return;
    if (!sh && !(sh = calloc(1, W32K_SIZE)))
        return;
    w32k32_conv(mf_SERVERINFO, x + OFF_SI, y + OFF_SI);
    if (apfn32_set)
        memcpy(y + OFF_SI + W32K32_SERVERINFO_apfnClientA, apfn32, sizeof apfn32);
    else
        memset(y + OFF_SI + W32K32_SERVERINFO_apfnClientA, 0, sizeof apfn32);
    *(uint32_t *)(y + OFF_SI + W32K32_SERVERINFO_cbHandleTable) = N_HE * W32K32_USER_HANDLE_ENTRY_SIZE;
    w32k32_conv(mf_USER_HANDLE_TABLE, x + OFF_HT, y + OFF_HT);
    const uint32_t nhe = w32k_user_hw < N_HE ? w32k_user_hw : N_HE;
    for (uint32_t c = 0; c < nhe; c += 128)     /* (by 128 entries: those of a chunk that changed) */
        if (changed(x, OFF_HE + c * W32K_USER_HANDLE_ENTRY_SIZE, 128 * W32K_USER_HANDLE_ENTRY_SIZE))
            for (uint32_t i = c; i < c + 128 && i < N_HE; i++)
                w32k32_conv(mf_USER_HANDLE_ENTRY, x + OFF_HE + i * W32K_USER_HANDLE_ENTRY_SIZE,
                            y + OFF_HE + i * W32K32_USER_HANDLE_ENTRY_SIZE);
    {   /* GDI's: the entries (UserData: the owner's own address of its attribute file, below 4 GiB in a WoW64
           process), then the table's tail */
        uint32_t n = W32K_GDI_SHARED_HANDLE_TABLE_DevCaps / W32K_GDI_TABLE_ENTRY_SIZE;
        if (w32k_gdi_hw < n)
            n = w32k_gdi_hw;
        for (uint32_t c = 0; c < n; c += 256)
            if (changed(x, OFF_GDI + c * W32K_GDI_TABLE_ENTRY_SIZE,
                        (c + 256 <= n ? 256 : n - c) * W32K_GDI_TABLE_ENTRY_SIZE))
                for (uint32_t i = c; i < c + 256 && i < n; i++)
                    w32k32_conv(mf_GDI_TABLE_ENTRY, x + OFF_GDI + i * W32K_GDI_TABLE_ENTRY_SIZE,
                                y + OFF_GDI + i * W32K32_GDI_TABLE_ENTRY_SIZE);
        memcpy(y + OFF_GDI + W32K32_GDI_SHARED_HANDLE_TABLE_DevCaps, x + OFF_GDI + W32K_GDI_SHARED_HANDLE_TABLE_DevCaps,
               W32K_GDI_SHARED_HANDLE_TABLE_flDeviceUniq - W32K_GDI_SHARED_HANDLE_TABLE_DevCaps);
    }
    {   /* windows (by the handle table): each WND, its extra bytes (after the i386 WND), its name, its class */
        for (uint32_t i = 0; i < nhe; i++) {
            const uint8_t *e = x + OFF_HE + i * W32K_USER_HANDLE_ENTRY_SIZE;
            uint64_t p = *(const uint64_t *)e;
            if (e[W32K_USER_HANDLE_ENTRY_type] != 1 /* TYPE_WINDOW */ || p < W32K_SERVER || p >= W32K_SERVER + W32K_SIZE)
                continue;
            uint32_t w = (uint32_t)(p - W32K_SERVER);
            if (w < OFF_DESK || w + W32K_WND_SIZE > W32K_SIZE)
                continue;
            uint32_t extra = *(const uint32_t *)(x + w + W32K_WND_cbwndExtra);
            if (!(extra && extra < 0x10000 && w + W32K_WND_SIZE + extra <= W32K_SIZE))
                extra = 0;
            if (changed(x, w, W32K_WND_SIZE + extra)) {
                w32k32_conv(mf_WND, x + w, y + w);
                proc32(x + w + W32K_WND_lpfnWndProc, y + w + W32K32_WND_lpfnWndProc);
                if (extra)
                    memcpy(y + w + W32K32_WND_SIZE, x + w + W32K_WND_SIZE, extra);   /* (as the program stored them) */
            }
            {   /* (its properties, SetProp's: each PROPERTY i386's at its own place, Flink, Blink, Data, Atom, fs;
                   user32's GetProp walks the list itself) */
                uint32_t items = *(const uint32_t *)(x + w + W32K_WND_PropListItems), head = w + W32K_WND_PropListHead;
                uint64_t e = *(const uint64_t *)(x + head);
                for (uint32_t k = 0; k < items && k < 4096 && e >= W32K_SERVER + OFF_DESK &&
                                     e + 32 <= W32K_SERVER + W32K_SIZE && (uint32_t)(e - W32K_SERVER) != head; k++) {
                    uint32_t po = (uint32_t)(e - W32K_SERVER);
                    if (changed(x, po, 32)) {
                        uint32_t p32[4];
                        p32[0] = ptr32(*(const uint64_t *)(x + po));
                        p32[1] = ptr32(*(const uint64_t *)(x + po + 8));
                        p32[2] = (uint32_t)*(const uint64_t *)(x + po + 16);
                        memcpy(&p32[3], x + po + 24, 4);
                        memcpy(y + po, p32, 16);
                    }
                    e = *(const uint64_t *)(x + po);
                }
            }
            uint64_t nb = *(const uint64_t *)(x + w + W32K_WND_strName + W32K_LARGE_UNICODE_STRING_Buffer);
            uint32_t nl = *(const uint32_t *)(x + w + W32K_WND_strName + W32K_LARGE_UNICODE_STRING_Length);
            if (nb >= W32K_SERVER + OFF_DESK && nb + nl + 2 <= W32K_SERVER + W32K_SIZE &&   /* (its text: the same in
                                           both; the i386 copy itself compared, a shadow's check of the place being
                                           no proof the copy is there: another structure's pass can have seen it) */
                memcmp(y + (nb - W32K_SERVER), x + (nb - W32K_SERVER), nl + 2))
                memcpy(y + (nb - W32K_SERVER), x + (nb - W32K_SERVER), nl + 2);
            uint64_t k = *(const uint64_t *)(x + w + W32K_WND_pcls);
            if (k >= W32K_SERVER + OFF_DESK && k + W32K_CLS_SIZE <= W32K_SERVER + W32K_SIZE &&
                changed(x, (uint32_t)(k - W32K_SERVER), W32K_CLS_SIZE)) {
                uint32_t ko = (uint32_t)(k - W32K_SERVER);
                w32k32_conv(mf_CLS, x + ko, y + ko);
                if (verbose)
                    fprintf(stderr, "not:   i386 class at %#x: style %#x, its window %#x\n", ko,
                            *(const uint32_t *)(x + ko + W32K_CLS_style), w);
                proc32(x + ko + W32K_CLS_lpfnWndProc, y + ko + W32K32_CLS_lpfnWndProc);
            }
        }
    }
    {   /* menus (by the handle table): each MENU, its items (the array at its own place, i386's stride, as the
           handle entries) and each item's text; user32's GetMenuItemInfo, GetMenuString... read them themselves */
        for (uint32_t i = 0; i < nhe; i++) {
            const uint8_t *e = x + OFF_HE + i * W32K_USER_HANDLE_ENTRY_SIZE;
            uint64_t p = *(const uint64_t *)e;
            if (e[W32K_USER_HANDLE_ENTRY_type] != 2 /* TYPE_MENU */ || p < W32K_SERVER + OFF_DESK ||
                p + W32K_MENU_SIZE > W32K_SERVER + W32K_SIZE)
                continue;
            uint32_t m = (uint32_t)(p - W32K_SERVER);
            uint32_t n = *(const uint32_t *)(x + m + W32K_MENU_cItems);
            uint64_t r = *(const uint64_t *)(x + m + W32K_MENU_rgItems);
            int items = n && n < 4096 && r >= W32K_SERVER + OFF_DESK && r + (uint64_t)n * W32K_ITEM_SIZE <= W32K_SERVER + W32K_SIZE;
            uint32_t ro = items ? (uint32_t)(r - W32K_SERVER) : 0;
            if (!changed(x, m, W32K_MENU_SIZE) && !(items && changed(x, ro, n * W32K_ITEM_SIZE)) && !sh_all) {
                int texts = 0;          /* (its texts may change alone: SetMenuItemInfo's new string) */
                for (uint32_t k = 0; items && k < n; k++) {
                    uint64_t t = *(const uint64_t *)(x + ro + k * W32K_ITEM_SIZE + W32K_ITEM_Xlpstr);
                    uint32_t cch = *(const uint32_t *)(x + ro + k * W32K_ITEM_SIZE + W32K_ITEM_cch);
                    if (t >= W32K_SERVER + OFF_DESK && t + 2ull * cch + 2 <= W32K_SERVER + W32K_SIZE &&
                        changed(x, (uint32_t)(t - W32K_SERVER), 2 * cch + 2))
                        texts = 1;
                }
                if (!texts)
                    continue;
            }
            w32k32_conv(mf_MENU, x + m, y + m);
            for (uint32_t k = 0; items && k < n; k++) {
                const uint8_t *it = x + ro + k * W32K_ITEM_SIZE;
                w32k32_conv(mf_ITEM, it, y + ro + k * W32K32_ITEM_SIZE);
                uint64_t t = *(const uint64_t *)(it + W32K_ITEM_Xlpstr);
                uint32_t cch = *(const uint32_t *)(it + W32K_ITEM_cch);
                if (t >= W32K_SERVER + OFF_DESK && t + 2ull * cch + 2 <= W32K_SERVER + W32K_SIZE)
                    memcpy(y + (t - W32K_SERVER), x + (t - W32K_SERVER), 2 * cch + 2);
            }
        }
    }
    {   /* cursors and icons (by the handle table): their PROCMARKHEAD (h, cLockObj, ppi; i386's 12 bytes):
           user32's GetClassLong(GCLP_HCURSOR, GCLP_HICON) reads the handle back from a class's spcur, spicn */
        for (uint32_t i = 0; i < nhe; i++) {
            const uint8_t *e = x + OFF_HE + i * W32K_USER_HANDLE_ENTRY_SIZE;
            uint64_t p = *(const uint64_t *)e;
            if (e[W32K_USER_HANDLE_ENTRY_type] != 3 /* TYPE_CURSOR */ || p < W32K_SERVER + OFF_DESK ||
                p + 24 > W32K_SERVER + W32K_SIZE)
                continue;
            uint32_t m = (uint32_t)(p - W32K_SERVER), v[3];
            v[0] = (uint32_t)*(const uint64_t *)(x + m);
            v[1] = *(const uint32_t *)(x + m + 8);
            v[2] = ptr32(*(const uint64_t *)(x + m + 16));
            if (memcmp(y + m, v, 12))
                memcpy(y + m, v, 12);
        }
    }
    {   /* hooks (by the handle table): user32's CallNextHookEx walks phkNext and reads each one's HookId itself */
        for (uint32_t i = 0; i < nhe; i++) {
            const uint8_t *e = x + OFF_HE + i * W32K_USER_HANDLE_ENTRY_SIZE;
            uint64_t p = *(const uint64_t *)e;
            if (e[W32K_USER_HANDLE_ENTRY_type] != 5 /* TYPE_HOOK */ || p < W32K_SERVER + OFF_DESK ||
                p + W32K_HOOK_SIZE > W32K_SERVER + W32K_SIZE)
                continue;
            uint32_t m = (uint32_t)(p - W32K_SERVER);
            if (changed(x, m, W32K_HOOK_SIZE) || sh_all)
                w32k32_conv(mf_HOOK, x + m, y + m);
        }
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
    sh_all = 0;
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
    sh_all = 1;                         /* (window procedures' i386 values: all again) */
    w32k32_mirror();
}

/* the 32-bit user32's apfnClientA (ansi) or apfnClientW entry i (0: not known yet) */
uint32_t w32k32_pfn(int ansi, int i)
{
    if (!apfn32_set || i < 0 || i >= 23)
        return 0;
    uint32_t v;
    memcpy(&v, apfn32 + (ansi ? 0 : W32K32_SERVERINFO_apfnClientW - W32K32_SERVERINFO_apfnClientA) + 4 * i, 4);
    return v;
}

/* a CLIENTINFO field of a WoW64 thread's TEB32, by its x64 offset (its i386 one from the mirror's table): the
   value n bytes as x64's, narrowed by the rule */
int w32k32_ci_poke(int pid, uint64_t teb, uint32_t o64, const void *v, uint32_t n)
{
    for (const struct mfield *f = mf_CLIENTINFO; f->z64; f++)
        if (f->o64 == o64 && !f->bit) {
            uint8_t b[256];
            memset(b, 0, sizeof b);
            uint32_t m = n < f->z64 ? n : f->z64, m32;
            if (f->z64 == f->z32) {
                memcpy(b, v, m);
                m32 = m;
            } else if (f->z64 == 2 * f->z32 && m % 8 == 0) {    /* (pointer-sized values: as many as given) */
                w32k32_conv(&(const struct mfield[]){ { 0, (unsigned short)m, 0, (unsigned short)(m / 2), 0 },
                                                      { 0, 0, 0, 0, 0 } }[0], v, b);
                m32 = m / 2;
            } else {
                w32k32_conv(&(const struct mfield[]){ { 0, f->z64, 0, f->z32, 0 }, { 0, 0, 0, 0, 0 } }[0], v, b);
                m32 = f->z32;
            }
            return poke(pid, teb + W32K_TEB32_OFFSET + W32K32_TEB_Win32ClientInfo + f->o32, b, m32);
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
                if (u >= W32K_SERVER32 && u <= W32K_SERVER32 + W32K_SIZE)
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

/* ---- callbacks into a 32-bit user32 (0203): their arguments i386's, their results x64's again ----
   nt_thread.c's cb_run and nt_callback_return call these for a WoW64 process; notext.dll's KernelCallbackTable
   there hands each to wow64.dll's Wow64KiUserCallbackDispatcher as it is. So far: window procedures (0), their
   lParam structures CREATESTRUCTW and WINDOWPOS; the others' as they are (logged) */
#define CS64 80
#define CS32 48

static uint32_t h32(uint64_t v)                 /* (a handle or a program's pointer) */
{
    return (uint32_t)v;
}

static uint64_t h64(uint32_t v)                 /* (back: handles sign-extended, as Windows' WoW64) */
{
    return (uint64_t)(int64_t)(int32_t)v;
}

/* a message's lParam structure by its fields (d a DWORD, h a handle, p a pointer or ULONG_PTR: 8 bytes, aligned,
   in x64's): always in callbacks to a 32-bit window procedure (their lParam buffer), and back; out 1: in
   NtUserMessageCall too, where win32k reads it itself (DefWindowProc's WINDOWPOS), and the answer back, 2: in
   only. (Not the others: a same-process window procedure gets NtUserMessageCall's lParam as it is, not a copy:
   Notepad++'s WM_DRAWITEM got the overlay's. A 32-bit sender's to another process: x64's read of i386's, still) */
static const struct { uint32_t msg; const char *f; int out; } msg_layouts[] = {
    { 0x0046, "hhddddd", 1 },           /* WM_WINDOWPOSCHANGING: WINDOWPOS (DefWindowProc's changes back) */
    { 0x0047, "hhddddd", 2 },           /* WM_WINDOWPOSCHANGED */
    { 0x002B, "dddddhhddddp", 0 },      /* WM_DRAWITEM: DRAWITEMSTRUCT */
    { 0x002C, "dddddp", 0 },            /* WM_MEASUREITEM: MEASUREITEMSTRUCT */
    { 0x002D, "dddhp", 0 },             /* WM_DELETEITEM: DELETEITEMSTRUCT */
    { 0x0039, "ddhdpdpd", 0 },          /* WM_COMPAREITEM: COMPAREITEMSTRUCT */
    { 0x004A, "pdp", 0 },               /* WM_COPYDATA: COPYDATASTRUCT (its data after it) */
};

static uint32_t lay_size32(const char *f)
{
    return 4 * (uint32_t)strlen(f);
}

static uint32_t lay_size64(const char *f)
{
    uint32_t at = 0, al = 4;
    for (; *f; f++)
        if (*f == 'd')
            at += 4;
        else
            at = ((at + 7) & ~7u) + 8, al = 8;
    return (at + al - 1) & ~(al - 1);
}

static int lay_find(uint32_t msg)
{
    for (uint32_t i = 0; i < sizeof msg_layouts / sizeof msg_layouts[0]; i++)
        if (msg_layouts[i].msg == msg)
            return (int)i;
    return -1;
}

/* i386's at s as x64's at d: x64's size */
static uint32_t lay_in(const char *f, const uint32_t *s, uint8_t *d)
{
    uint32_t at = 0, al = 4;
    for (; *f; f++, s++) {
        if (*f == 'd') {
            memcpy(d + at, s, 4), at += 4;
            continue;
        }
        at = (at + 7) & ~7u, al = 8;
        uint64_t v = *f == 'h' ? h64(*s) : (uint64_t)*s;
        memcpy(d + at, &v, 8), at += 8;
    }
    return (at + al - 1) & ~(al - 1);
}

static void lay_out(const char *f, const uint8_t *s, uint32_t *d)
{
    uint32_t at = 0;
    for (; *f; f++, d++) {
        if (*f == 'd') {
            memcpy(d, s + at, 4), at += 4;
            continue;
        }
        at = (at + 7) & ~7u;
        uint64_t v;
        memcpy(&v, s + at, 8), at += 8;
        *d = h32(v);
    }
}

/* a 32-bit sender's lParam structure to another process (nt_win.c's marshal): i386's read at lp as x64's into
   out (64 bytes room); its x64 size, 0 when msg has none of msg_layouts' */
uint32_t w32k32_lparam_in(int pid, uint32_t msg, uint64_t lp, uint8_t *out)
{
    int li = lay_find(msg);
    uint32_t w[16];
    if (li < 0 || lay_size64(msg_layouts[li].f) > 64 || peek(pid, lp, w, lay_size32(msg_layouts[li].f)))
        return 0;
    return lay_in(msg_layouts[li].f, w, out);
}

/* and back (WM_MEASUREITEM's answer): x64's at in as i386's at lp; 0 when msg has none */
int w32k32_lparam_out(int pid, uint32_t msg, uint64_t lp, const uint8_t *in)
{
    int li = lay_find(msg);
    uint32_t w[16];
    if (li < 0)
        return 0;
    lay_out(msg_layouts[li].f, in, w);
    poke(pid, lp, w, lay_size32(msg_layouts[li].f));
    return 1;
}

static int32_t lparam32(uint32_t msg, const uint8_t *in, int32_t n, uint8_t *out)
{
    if ((msg == 0x0001 || msg == 0x0081) && n >= CS64) {      /* WM_CREATE, WM_NCCREATE: CREATESTRUCTW + its strings */
        uint32_t w[12];
        for (int i = 0; i < 4; i++)
            w[i] = h32(*(const uint64_t *)(in + 8 * i));
        memcpy(&w[4], in + 32, 20);                            /* (cy, cx, y, x, style) */
        uint64_t nm = *(const uint64_t *)(in + 56), cl = *(const uint64_t *)(in + 64);
        w[9] = nm >= CS64 && nm < (uint64_t)n ? (uint32_t)(nm - (CS64 - CS32)) : h32(nm);   /* (offsets in it, packed) */
        w[10] = cl >= CS64 && cl < (uint64_t)n ? (uint32_t)(cl - (CS64 - CS32)) : h32(cl);
        memcpy(&w[11], in + 72, 4);
        memcpy(out, w, CS32);
        memcpy(out + CS32, in + CS64, (size_t)(n - CS64));
        return n - (CS64 - CS32);
    }
    int li = lay_find(msg);
    if (li >= 0 && n >= (int32_t)lay_size64(msg_layouts[li].f)) {     /* (msg_layouts': WINDOWPOS, DRAWITEMSTRUCT...) */
        const char *f = msg_layouts[li].f;
        uint32_t s64 = lay_size64(f), s32 = lay_size32(f), w[16];
        lay_out(f, in, w);
        memcpy(out, w, s32);
        memcpy(out + s32, in + s64, (size_t)n - s64);     /* (WM_COPYDATA's data after it: user32 points lpData there) */
        return n - (int32_t)(s64 - s32);
    }
    memcpy(out, in, (size_t)n);
    return n;
}

static void lparam64(uint32_t msg, const uint8_t *in, int32_t n32, uint8_t *out, int32_t n64)
{
    int li = lay_find(msg);
    if (li >= 0) {                      /* (msg_layouts': back as x64's; WM_COPYDATA's data is not an answer) */
        const char *f = msg_layouts[li].f;
        uint32_t w[16];
        if (n32 >= (int32_t)lay_size32(f) && n64 >= (int32_t)lay_size64(f)) {
            memcpy(w, in, lay_size32(f));
            lay_in(f, w, out);
        }
        return;
    }
    if (msg == 0x0001 || msg == 0x0081)                       /* (CREATESTRUCT: nothing comes back) */
        return;
    memcpy(out, in, (size_t)(n32 < n64 ? n32 : n64));
}

/* a hook's lParam contents (HOOKPROC_CALLBACK_ARGUMENTS's extra, user32's hook.c): x64's -> i386's, the size;
   id/code say which (MSG, CWPSTRUCT, CWPRETSTRUCT, CBT_CREATEWND, CBTACTIVATESTRUCT, MOUSEHOOKSTRUCTEX) */
static uint32_t hookx32(int id, int code, const uint8_t *in, uint32_t n, uint8_t *out)
{
    uint32_t w[16];
    if ((id == 3 || id == -1 || id == 6) && n >= 48) {                 /* WH_GETMESSAGE, WH_(SYS)MSGFILTER: MSG */
        w[0] = h32(*(const uint64_t *)in);
        w[1] = *(const uint32_t *)(in + 8);
        w[2] = h32(*(const uint64_t *)(in + 16));
        w[3] = h32(*(const uint64_t *)(in + 24));
        memcpy(&w[4], in + 32, 16);                                    /* (time, pt, lPrivate) */
        memcpy(out, w, 28);
        return 28;
    }
    if (id == 4 && n >= 32) {                                          /* WH_CALLWNDPROC: CWPSTRUCT, lParam's */
        uint32_t m = *(const uint32_t *)(in + 16);
        w[0] = h32(*(const uint64_t *)in);
        w[1] = h32(*(const uint64_t *)(in + 8));
        w[2] = m;
        w[3] = h32(*(const uint64_t *)(in + 24));
        memcpy(out, w, 16);
        return 16 + (n > 32 ? (uint32_t)lparam32(m, in + 32, (int32_t)(n - 32), out + 16) : 0);
    }
    if (id == 12 && n >= 40) {                                         /* WH_CALLWNDPROCRET: CWPRETSTRUCT */
        uint32_t m = *(const uint32_t *)(in + 24);
        w[0] = h32(*(const uint64_t *)in);
        w[1] = h32(*(const uint64_t *)(in + 8));
        w[2] = h32(*(const uint64_t *)(in + 16));
        w[3] = m;
        w[4] = h32(*(const uint64_t *)(in + 32));
        memcpy(out, w, 20);
        return 20 + (n > 40 ? (uint32_t)lparam32(m, in + 40, (int32_t)(n - 40), out + 20) : 0);
    }
    if (id == 5 && code == 3 && n >= CS64 + 8) {                       /* HCBT_CREATEWND: CREATESTRUCTW, hwndInsertAfter */
        lparam32(0x0001, in, CS64, out);
        *(uint32_t *)(out + CS32) = h32(*(const uint64_t *)(in + CS64));
        return CS32 + 4;
    }
    if (id == 5 && code == 5 && n >= 16) {                             /* HCBT_ACTIVATE: CBTACTIVATESTRUCT */
        w[0] = *(const uint32_t *)in;
        w[1] = h32(*(const uint64_t *)(in + 8));
        memcpy(out, w, 8);
        return 8;
    }
    if ((id == 7 || (id == 5 && code == 6)) && n >= 40) {             /* WH_MOUSE, HCBT_CLICKSKIPPED: MOUSEHOOKSTRUCTEX */
        memcpy(w, in, 8);
        w[2] = h32(*(const uint64_t *)(in + 8));
        w[3] = *(const uint32_t *)(in + 16);
        w[4] = h32(*(const uint64_t *)(in + 24));
        w[5] = *(const uint32_t *)(in + 32);
        memcpy(out, w, 24);
        return 24;
    }
    memcpy(out, in, n);                                                /* (RECT, KBDLLHOOKSTRUCT's first 16, ...) */
    return n;
}

/* and back: what the hook left (a MSG, CREATESTRUCT's place and size, hwndInsertAfter) */
static void hookx64(int id, int code, const uint8_t *in, uint32_t n32, uint8_t *out, uint32_t n64)
{
    uint32_t w[16];
    if ((id == 3 || id == -1 || id == 6) && n32 >= 28 && n64 >= 48) {
        memcpy(w, in, 28);
        *(uint64_t *)out = h64(w[0]);
        *(uint32_t *)(out + 8) = w[1];
        *(uint64_t *)(out + 16) = h64(w[2]);
        *(uint64_t *)(out + 24) = (uint64_t)(int64_t)(int32_t)w[3];
        memcpy(out + 32, &w[4], 16);
    } else if (id == 5 && code == 3 && n32 >= CS32 + 4 && n64 >= CS64 + 8) {
        memcpy(out + 32, in + 16, 16);                                 /* (cy, cx, y, x) */
        *(uint64_t *)(out + CS64) = h64(*(const uint32_t *)(in + CS32));
    }
}

/* a callback's arguments for a 32-bit user32: *out malloc'd (the caller frees it), its size; *tag what the
   result's conversion needs (a window procedure's message and lParam size); 0, else -1 (as they are) */
int w32k32_cb_args(uint32_t api, const uint8_t *a, uint32_t len, uint8_t **out, uint32_t *olen, uint64_t *tag)
{
    *out = 0;
    if (api == 0 && len >= W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE) {
        int32_t ls = *(const int32_t *)(a + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_lParamBufferSize);
        uint32_t msg = *(const uint32_t *)(a + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_Msg);
        if (ls < 0 || (uint32_t)ls > len - W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE)
            ls = ls < 0 ? ls : 0;
        uint8_t *b = calloc(1, W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE + (ls > 0 ? (size_t)ls : 0));
        if (!b)
            return -1;
        proc32(a + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_Proc, b + W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_Proc);
        *(uint32_t *)(b + W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_IsAnsiProc) =
            *(const uint32_t *)(a + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_IsAnsiProc);
        *(uint32_t *)(b + W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_Wnd) = h32(*(const uint64_t *)(a + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_Wnd));
        *(uint32_t *)(b + W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_Msg) = msg;
        *(uint32_t *)(b + W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_wParam) = h32(*(const uint64_t *)(a + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_wParam));
        *(uint32_t *)(b + W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_lParam) = h32(*(const uint64_t *)(a + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_lParam));
        int32_t l32 = ls > 0 ? lparam32(msg, a + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE, ls,
                                        b + W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE) : ls;
        *(int32_t *)(b + W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_lParamBufferSize) = l32;
        *out = b;
        *olen = W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE + (l32 > 0 ? (uint32_t)l32 : 0);
        *tag = (uint64_t)msg | (uint64_t)(uint32_t)ls << 32;
        return 0;
    }
    if (api == 1 && len >= 40) {        /* SENDASYNCPROC_CALLBACK_ARGUMENTS: Callback, hwnd, Msg, Context, Result */
        uint32_t *b = calloc(1, 20);
        if (!b)
            return -1;
        for (int i = 0; i < 5; i++)
            b[i] = h32(*(const uint64_t *)(a + 8 * i));
        *out = (uint8_t *)b, *olen = 20, *tag = 0;
        return 0;
    }
    if (api == 6 && len >= 16) {        /* LOADMENU_CALLBACK_ARGUMENTS: hModule, InterSource, MenuName[] */
        uint8_t *b = calloc(1, len - 8);
        if (!b)
            return -1;
        *(uint32_t *)b = h32(*(const uint64_t *)a);
        *(uint32_t *)(b + 4) = h32(*(const uint64_t *)(a + 8));
        memcpy(b + 8, a + 16, len - 16);
        *out = b, *olen = len - 8, *tag = 0;
        return 0;
    }
    if (api == 4 && len >= W32K_HOOKPROC_CALLBACK_ARGUMENTS_SIZE) {    /* a hook procedure: HOOKPROC_CALLBACK_ARGUMENTS */
        const uint32_t H = W32K_HOOKPROC_CALLBACK_ARGUMENTS_SIZE, H32 = W32K32_HOOKPROC_CALLBACK_ARGUMENTS_SIZE;
        uint32_t n = len - H;
        int id = *(const int32_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_HookId);
        int code = *(const int32_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_Code);
        uint64_t lp = *(const uint64_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_lParam);
        uint8_t *b = calloc(1, H32 + 2 * (size_t)n + 64);
        if (!b)
            return -1;
        *(int32_t *)(b + W32K32_HOOKPROC_CALLBACK_ARGUMENTS_HookId) = id;
        *(int32_t *)(b + W32K32_HOOKPROC_CALLBACK_ARGUMENTS_Code) = code;
        *(uint32_t *)(b + W32K32_HOOKPROC_CALLBACK_ARGUMENTS_wParam) = h32(*(const uint64_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_wParam));
        *(uint32_t *)(b + W32K32_HOOKPROC_CALLBACK_ARGUMENTS_lParam) = n && lp == H ? H32 : h32(lp);
        *(uint32_t *)(b + W32K32_HOOKPROC_CALLBACK_ARGUMENTS_Proc) = h32(*(const uint64_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_Proc));
        *(int32_t *)(b + W32K32_HOOKPROC_CALLBACK_ARGUMENTS_Mod) = *(const int32_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_Mod);
        *(uint32_t *)(b + W32K32_HOOKPROC_CALLBACK_ARGUMENTS_offPfn) = h32(*(const uint64_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_offPfn));
        *(uint32_t *)(b + W32K32_HOOKPROC_CALLBACK_ARGUMENTS_Ansi) = *(const uint8_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_Ansi);
        memcpy(b + W32K32_HOOKPROC_CALLBACK_ARGUMENTS_ModuleName, a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_ModuleName,
               1024);
        uint32_t n32 = n ? hookx32(id, code, a + H, n, b + H32) : 0;
        uint32_t ls = *(const uint32_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_lParamSize);
        *(uint32_t *)(b + W32K32_HOOKPROC_CALLBACK_ARGUMENTS_lParamSize) =
            ls ? (id == 4 ? n32 - 16 : id == 12 ? n32 - 20 : ls) : 0;
        *out = b;
        *olen = H32 + n32;
        *tag = (uint64_t)(uint8_t)id | (uint64_t)(uint8_t)code << 8 | (uint64_t)n << 32 | 1ull << 16;
        return 0;
    }
    static uint32_t told;
    if (api < 32 && !(told & 1u << api)) {
        told |= 1u << api;
        fprintf(stderr, "not: a 32-bit user32's callback %u: its arguments as x64's (not converted yet)\n", api);
    }
    return -1;
}

/* its result as x64's: *out malloc'd (0: the result as it is), its size */
void w32k32_cb_result(uint32_t api, uint64_t tag, const uint8_t *r, uint32_t len, uint8_t **out, uint32_t *olen)
{
    *out = 0;
    if (api == 6 && len >= 4) {         /* (a menu's handle: an LRESULT) */
        uint64_t *b = calloc(1, 8);
        if (!b)
            return;
        *b = h64(*(const uint32_t *)r);
        *out = (uint8_t *)b, *olen = 8;
        return;
    }
    if (api == 4 && len >= W32K32_HOOKPROC_CALLBACK_ARGUMENTS_SIZE) {
        const uint32_t H = W32K_HOOKPROC_CALLBACK_ARGUMENTS_SIZE, H32 = W32K32_HOOKPROC_CALLBACK_ARGUMENTS_SIZE;
        int id = (int8_t)(tag & 0xFF), code = (int8_t)(tag >> 8 & 0xFF);
        uint32_t n = (uint32_t)(tag >> 32);
        uint8_t *b = calloc(1, H + (size_t)n);
        if (!b)
            return;
        *(int32_t *)(b + W32K_HOOKPROC_CALLBACK_ARGUMENTS_HookId) = id;
        *(int32_t *)(b + W32K_HOOKPROC_CALLBACK_ARGUMENTS_Code) = code;
        *(uint64_t *)(b + W32K_HOOKPROC_CALLBACK_ARGUMENTS_Result) =
            (uint64_t)(int64_t)*(const int32_t *)(r + W32K32_HOOKPROC_CALLBACK_ARGUMENTS_Result);
        if (n && len > H32)
            hookx64(id, code, r + H32, len - H32, b + H, n);
        if (verbose)
            fprintf(stderr, "not:   32-bit hook %d code %d: result %lld, %u bytes back (%u)\n", id, code,
                    (long long)*(const int32_t *)(r + W32K32_HOOKPROC_CALLBACK_ARGUMENTS_Result), len, n);
        *out = b;
        *olen = H + n;
        return;
    }
    if (api != 0 || len < W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE)
        return;
    uint32_t msg = (uint32_t)tag;
    int32_t ls = (int32_t)(tag >> 32), l32 = *(const int32_t *)(r + W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_lParamBufferSize);
    uint8_t *b = calloc(1, W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE + (ls > 0 ? (size_t)ls : 0));
    if (!b)
        return;
    *(uint32_t *)(b + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_Msg) = msg;
    *(int32_t *)(b + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_lParamBufferSize) = ls;
    *(uint64_t *)(b + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_Result) =
        h64(*(const uint32_t *)(r + W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_Result));
    *(uint64_t *)(b + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_wParam) = h64(*(const uint32_t *)(r + W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_wParam));
    *(uint64_t *)(b + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_lParam) = h64(*(const uint32_t *)(r + W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_lParam));
    *(uint64_t *)(b + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_Wnd) = h64(*(const uint32_t *)(r + W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_Wnd));
    if (ls > 0 && l32 > 0 && (uint32_t)l32 <= len - W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE)
        lparam64(msg, r + W32K32_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE, l32, b + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE, ls);
    *out = b;
    *olen = W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE + (ls > 0 ? (uint32_t)ls : 0);
}

/* ---- a 32-bit program's win32k calls' structures (0203) ----
   NOT's handlers read their arguments' structures with peek, in x64's layouts. For a 32-bit caller the calls that
   pass structures get x64 copies of them, in an overlay: a range of the program's own address space that it
   cannot have (WoW64's reserved top page range, peload's 0x7FFF0000..), served by peek and poke from NOT's memory;
   the argument then points there. At the call's end (its answer: maybe a callback's stand-in's, so by the thread
   and its callback depth) what it wrote back is converted to the program's own structures, and the overlay goes.
   Every WoW64 win32k call takes an entry (none of its own structures: an empty one), its end found so. */
#define OV_BASE 0x7FFF0000u
#define OV_SLOT 0x1000u
#define NOV 16

struct ovout { uint64_t to; uint32_t from, kind; };    /* (an output: the program's own structure, the copy's offset) */
static struct ov {
    int pid, tid, depth, used;
    uint64_t nr;                        /* (the call it is for: NOT_TRACE=ov's) */
    uint32_t len;
    int nout;
    struct ovout out[4];
    uint8_t buf[OV_SLOT];
} ovs[NOV];
int w32k32_novs;

static struct ov *ov_at(int pid, uint64_t addr, size_t n)
{
    if (addr < OV_BASE || addr + n > OV_BASE + NOV * OV_SLOT)
        return 0;
    struct ov *o = &ovs[(addr - OV_BASE) / OV_SLOT];
    return o->used && o->pid == pid && (addr - OV_BASE) % OV_SLOT + n <= OV_SLOT ? o : 0;
}

int w32k32_ov_peek(int pid, uint64_t addr, void *buf, size_t n)
{
    struct ov *o = ov_at(pid, addr, n);
    if (!o)
        return -1;
    memcpy(buf, o->buf + (addr - OV_BASE) % OV_SLOT, n);
    return 0;
}

int w32k32_ov_poke(int pid, uint64_t addr, const void *buf, size_t n)
{
    struct ov *o = ov_at(pid, addr, n);
    if (!o)
        return -1;
    memcpy(o->buf + (addr - OV_BASE) % OV_SLOT, buf, n);
    return 0;
}

static uint64_t ov_addr(struct ov *o, uint32_t off)
{
    return OV_BASE + (uint64_t)(o - ovs) * OV_SLOT + off;
}

static uint32_t ov_take(struct ov *o, uint32_t n)       /* (n bytes of it, 16-aligned; -1: full) */
{
    uint32_t at = (o->len + 15) & ~15u;
    if (at + n > OV_SLOT)
        return (uint32_t)-1;
    o->len = at + n;
    return at;
}

enum { K_US = 1, K_LS, K_WCEX, K_CLSMENU, K_MSG, K_PAINT, K_CURSORDATA, K_ICONINFO, K_PTR, K_CBINFO, K_HWNDS, K_GUITI, K_CURINFO, K_WINPOS, K_LAYOUT, K_MII, K_MBI, K_GCD, K_PROPS };

static void a_set(struct call *c, int i, uint64_t v)
{
    if (i < 4)
        c->q.arg[i] = v;
    else if (i - 4 < c->sa_n)
        c->sa[i - 4] = v;
}

static uint64_t a_get(struct call *c, int i)
{
    return i < 4 ? c->q.arg[i] : i - 4 < c->sa_n ? c->sa[i - 4] : 0;
}

/* one structure at the program's p (i386), as x64's into the overlay: its address there (0: p is 0; -1: not read) */
static uint64_t conv_in(struct call *c, struct ov *o, int kind, uint64_t p)
{
    if (!p)
        return 0;
    if (p < 0x10000 && (kind == K_US || kind == K_LS))
        return p;                       /* (an atom, MAKEINTATOM: a class's, as it is) */
    uint32_t w[32];
    uint8_t b[W32K_MIRROR_CURSORDATA_SIZE64 + 16];
    uint32_t n = 0;
    memset(b, 0, sizeof b);
    switch (kind) {
    case K_US:                          /* UNICODE_STRING: Length, MaximumLength, Buffer */
        if (peek(c->q.pid, p, w, 8))
            return (uint64_t)-1;
        memcpy(b, w, 4);
        *(uint64_t *)(b + 8) = w[1];
        n = 16;
        break;
    case K_LS:                          /* LARGE_STRING: Length, MaximumLength:31 + bAnsi:1, Buffer */
        if (peek(c->q.pid, p, w, 12))
            return (uint64_t)-1;
        memcpy(b, w, 8);
        *(uint64_t *)(b + 8) = w[2];
        n = 16;
        break;
    case K_WCEX:                        /* WNDCLASSEXW: cbSize, style, lpfnWndProc, cbClsExtra, cbWndExtra, hInstance,
                                           hIcon, hCursor, hbrBackground, lpszMenuName, lpszClassName, hIconSm */
        if (peek(c->q.pid, p, w, 48))
            return (uint64_t)-1;
        *(uint32_t *)(b + 0) = 80;
        *(uint32_t *)(b + 4) = w[1];
        *(uint64_t *)(b + 8) = w[2];
        *(uint32_t *)(b + 16) = w[3];
        *(uint32_t *)(b + 20) = w[4];
        for (int i = 0; i < 6; i++)
            *(uint64_t *)(b + 24 + 8 * i) = w[5 + i] >= 0xFFFFFF00u ? h64(w[5 + i]) : w[5 + i];
        *(uint64_t *)(b + 72) = w[11];
        n = 80;
        break;
    case K_MII:                         /* MENUITEMINFOW: cbSize, fMask, fType, fState, wID, hSubMenu, hbmpChecked,
                                           hbmpUnchecked, dwItemData, dwTypeData, cch, hbmpItem (48 bytes; 44 without
                                           hbmpItem, the NT4 one) -> x64's (80, 72) */
        if (peek(c->q.pid, p, w, 44) || (w[0] >= 48 && peek(c->q.pid, p + 44, &w[11], 4)))
            return (uint64_t)-1;
        *(uint32_t *)(b + 0) = w[0] >= 48 ? 80 : 72;
        memcpy(b + 4, &w[1], 16);
        for (int i = 0; i < 3; i++)
            *(uint64_t *)(b + 24 + 8 * i) = h64(w[5 + i]);
        *(uint64_t *)(b + 48) = w[8];   /* (dwItemData, dwTypeData: the program's, as they are) */
        *(uint64_t *)(b + 56) = w[9];
        *(uint32_t *)(b + 64) = w[10];
        if (w[0] >= 48)
            *(uint64_t *)(b + 72) = h64(w[11]);
        n = 80;
        break;
    case K_CLSMENU: {                   /* CLSMENUNAME: pszClientAnsiMenuName, pwszClientUnicodeMenuName, pusMenuName */
        if (peek(c->q.pid, p, w, 12))
            return (uint64_t)-1;
        uint64_t us = conv_in(c, o, K_US, w[2]);
        if (us == (uint64_t)-1)
            return us;
        *(uint64_t *)(b + 0) = w[0];
        *(uint64_t *)(b + 8) = w[1];
        *(uint64_t *)(b + 16) = us;
        n = 24;
        break;
    }
    case K_MSG:                         /* MSG: hwnd, message, wParam, lParam, time, pt (in and out) */
        if (peek(c->q.pid, p, w, 28))
            return (uint64_t)-1;
        *(uint64_t *)b = h64(w[0]);
        *(uint32_t *)(b + 8) = w[1];
        *(uint64_t *)(b + 16) = w[2];
        *(uint64_t *)(b + 24) = w[3];
        memcpy(b + 32, &w[4], 12);
        n = 48;
        break;
    case K_PAINT:                       /* PAINTSTRUCT: hdc, fErase, rcPaint, fRestore, fIncUpdate, rgbReserved[32] */
        if (peek(c->q.pid, p, w, 64))
            return (uint64_t)-1;
        *(uint64_t *)b = h64(w[0]);
        memcpy(b + 8, &w[1], 60);
        n = 72;
        break;
    case K_CURSORDATA: {
        uint8_t i3[W32K_MIRROR_CURSORDATA_SIZE32];
        if (peek(c->q.pid, p, i3, sizeof i3))
            return (uint64_t)-1;
        w32k32_conv_back(mf_CURSORDATA, i3, b);
        n = W32K_MIRROR_CURSORDATA_SIZE64;
        break;
    }
    case K_ICONINFO:                    /* ICONINFO: fIcon, xHotspot, yHotspot, hbmMask, hbmColor (out) */
        if (peek(c->q.pid, p, w, 20))
            return (uint64_t)-1;
        memcpy(b, w, 12);
        *(uint64_t *)(b + 16) = h64(w[3]);
        *(uint64_t *)(b + 24) = h64(w[4]);
        n = 32;
        break;
    case K_PTR:                         /* a pointer-sized value (out) */
        if (peek(c->q.pid, p, w, 4))
            return (uint64_t)-1;
        *(uint64_t *)b = w[0];
        n = 8;
        break;
    case K_MBI:                         /* MENUBARINFO: cbSize, rcBar, hMenu, hwndMenu, fBarFocused:1 fFocused:1 (32
                                           bytes; x64's 48: the handles at 24 and 32, the bits at 40) */
        if (peek(c->q.pid, p, w, 4) || w[0] != 32)
            return (uint64_t)-1;
        memset(b, 0, 48);
        *(uint32_t *)b = 48;
        n = 48;
        break;
    case K_GCD:                         /* GETCLIPBDATA (out): uFmtRet, fGlobalHandle, a handle (12 bytes; x64's 16) */
        memset(b, 0, 16);
        n = 16;
        break;
    case K_GUITI:                       /* GUITHREADINFO: cbSize, flags, 6 HWNDs, rcCaret (out: its cbSize x64's) */
        if (peek(c->q.pid, p, w, 4) || w[0] != 48)
            return (uint64_t)-1;
        memset(b, 0, 72);
        *(uint32_t *)b = 72;
        n = 72;
        break;
    case K_CURINFO:                     /* CURSORINFO: cbSize, flags, hCursor, ptScreenPos */
        if (peek(c->q.pid, p, w, 4) || w[0] != 20)
            return (uint64_t)-1;
        memset(b, 0, 24);
        *(uint32_t *)b = 24;
        n = 24;
        break;
    default:                            /* K_LAYOUT, msg_layouts' entry in the upper bits */
        if ((kind & 0xFF) != K_LAYOUT || (uint32_t)kind >> 8 >= sizeof msg_layouts / sizeof msg_layouts[0])
            return (uint64_t)-1;
        if (peek(c->q.pid, p, w, lay_size32(msg_layouts[kind >> 8].f)))
            return (uint64_t)-1;
        n = lay_in(msg_layouts[kind >> 8].f, w, b);
        break;
    case K_CBINFO:                      /* CALL_BACK_INFO: CallBack, Context */
        if (peek(c->q.pid, p, w, 8))
            return (uint64_t)-1;
        *(uint64_t *)b = w[0];
        *(uint64_t *)(b + 8) = w[1];
        n = 16;
        break;
    }
    uint32_t at = ov_take(o, n);
    if (at == (uint32_t)-1)
        return (uint64_t)-1;
    memcpy(o->buf + at, b, n);
    return ov_addr(o, at);
}

static void conv_out(struct ov *o, const struct ovout *u)
{
    const uint8_t *b = o->buf + u->from;
    uint32_t w[16];
    switch (u->kind & 0xFF) {
    case K_MBI:
        w[0] = 32;
        memcpy(&w[1], b + 4, 16);
        w[5] = h32(*(const uint64_t *)(b + 24));
        w[6] = h32(*(const uint64_t *)(b + 32));
        w[7] = *(const uint32_t *)(b + 40);
        poke(o->pid, u->to, w, 32);
        break;
    case K_GCD:
        memcpy(w, b, 8);
        w[2] = h32(*(const uint64_t *)(b + 8));
        poke(o->pid, u->to, w, 12);
        break;
    case K_GUITI:
        w[0] = 48;
        w[1] = *(const uint32_t *)(b + 4);
        for (int i = 0; i < 6; i++)
            w[2 + i] = h32(*(const uint64_t *)(b + 8 + 8 * i));
        memcpy(&w[8], b + 56, 16);
        poke(o->pid, u->to, w, 48);
        break;
    case K_CURINFO:
        w[0] = 20;
        w[1] = *(const uint32_t *)(b + 4);
        w[2] = h32(*(const uint64_t *)(b + 8));
        memcpy(&w[3], b + 16, 8);
        poke(o->pid, u->to, w, 20);
        break;
    case K_HWNDS: {                     /* (HWND[n], n in the kind's upper bits: 8 bytes each to 4) */
        uint32_t n = u->kind >> 8, h[512];
        for (uint32_t i = 0; i < n && i < 512; i++)
            h[i] = h32(*(const uint64_t *)(b + 8 * i));
        poke(o->pid, u->to, h, 4 * (n < 512 ? n : 512));
        break;
    }
    case K_PROPS: {                     /* (PROPLISTITEM { ATOM; HANDLE }[n]: 16 bytes each to 8) */
        uint32_t n = u->kind >> 8, p[1024];
        for (uint32_t i = 0; i < n && i < 512; i++)
            p[2 * i] = *(const uint16_t *)(b + 16 * i), p[2 * i + 1] = (uint32_t)*(const uint64_t *)(b + 16 * i + 8);
        poke(o->pid, u->to, p, 8 * (n < 512 ? n : 512));
        break;
    }
    case K_US: {                        /* (its Length and MaximumLength: what the call made of it; its Buffer too, as
                                           NtUserGetIconInfo leaves a resource's ID or NULL there: 32-bit as it is) */
        uint64_t buf = *(const uint64_t *)(b + 8);
        uint32_t us[2] = { *(const uint32_t *)b, (uint32_t)buf };
        poke(o->pid, u->to, us, buf >> 32 ? 4 : 8);
        break;
    }
    case K_PAINT:
        w[0] = h32(*(const uint64_t *)b);
        memcpy(&w[1], b + 8, 60);
        poke(o->pid, u->to, w, 64);
        break;
    case K_LAYOUT:                      /* (what the call made of it: WM_WINDOWPOSCHANGING's, WM_MEASUREITEM's) */
        lay_out(msg_layouts[u->kind >> 8].f, b, w);
        poke(o->pid, u->to, w, lay_size32(msg_layouts[u->kind >> 8].f));
        break;
    case K_WCEX:
        w[0] = 48;
        w[1] = *(const uint32_t *)(b + 4);
        w[2] = h32(*(const uint64_t *)(b + 8));
        w[3] = *(const uint32_t *)(b + 16);
        w[4] = *(const uint32_t *)(b + 20);
        for (int i = 0; i < 7; i++)
            w[5 + i] = h32(*(const uint64_t *)(b + 24 + 8 * i));
        poke(o->pid, u->to, w, 48);
        break;
    case K_ICONINFO:
        memcpy(w, b, 12);
        w[3] = h32(*(const uint64_t *)(b + 16));
        w[4] = h32(*(const uint64_t *)(b + 24));
        poke(o->pid, u->to, w, 20);
        break;
    case K_PTR:
        w[0] = h32(*(const uint64_t *)b);
        poke(o->pid, u->to, w, 4);
        break;
    case K_CURSORDATA: {
        uint8_t i3[W32K_MIRROR_CURSORDATA_SIZE32];
        memset(i3, 0, sizeof i3);
        w32k32_conv(mf_CURSORDATA, b, i3);
        poke(o->pid, u->to, i3, sizeof i3);
        break;
    }
    case K_MSG:
        w[0] = h32(*(const uint64_t *)b);
        w[1] = *(const uint32_t *)(b + 8);
        w[2] = h32(*(const uint64_t *)(b + 16));
        w[3] = h32(*(const uint64_t *)(b + 24));
        memcpy(&w[4], b + 32, 12);
        poke(o->pid, u->to, w, 28);
        break;
    }
}

/* the calls with structures: by their x64 name, which argument is which, in (1) or out too (2) */
static const struct { const char *name; struct { signed char arg, kind, out; } a[4]; } ovcalls[] = {
    { "NtUserRegisterClassExWOW", { { 0, K_WCEX, 0 }, { 1, K_US, 0 }, { 2, K_US, 0 }, { 3, K_CLSMENU, 0 } } },
    { "NtUserCreateWindowEx", { { 1, K_LS, 0 }, { 2, K_LS, 0 }, { 3, K_LS, 0 } } },
    { "NtUserDefSetText", { { 1, K_LS, 0 } } },
    { "NtUserGetMessage", { { 0, K_MSG, 1 } } },
    { "NtUserPeekMessage", { { 0, K_MSG, 1 } } },
    { "NtUserTranslateMessage", { { 0, K_MSG, 0 } } },
    { "NtUserDispatchMessage", { { 0, K_MSG, 0 } } },
    { "NtUserCallMsgFilter", { { 0, K_MSG, 1 } } },
    { "NtUserTranslateAccelerator", { { 2, K_MSG, 0 } } },
    { "NtUserFindWindowEx", { { 2, K_US, 0 }, { 3, K_US, 0 } } },
    { "NtUserGetGUIThreadInfo", { { 1, K_GUITI, 1 } } },
    { "NtUserGetCursorInfo", { { 0, K_CURINFO, 1 } } },
    { "NtUserSetWindowsHookEx", { { 1, K_US, 0 } } },
    { "NtUserGetClassInfo", { { 1, K_US, 0 }, { 2, K_WCEX, 1 }, { 3, K_PTR, 1 } } },
    { "NtUserGetClassName", { { 2, K_US, 1 } } },
    { "NtUserBeginPaint", { { 1, K_PAINT, 1 } } },
    { "NtUserEndPaint", { { 1, K_PAINT, 0 } } },
    { "NtUserFindExistingCursorIcon", { { 0, K_US, 0 }, { 1, K_US, 0 } } },
    { "NtUserSetCursorIconData", { { 1, K_US, 0 }, { 2, K_US, 0 }, { 3, K_CURSORDATA, 0 } } },
    { "NtUserGetIconInfo", { { 1, K_ICONINFO, 1 }, { 2, K_US, 1 }, { 3, K_US, 1 } } },
    { "NtUserThunkedMenuItemInfo", { { 4, K_MII, 0 }, { 5, K_US, 0 } } },   /* (AppendMenu, InsertMenuItem, SetMenuItemInfo) */
    /* (every other call of ReactOS's ntuser.h and ntgdi.h that takes a UNICODE_STRING: 0200) */
    { "NtUserGetMenuBarInfo", { { 3, K_MBI, 1 } } },   /* (GetMenuBarInfo) */
    { "NtUserGetClipboardData", { { 1, K_GCD, 1 } } },     /* (x64's 16 bytes over 12: the caller's saved registers) */
    { "NtGdiCreateDIBSection", { { 8, K_PTR, 1 } } },
    { "NtUserEnumDisplayMonitors", { { 2, K_PTR, 1 } } },   /* (its HMONITOR array, 4 bytes each: NOT's one monitor) */   /* (its void **bits: 4 bytes in a 32-bit program, NOT wrote 8) */
    { "NtUserRegisterWindowMessage", { { 0, K_US, 0 } } },   /* (RegisterWindowMessage, RegisterClipboardFormat) */
    { "NtUserUnregisterClass", { { 0, K_US, 0 } } },
    { "NtUserGetAtomName", { { 1, K_US, 1 } } },
    { "NtUserGetKeyboardLayoutName", { { 0, K_US, 1 } } },
    { "NtUserGetWOWClass", { { 1, K_US, 0 } } },
    { "NtUserLoadKeyboardLayoutEx", { { 4, K_US, 0 } } },
    { "NtUserChangeDisplaySettings", { { 0, K_US, 0 } } },
    { "NtUserEnumDisplayDevices", { { 0, K_US, 0 } } },
    { "NtUserEnumDisplaySettings", { { 0, K_US, 0 } } },
    { "NtUserCreateDesktop", { { 1, K_US, 0 } } },
    { "NtUserResolveDesktop", { { 1, K_US, 0 } } },
    { "NtUserDrawCaptionTemp", { { 5, K_US, 0 } } },
    { "NtUserSetWinEventHook", { { 3, K_US, 0 } } },
    { "NtUserRegisterUserApiHook", { { 0, K_US, 0 }, { 1, K_US, 0 } } },
    { "NtGdiOpenDCW", { { 0, K_US, 0 }, { 2, K_US, 0 } } },
};

int w32k32_args_in(struct call *c)
{
    struct ov *o = 0;
    for (int i = 0; i < NOV && !o; i++)
        if (!ovs[i].used)
            o = &ovs[i];
    if (!o) {
        fprintf(stderr, "not: 32-bit win32k calls: more than %d at once\n", NOV);
        return -1;
    }
    memset(o, 0, offsetof(struct ov, buf));
    o->used = 1, o->pid = c->q.pid, o->tid = c->q.tid, o->depth = callback_depth(c->q.pid, c->q.tid);
    o->nr = c->q.nr;
    w32k32_novs++;
    if (traced("ov"))
        fprintf(stderr, "not: %d/%d ov %d in: %s depth %d\n", c->q.pid, c->q.tid, (int)(o - ovs), nt_call_name(c->q.nr),
                o->depth);
    uint64_t t0 = w32k32_ns();
    gdi_wow_in(c->q.pid);               /* (what its gdi32 changed in its attributes: NOT's copy) */
    w32k32_prof_gdi += w32k32_ns() - t0;
    if (++w32k32_prof_calls % 1000 == 0)
        fprintf(stderr, "not: 32-bit win32k calls %llu: mirror %llu ms, GDI attributes %llu ms\n",
                (unsigned long long)w32k32_prof_calls, (unsigned long long)(w32k32_prof_mirror / 1000000),
                (unsigned long long)(w32k32_prof_gdi / 1000000));
    const char *name = nt_call_name(c->q.nr);
    int hc = !strcmp(name, "NtUserBuildHwndList") ? 4 : !strcmp(name, "NtUserGetKeyboardLayoutList") ? 0 : -1;
    if (hc >= 0 && a_get(c, hc + 1) && a_get(c, hc)) {   /* (HWND[count], HKL[count] out: 4 bytes each) */
        uint32_t n = (uint32_t)a_get(c, hc), cap = (OV_SLOT - 64) / 8;
        if (n > cap)
            n = cap;
        uint32_t at = ov_take(o, 8 * n);
        if (at != (uint32_t)-1 && o->nout < 4) {
            memset(o->buf + at, 0, 8 * n);
            o->out[o->nout++] = (struct ovout){ a_get(c, hc + 1), at, (uint32_t)K_HWNDS | n << 8 };
            a_set(c, hc, n);
            a_set(c, hc + 1, ov_addr(o, at));
        }
        return 0;
    }
    if (!strcmp(name, "NtUserBuildPropList") && a_get(c, 1) && a_get(c, 2)) {   /* (doublecmd32's heap, 0226) */
        uint32_t n = (uint32_t)a_get(c, 2) / 8, cap = (OV_SLOT - 64) / 16;   /* (its size in bytes: 8 an item) */
        if (n > cap)
            n = cap;
        if (n > 512)
            n = 512;
        uint32_t at = ov_take(o, 16 * n);
        if (at != (uint32_t)-1 && o->nout < 4) {
            memset(o->buf + at, 0, 16 * n);
            o->out[o->nout++] = (struct ovout){ a_get(c, 1), at, (uint32_t)K_PROPS | n << 8 };
            a_set(c, 2, 16 * n);
            a_set(c, 1, ov_addr(o, at));
        }
        return 0;
    }
    if (!strcmp(name, "NtUserMessageCall") && a_get(c, 3) && o->nout < 4) {
        /* (a message's lParam structure with pointer-sized fields: a window procedure's DefWindowProc, or a
           SendMessage to another thread's window; back after it where the answer is in it) */
        for (uint32_t i = 0; i < sizeof msg_layouts / sizeof msg_layouts[0]; i++) {
            if (msg_layouts[i].msg != (uint32_t)a_get(c, 1) || !msg_layouts[i].out)
                continue;
            uint64_t p = a_get(c, 3), q = conv_in(c, o, K_LAYOUT | (int)i << 8, p);
            if (q != (uint64_t)-1) {
                a_set(c, 3, q);
                if (msg_layouts[i].out == 1)
                    o->out[o->nout++] = (struct ovout){ p, (uint32_t)(q - ov_addr(o, 0)), (uint32_t)(K_LAYOUT | i << 8) };
            }
            return 0;
        }
    }
    if (!strcmp(name, "NtUserMessageCall") && a_get(c, 5) == 0x02B8 /* FNID_SENDMESSAGECALLBACK */ && a_get(c, 4)) {
        uint64_t q = conv_in(c, o, K_CBINFO, a_get(c, 4));
        if (q != (uint64_t)-1)
            a_set(c, 4, q);
        return 0;
    }
    for (size_t i = 0; i < sizeof ovcalls / sizeof ovcalls[0]; i++) {
        if (strcmp(ovcalls[i].name, name))
            continue;
        for (int j = 0; j < 4 && ovcalls[i].a[j].kind; j++) {
            int ai = ovcalls[i].a[j].arg;
            uint64_t p = a_get(c, ai), q = conv_in(c, o, ovcalls[i].a[j].kind, p);
            if (q == (uint64_t)-1) {
                fprintf(stderr, "not: %s's argument %d (i386) at %#llx: not read\n", name, ai, (unsigned long long)p);
                continue;               /* (left as it is: the handler finds it unreadable, or its own) */
            }
            a_set(c, ai, q);
            if (ovcalls[i].a[j].out && q && o->nout < 4)
                o->out[o->nout++] = (struct ovout){ p, (uint32_t)(q - ov_addr(o, 0)), (uint32_t)ovcalls[i].a[j].kind };
        }
        break;
    }
    return 0;
}

int w32k32_args_out(struct call *c)
{
    int d = callback_depth(c->q.pid, c->q.tid), best = -1;
    for (int i = 0; i < NOV; i++)       /* (the thread's deepest at or below this depth: a call ended from a callback's
                                           continuation, a hook's, still counts that callback) */
        if (ovs[i].used && ovs[i].pid == c->q.pid && ovs[i].tid == c->q.tid && ovs[i].depth <= d &&
            ovs[i].nr == c->q.nr && (best < 0 || ovs[i].depth > ovs[best].depth))
            best = i;                   /* (one made for this call first) */
    for (int i = 0; i < NOV && best < 0; i++)   /* (else one at its own depth, never a shallower one: a kernel call
                                           ended in a callback (otvdm's NtResetEvent in WM_NCPAINT's) took the
                                           BeginPaint's under it, whose PAINTSTRUCT then had no DC: 0218) */
        if (ovs[i].used && ovs[i].pid == c->q.pid && ovs[i].tid == c->q.tid && ovs[i].depth == d)
            best = i;
    if (verbose)
        fprintf(stderr, "not:   32-bit call's end: depth %d, overlay %d (depth %d)\n", d, best, best >= 0 ? ovs[best].depth : -1);
    if (traced("ov"))
        fprintf(stderr, "not: %d/%d ov %d out: %s depth %d, the overlay's %s depth %d\n", c->q.pid, c->q.tid, best,
                nt_call_name(c->q.nr), d, best >= 0 ? nt_call_name(ovs[best].nr) : "-", best >= 0 ? ovs[best].depth : -1);
    if (best < 0)
        return 0;
    struct ov *o = &ovs[best];
    for (int j = 0; j < o->nout; j++)
        conv_out(o, &o->out[j]);
    gdi_wow_out(c->q.pid);
    o->used = 0;
    w32k32_novs--;
    return 1;
}

/* a 32-bit gdi32's batch (its TEB32's GdiTebBatch): each command as x64's into out (its size there, the header's
   Size rewritten), the batch taken (its offset and count 0); 0: none. Commands: GdiBatchCmd's, gdi32's own
   (win32ss/include/ntgdibad.h): their fixed parts by the mirror's tables, a text's string and widths after */
int w32k32_batch(int pid, uint64_t teb, uint64_t *hdc, uint8_t *out, uint32_t cap)
{
    uint64_t t32 = teb + W32K_TEB32_OFFSET;
    uint32_t count = 0, hd[2];
    uint8_t in[W32K32_GDI_TEB_BATCH_SIZE];
    /* (the count in the 64-bit TEB, as on Windows' WoW64: the 32-bit one's GdiBatchCount is that TEB's address, which
       otvdm reads; ReactOS patch 0067's gdi32 counts there; the batch itself in the 32-bit TEB) */
    if (peek(pid, teb + W32K_TEB_GdiBatchCount, &count, 4) || !count || peek(pid, t32 + W32K32_TEB_GdiTebBatch, hd, 8))
        return 0;
    uint32_t n = hd[0] < sizeof in - 8 ? hd[0] : sizeof in - 8, o = 0;
    if (n && peek(pid, t32 + W32K32_TEB_GdiTebBatch + W32K32_GDI_TEB_BATCH_Buffer, in, n))
        n = 0;
    *hdc = h64(hd[1]);
    static const struct { uint16_t cmd; const struct mfield *mf; uint16_t z64, z32, tail64, tail32; } k[] = {
        { 0, mf_GDIBSPATBLT, W32K_MIRROR_GDIBSPATBLT_SIZE64, W32K_MIRROR_GDIBSPATBLT_SIZE32, 0, 0 },
        { 2, mf_GDIBSTEXTOUT, W32K_GDIBSTEXTOUT_String, W32K32_GDIBSTEXTOUT_String, W32K_GDIBSTEXTOUT_String,
          W32K32_GDIBSTEXTOUT_String },
        { 3, mf_GDIBSEXTTEXTOUT, W32K_MIRROR_GDIBSEXTTEXTOUT_SIZE64, W32K_MIRROR_GDIBSEXTTEXTOUT_SIZE32, 0, 0 },
        { 4, mf_GDIBSSETBRHORG, W32K_MIRROR_GDIBSSETBRHORG_SIZE64, W32K_MIRROR_GDIBSSETBRHORG_SIZE32, 0, 0 },
        { 5, mf_GDIBSEXTSELCLPRGN, W32K_MIRROR_GDIBSEXTSELCLPRGN_SIZE64, W32K_MIRROR_GDIBSEXTSELCLPRGN_SIZE32, 0, 0 },
        { 6, mf_GDIBSOBJECT, W32K_MIRROR_GDIBSOBJECT_SIZE64, W32K_MIRROR_GDIBSOBJECT_SIZE32, 0, 0 },
        { 7, mf_GDIBSOBJECT, W32K_MIRROR_GDIBSOBJECT_SIZE64, W32K_MIRROR_GDIBSOBJECT_SIZE32, 0, 0 },
        { 8, mf_GDIBSOBJECT, W32K_MIRROR_GDIBSOBJECT_SIZE64, W32K_MIRROR_GDIBSOBJECT_SIZE32, 0, 0 },
    };
    for (uint32_t at = 0; at + 4 <= n;) {
        uint16_t size = *(uint16_t *)(in + at), cmd = *(uint16_t *)(in + at + 2);
        if (size < 4 || at + size > n)
            break;
        size_t i = 0;
        while (i < sizeof k / sizeof k[0] && k[i].cmd != cmd)
            i++;
        if (i == sizeof k / sizeof k[0] || size < k[i].z32) {
            fprintf(stderr, "not: a 32-bit gdi32's batch command %u (%u bytes): not converted\n", cmd, size);
            at += size;
            continue;
        }
        uint32_t tail = k[i].tail32 ? size - k[i].tail32 : 0, z = k[i].z64 + tail;
        z = (z + 3) & ~3u;
        if (o + z > cap)
            break;
        memset(out + o, 0, z);
        w32k32_conv_back(k[i].mf, in + at, out + o);
        if (tail)
            memcpy(out + o + k[i].tail64, in + at + k[i].tail32, tail);
        *(uint16_t *)(out + o) = (uint16_t)z;
        *(uint16_t *)(out + o + 2) = cmd;
        o += z;
        at += size;
    }
    if (verbose)
        fprintf(stderr, "not:   32-bit gdi batch: %u commands, %u bytes, hdc %#x -> %#llx, %u bytes x64's\n", count, n,
                hd[1], (unsigned long long)*hdc, o);
    uint32_t zero[2] = { 0, 0 };
    poke(pid, t32 + W32K32_TEB_GdiTebBatch, zero, 8);
    poke(pid, teb + W32K_TEB_GdiBatchCount, zero, 4);
    return (int)o;
}
