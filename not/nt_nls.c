/* NOT: the NT 6 system calls ReactOS added after 56ca095 that its newer userland uses (ticket 0149: ReactOS's whole
   userland from one later commit, 2f40c31; numbers 296-300 of its sysfuncs.lst, after the ones before, so an older
   ntdll never makes them):
     NtGetCurrentProcessorNumberEx(PROCESSOR_NUMBER *)       the CPU, group 0
     NtGetNextProcess, NtGetNextThread                       no more entries (NOT keeps no such walk yet)
     NtInitializeNlsFiles(base *, lcid *, size *, version *) locale.nls mapped, the system locale
     NtGetNlsSectionPtr(type, id, context, base *, size *)   an NLS file mapped: sort keys, case map, a code page, a
                                                             normalization form (the kernel's ExpGetNlsFilePath's)
   Each file is mapped read-only and private into the caller (openat, mmap, close there: NT shares one section for all
   processes; here each has its own copy of the same pages from the page cache). */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include "not.h"

#define STATUS_NO_MORE_ENTRIES 0x8000001Au
#define STATUS_INVALID_PARAMETER_1 0xC00000EFu
#define STATUS_OBJECT_NAME_NOT_FOUND_ 0xC0000034u

/* NtGetCurrentProcessorNumberEx(number*): its number too */
void nt_get_current_processor_number_ex(struct call *c)
{
    uint8_t pn[4] = { 0, 0, 0, 0 };     /* Group (16 bits), Number, Reserved */
    if (arg(c, 0) && poke(c->q.pid, arg(c, 0), pn, sizeof pn)) {
        done(c, 0xC0000005u);
        return;
    }
    done_value(c, 0);
}

void nt_get_next_process(struct call *c)
{
    done(c, STATUS_NO_MORE_ENTRIES);
}

void nt_get_next_thread(struct call *c)
{
    done(c, STATUS_NO_MORE_ENTRIES);
}

/* the mapping: v[0] the file's size, v[1] the client's fd, v[2] the base, v[3] which call (0 NtInitializeNlsFiles,
   1 NtGetNlsSectionPtr) */
static void nls_closed(struct call *c, int64_t r)
{
    (void)r;
    uint64_t base = c->v[2], size = c->v[0];
    if (!base) {
        done(c, 0xC0000017u);           /* STATUS_NO_MEMORY */
        return;
    }
    if (c->v[3] == 0) {
        uint32_t lcid = 0x0409;         /* (the system locale: en-US, as NtQueryDefaultLocale's) */
        if (poke(c->q.pid, arg(c, 0), &base, 8) || poke(c->q.pid, arg(c, 1), &lcid, 4) ||
            poke(c->q.pid, arg(c, 2), &size, 8)) {
            done(c, 0xC0000005u);
            return;
        }
        if (arg(c, 3) && !wow_process(c)) {   /* (ReactOS's fourth argument; Windows' and Wine's wow64 thunk
                                                 pass three: there it is anything, 0200) */
            uint32_t ver = 0;
            poke(c->q.pid, arg(c, 3), &ver, 4);
        }
    } else if (poke(c->q.pid, arg(c, 3), &base, 8) || poke(c->q.pid, arg(c, 4), &size, 8)) {
        done(c, 0xC0000005u);
        return;
    }
    done(c, 0);
}

static void nls_mapped(struct call *c, int64_t r)
{
    if (r < 0 && r > -4096) {
        fprintf(stderr, "not: %d: an NLS file not mapped (%lld)\n", c->q.pid, (long long)r);
        c->v[2] = 0;
        delegate(c, nls_closed, L_close, c->v[1], 0, 0, 0, 0, 0);   /* (answered there: no base) */
        return;
    }
    c->v[2] = (uint64_t)r;
    delegate(c, nls_closed, L_close, c->v[1], 0, 0, 0, 0, 0);
}

static void nls_opened(struct call *c, int64_t r)
{
    if (r < 0) {
        done(c, STATUS_OBJECT_NAME_NOT_FOUND_);
        return;
    }
    c->v[1] = (uint64_t)r;
    delegate(c, nls_mapped, L_mmap, 0, c->v[0], PROT_READ, MAP_PRIVATE, (uint64_t)r, 0);
}

static void nls_map(struct call *c, const char *rel, int which)
{
    const char *root = getenv("NOT_ROOT") ? getenv("NOT_ROOT") : "/usr/lib/not";
    char path[512];
    struct stat st;
    snprintf(path, sizeof path, "%s/c/ReactOS/%s", root, rel);
    if (stat(path, &st) || !S_ISREG(st.st_mode) || !st.st_size) {
        fprintf(stderr, "not: %d: NLS file %s: none\n", c->q.pid, path);
        done(c, STATUS_OBJECT_NAME_NOT_FOUND_);
        return;
    }
    c->v[0] = (uint64_t)st.st_size, c->v[3] = (uint64_t)which;
    uint64_t p = scratch(c, 0, path, strlen(path) + 1);
    delegate(c, nls_opened, L_openat, (uint64_t)-100 /* AT_FDCWD */, p, O_RDONLY | O_CLOEXEC, 0, 0, 0);
}

void nt_initialize_nls_files(struct call *c)
{
    nls_map(c, "system32/locale.nls", 0);
}

void nt_get_nls_section_ptr(struct call *c)
{
    uint32_t type = (uint32_t)arg(c, 0), id = (uint32_t)arg(c, 1);
    char rel[64];
    switch (type) {
    case 9:                             /* NLS_SECTION_SORTKEYS */
        if (id) {
            done(c, STATUS_INVALID_PARAMETER_1);
            return;
        }
        snprintf(rel, sizeof rel, "Globalization/Sorting/sortdefault.nls");
        break;
    case 10:                            /* NLS_SECTION_CASEMAP */
        if (id) {
            done(c, 0xC0000001u);
            return;
        }
        snprintf(rel, sizeof rel, "system32/l_intl.nls");
        break;
    case 11:                            /* NLS_SECTION_CODEPAGE */
        snprintf(rel, sizeof rel, "system32/c_%03u.nls", id);
        break;
    case 12: {                          /* NLS_SECTION_NORMALIZE */
        const char *n = id == 1 ? "nfc" : id == 2 ? "nfd" : id == 5 ? "nfkc" : id == 6 ? "nfkd" : id == 13 ? "idna" : 0;
        if (!n) {
            done(c, STATUS_INVALID_PARAMETER_1);
            return;
        }
        snprintf(rel, sizeof rel, "system32/norm%s.nls", n);
        break;
    }
    default:
        done(c, STATUS_INVALID_PARAMETER_1);
        return;
    }
    nls_map(c, rel, 1);
}
