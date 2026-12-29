/* impfix: imports a ReactOS DLL lacks (ticket 0119). A program built for Vista or later imports, say,
   kernel32.dll!InitializeSRWLock; ReactOS's kernel32 is Server 2003's and has it in kernel32_vista.dll instead, so
   ReactOS's loader fails the program (c0000139). NOT maps the images (peload: a program; nt_file.c: an image
   section), so it resolves such an import where it is: each one that the named DLL (one of system32's) does not
   export, but its _vista sibling or NOT's notext.dll (not/drv/notext.c: the few ReactOS has nowhere) does, gets an
   import descriptor of its own for that DLL, one entry long, aimed at the same IAT slot; the first descriptor's entry
   for it becomes an import of the DLL's first export by ordinal (resolvable; its slot then overwritten, the
   descriptors being snapped in order). The descriptors are copied into one page more at the image's end, read-only.
   Nothing changes for an image whose imports all resolve and that is not bound, or one with an import found nowhere
   (it fails as before). A bound image (bound to Windows' DLLs) is unbound: its descriptors snapped afresh.
   An import notext.dll overrides (its export ovr_DLL_NAME: ReactOS has it, but wrong for NOT) goes there the same
   way, whether the DLL has it or not (notext.dll itself: not changed, its callers' DLL its own).
   An API set's descriptor (api-ms-*, ext-ms-*) that no DLL of system32 is named after (ReactOS's loader maps only
   some sets, and to kernel32 when the functions are advapi32's, shcore's or version's: Firefox's mozglue.dll,
   Neovim's DbgHelp.dll), or one that is (ReactOS's loader maps its table's names first, often to a DLL without the
   function: the WinRT sets to ole32, KeePassXC's), becomes kernel32.dll's, its functions kernel32 lacks each where
   one of imf_hosts has it, else the set's own file (the crt sets: left as they are).
   A 32-bit image (PE32, WoW64's: 0200) the same, its DLLs syswow64's (SYS32 the caller's), 4-byte entries.
   imp_fix(fd, hdr, hn, sys32, f): hdr the PE32+ or PE32 headers (changed: the import directory, no bound imports, SizeOfImage);
   f: the page and the import entries to change. Returns 1: changed; 0: nothing to do. */
#ifndef IMPFIX_H
#define IMPFIX_H
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

struct impfix {
    uint32_t rva;                       /* the page added (0: none) */
    int w;                              /* an import entry's size: 8 (PE32+), 4 (PE32) */
    uint8_t page[4096];
    int n;
    struct { uint32_t rva; uint64_t v; } patch[256];
};

struct impfix_sec { uint32_t va, vsize, raw, rawsize; };

static int imf_off(const struct impfix_sec *s, int ns, uint32_t rva, uint32_t *off)
{
    for (int i = 0; i < ns; i++) {
        uint32_t sz = s[i].vsize > s[i].rawsize ? s[i].vsize : s[i].rawsize;
        if (rva >= s[i].va && rva < s[i].va + sz) {
            if (rva - s[i].va >= s[i].rawsize)
                return -1;
            *off = s[i].raw + rva - s[i].va;
            return 0;
        }
    }
    return -1;
}

/* a system32 DLL's exported names (sorted), kept: the files do not change while NOT runs */
struct imf_dll { char name[64]; const char *sys; int found, n; uint32_t ordbase; char **names; };   /* (sys: its folder,
                                           system32 or syswow64: the same name in both) */
#define IMF_NDLL 512                    /* (each name asked for, a _vista sibling found or not too: 48 ran out under
                                           CPython, its iphlpapi imports then left unfixed, 0161) */
static struct imf_dll imf_dlls[IMF_NDLL];

static int imf_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static struct imf_dll *imf_load(const char *sys32, const char *name)
{
    struct imf_dll *d = 0;
    for (int i = 0; i < IMF_NDLL; i++) {
        if (imf_dlls[i].name[0] && !strcasecmp(imf_dlls[i].name, name) && !strcmp(imf_dlls[i].sys, sys32))
            return &imf_dlls[i];
        if (!imf_dlls[i].name[0] && !d)
            d = &imf_dlls[i];
    }
    if (!d) {
        static int said;
        if (!said++)
            fprintf(stderr, "not: impfix: its DLL cache full (%d): imports of %s and later DLLs left as they are\n", IMF_NDLL, name);
        return 0;
    }
    if (strlen(name) >= sizeof d->name)
        return 0;
    if (!(d->sys = strdup(sys32)))
        return 0;
    snprintf(d->name, sizeof d->name, "%s", name);
    char path[4096] = "";
    DIR *dir = opendir(sys32);
    for (struct dirent *e; dir && (e = readdir(dir));)
        if (!strcasecmp(e->d_name, name)) {
            snprintf(path, sizeof path, "%s/%s", sys32, e->d_name);
            break;
        }
    if (dir)
        closedir(dir);
    int fd = path[0] ? open(path, O_RDONLY | O_CLOEXEC) : -1;
    if (fd < 0)
        return d;
    uint8_t h[4096];
    ssize_t hn = pread(fd, h, sizeof h, 0);
    uint32_t pe = hn >= 0x40 ? *(uint32_t *)(h + 0x3C) : 0;
    if (hn < 0x200 || pe > (uint32_t)hn - 0x108 || memcmp(h + pe, "PE\0\0", 4) ||
        (*(uint16_t *)(h + pe + 24) != 0x20B && *(uint16_t *)(h + pe + 24) != 0x10B)) {
        close(fd);
        return d;
    }
    const uint8_t *fh = h + pe + 4, *oh = fh + 20;
    int ns = *(uint16_t *)(fh + 2);
    const uint8_t *sp = oh + *(uint16_t *)(fh + 16);
    struct impfix_sec s[96];
    if (ns > 96 || sp + 40 * ns > h + hn) {
        close(fd);
        return d;
    }
    for (int i = 0; i < ns; i++)
        s[i] = (struct impfix_sec){ *(uint32_t *)(sp + 40 * i + 12), *(uint32_t *)(sp + 40 * i + 8),
                                    *(uint32_t *)(sp + 40 * i + 20), *(uint32_t *)(sp + 40 * i + 16) };
    uint32_t erva = *(uint32_t *)(oh + (*(uint16_t *)oh == 0x10B ? 96 : 112)), off, ex[10];
    d->found = 1;
    if (!erva || imf_off(s, ns, erva, &off) || pread(fd, ex, sizeof ex, off) != sizeof ex) {
        close(fd);
        return d;
    }
    uint32_t nn = ex[6], npt = ex[8];   /* NumberOfNames, AddressOfNames */
    d->ordbase = ex[4];
    if (nn > 65536 || imf_off(s, ns, npt, &off)) {
        close(fd);
        return d;
    }
    uint32_t *rv = malloc(nn * 4 + 4);
    d->names = calloc(nn + 1, sizeof *d->names);
    if (!rv || !d->names || pread(fd, rv, nn * 4, off) != (ssize_t)(nn * 4)) {
        free(rv);
        close(fd);
        return d;
    }
    for (uint32_t i = 0; i < nn; i++) {
        char b[256];
        ssize_t k;
        if (imf_off(s, ns, rv[i], &off) || (k = pread(fd, b, sizeof b - 1, off)) <= 0)
            continue;
        b[k] = 0;
        if ((d->names[d->n] = strdup(b)))
            d->n++;
    }
    free(rv);
    close(fd);
    qsort(d->names, (size_t)d->n, sizeof *d->names, imf_cmp);
    return d;
}

static int imf_has(const struct imf_dll *d, const char *fn)
{
    return d && d->n && bsearch(&fn, d->names, (size_t)d->n, sizeof *d->names, imf_cmp);
}

/* where an API set's functions are (Windows 10's sets: kernelbase's split over ReactOS's DLLs; kernel32 first) */
static const char *const imf_hosts[] = { "advapi32.dll", "advapi32_vista.dll", "ntdll.dll", "user32.dll", "gdi32.dll",
    "shcore.dll", "shell32.dll", "shlwapi.dll", "version.dll", "ole32.dll", "oleaut32.dll", "ucrtbase.dll", "ws2_32.dll",
    "bcrypt.dll", "crypt32.dll", "secur32.dll", "cfgmgr32.dll", "setupapi.dll", "psapi.dll", "userenv.dll", "rpcrt4.dll",
    "powrprof.dll", "uxtheme.dll", "dwmapi.dll", "imm32.dll", "winmm.dll", "wtsapi32.dll", "dbghelp.dll",
    "combase.dll", "wintypes.dll", 0 };   /* (combase: the WinRT sets', which ReactOS maps to ole32: Qt 6's, mpv's) */

static int imp_fix(int fd, uint8_t *h, size_t hn, const char *sys32, struct impfix *f)
{
    f->rva = 0, f->n = 0;
    uint32_t pe = *(uint32_t *)(h + 0x3C);
    if (hn < 0x200 || pe > hn - 0x108 || (*(uint16_t *)(h + pe + 24) != 0x20B && *(uint16_t *)(h + pe + 24) != 0x10B))
        return 0;
    uint8_t *fh = h + pe + 4, *oh = fh + 20;
    int w = *(uint16_t *)oh == 0x10B ? 4 : 8;
    uint8_t *dd = oh + (w == 4 ? 96 : 112);   /* (the data directories) */
    f->w = w;
    int ns = *(uint16_t *)(fh + 2);
    const uint8_t *sp = oh + *(uint16_t *)(fh + 16);
    if (ns > 96 || sp + 40 * ns > h + hn || *(uint32_t *)(dd - 4) < 2)
        return 0;
    struct impfix_sec s[96];
    for (int i = 0; i < ns; i++)
        s[i] = (struct impfix_sec){ *(uint32_t *)(sp + 40 * i + 12), *(uint32_t *)(sp + 40 * i + 8),
                                    *(uint32_t *)(sp + 40 * i + 20), *(uint32_t *)(sp + 40 * i + 16) };
    uint32_t irva = *(uint32_t *)(dd + 8), off;
    uint8_t desc[64][20];
    int nd = 0;
    if (!irva || imf_off(s, ns, irva, &off))
        return 0;
    for (; nd < 64; nd++) {
        if (pread(fd, desc[nd], 20, off + 20 * (uint32_t)nd) != 20)
            return 0;
        if (!*(uint32_t *)(desc[nd] + 12))
            break;
    }
    if (nd == 64)
        return 0;
    /* the page: the descriptors (old, then new), each new one's two-entry list, the DLLs' names */
    int nnew = 0;
    uint8_t add[96][20];
    uint64_t lists[96];
    char alts[96][64], ovr[96][96];     /* (an override's: its name in notext.dll, else "") */
    int ren[64] = { 0 }, nren = 0;      /* (an API set's descriptor, kernel32's now) */
    for (int i = 0; i < nd; i++) {
        char dn[64] = "";
        uint32_t oft = *(uint32_t *)desc[i], ft = *(uint32_t *)(desc[i] + 16);
        if (imf_off(s, ns, *(uint32_t *)(desc[i] + 12), &off) || pread(fd, dn, sizeof dn - 1, off) <= 0 || !oft)
            continue;
        struct imf_dll *d = imf_load(sys32, dn), *self = 0;
        char selfn[64] = "";
        int aps = 0;
        if ((!strncasecmp(dn, "api-ms-", 7) && strncasecmp(dn, "api-ms-win-crt-", 15)) || !strncasecmp(dn, "ext-ms-", 7)) {   /* (an API set, a file of its name or
                                           not: ReactOS's loader maps the names its table has before it looks for one,
                                           to kernel32 or ole32 often without the function: KeePassXC's winrt set) */
            if (d && d->found && d->n)
                self = d, snprintf(selfn, sizeof selfn, "%s", dn);   /* (the file: the last resort, NOT's own sets) */
            d = imf_load(sys32, "kernel32.dll");
            aps = 1;
            snprintf(dn, sizeof dn, "kernel32.dll");
        }
        if (!d || !d->found || !d->n)
            continue;
        if (aps)                        /* (the crt sets: not-winrt's forwarders, ucrtbase's hundreds: as they are) */
            ren[i] = 1, nren++;
        char vn[64];
        const char *dot = strrchr(dn, '.');
        snprintf(vn, sizeof vn, "%.*s_vista.dll", dot ? (int)(dot - dn) : (int)strlen(dn), dn);
        struct imf_dll *v = imf_load(sys32, vn), *x = imf_load(sys32, "notext.dll");
        if (imf_off(s, ns, oft, &off))
            continue;
        for (uint32_t k = 0; k < 8192 && f->n < 256 && nnew < 96; k++) {
            uint64_t e = 0;
            char fn[128];
            uint32_t o2;
            ssize_t r;
            if (pread(fd, &e, (size_t)w, off + (uint32_t)w * k) != w || !e)
                break;
            if (e >> (8 * w - 1) || imf_off(s, ns, (uint32_t)e + 2, &o2) || (r = pread(fd, fn, sizeof fn - 1, o2)) <= 0)
                continue;
            fn[r] = 0;
            char on[96];                /* (an override: ovr_DLL_NAME in notext.dll, DLL lower case) */
            int ol = snprintf(on, sizeof on, "ovr_%.*s_%s", dot ? (int)(dot - dn) : (int)strlen(dn), dn, fn);
            for (int q = 4; q < ol && on[q] != '_'; q++)
                on[q] = (char)(on[q] >= 'A' && on[q] <= 'Z' ? on[q] + 32 : on[q]);
            int over = ol < (int)sizeof on && imf_has(x, on);
            if (!over && imf_has(d, fn))
                continue;
            const char *alt = over ? "notext.dll" : imf_has(v, fn) ? vn : imf_has(x, fn) ? "notext.dll" : 0;
            for (int q = 0; aps && !alt && imf_hosts[q]; q++)
                if (imf_has(imf_load(sys32, imf_hosts[q]), fn))
                    alt = imf_hosts[q];
            if (aps && !alt && imf_has(self, fn))
                alt = selfn;
            if (!alt)
                continue;
            snprintf(ovr[nnew], sizeof ovr[0], "%s", over ? on : "");
            f->patch[f->n].rva = oft + (uint32_t)w * k;
            f->patch[f->n++].v = 1ull << (8 * w - 1) | d->ordbase;   /* (its first export, by ordinal) */
            memset(add[nnew], 0, 20);
            *(uint32_t *)(add[nnew] + 16) = ft + (uint32_t)w * k;
            lists[nnew] = e;
            snprintf(alts[nnew++], 64, "%s", alt);
        }
    }
    int bound = *(uint32_t *)(dd - 4) > 11 && *(uint32_t *)(dd + 11 * 8 + 4);   /* (bound to another system's DLLs:
                                           their forwarders in its IAT, which ReactOS's loader follows: Audacity 4's
                                           Qt6Core, bound to Windows' icuuc (its functions icu.dll's): icu.ucnv_open) */
    for (int i = 0; i < nd && !bound; i++)
        bound = *(uint32_t *)(desc[i] + 4) != 0;
    if (!nnew && !nren && !bound)
        return 0;
    uint32_t dsz = (uint32_t)(nd + nnew + 1) * 20, lo = (dsz + 15) & ~15u, no = lo + 16 * (uint32_t)nnew;
    uint32_t need = no + (nren ? sizeof "kernel32.dll" : 0);
    for (int j = 0; j < nnew; j++)
        need += (uint32_t)strlen(alts[j]) + 1 + (ovr[j][0] ? 4 + (uint32_t)strlen(ovr[j]) : 0);
    if (need > sizeof f->page) {
        f->n = 0;
        return 0;
    }
    uint32_t size = *(uint32_t *)(oh + 56), rva = (size + 0xFFF) & ~0xFFFu;
    memset(f->page, 0, sizeof f->page);
    if (nren) {                         /* (the API sets' new name) */
        memcpy(f->page + no, "kernel32.dll", sizeof "kernel32.dll");
        for (int i = 0; i < nd; i++)
            if (ren[i])
                *(uint32_t *)(desc[i] + 12) = rva + no;
        no += sizeof "kernel32.dll";
    }
    for (int i = 0; i < nd; i++) {
        memcpy(f->page + 20 * i, desc[i], 20);
        *(uint32_t *)(f->page + 20 * i + 4) = 0;            /* (not bound: snapped) */
        *(uint32_t *)(f->page + 20 * i + 8) = 0;            /* (no forwarder chain) */
    }
    for (int j = 0; j < nnew; j++) {
        uint8_t *a = f->page + 20 * (nd + j);
        memcpy(a, add[j], 20);
        *(uint32_t *)a = rva + lo + 16 * (uint32_t)j;
        memcpy(f->page + lo + 16 * j, &lists[j], (size_t)w);
        *(uint32_t *)(a + 12) = rva + no;
        size_t l = strlen(alts[j]) + 1;
        memcpy(f->page + no, alts[j], l);
        no += (uint32_t)l;
        if (ovr[j][0]) {                /* (its own hint and name, the override's) */
            no = (no + 1) & ~1u;
            uint64_t hn2 = rva + no;
            memcpy(f->page + lo + 16 * j, &hn2, (size_t)w);
            l = strlen(ovr[j]) + 1;
            memcpy(f->page + no + 2, ovr[j], l);
            no += 2 + (uint32_t)l;
        }
    }
    *(uint32_t *)(dd + 8) = rva, *(uint32_t *)(dd + 12) = dsz;
    if (*(uint32_t *)(dd - 4) > 11)
        memset(dd + 11 * 8, 0, 8);                          /* bound imports: none */
    *(uint32_t *)(oh + 56) = rva + 0x1000;
    f->rva = rva;
    return 1;
}
#endif
