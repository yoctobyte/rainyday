/* NOT: processes, threads, the system (ticket 0084). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include "not.h"

/* NtQueryInformationProcess(handle, class, info, length, retlen) */
void nt_query_information_process(struct call *c)
{
    uint64_t info = arg(c, 2), len = (uint32_t)arg(c, 3), retlen = arg(c, 4);
    if (arg(c, 0) != (uint64_t)-1) {
        done(c, STATUS_NOT_IMPLEMENTED);        /* (another process's: later) */
        return;
    }
    uint32_t v32;
    uint64_t v64;
    switch ((uint32_t)arg(c, 1)) {
    case 0: {                           /* ProcessBasicInformation */
        uint64_t b[6] = { 0, peb_of(c), 0xFF, 8, NT_ID(c->q.pid), NT_ID(getppid()) };
        done(c, out(c, info, len, b, sizeof b, retlen));
        return;
    }
    case 7:                             /* ProcessDebugPort: none */
    case 0x1A:                          /* ProcessWow64Information: not WOW64 */
        v64 = 0;
        done(c, out(c, info, len, &v64, 8, retlen));
        return;
    case 0x0C:                          /* ProcessDefaultHardErrorMode */
    case 0x1F:                          /* ProcessDebugFlags: NoDebugInherit */
        v32 = 1;
        done(c, out(c, info, len, &v32, 4, retlen));
        return;
    case 0x1E:                          /* ProcessDebugObjectHandle */
        done(c, STATUS_PORT_NOT_SET);
        return;
    case 0x22:                          /* ProcessExecuteFlags: NX on, permanent */
        v32 = 0x1 | 0x8;
        done(c, out(c, info, len, &v32, 4, retlen));
        return;
    case 0x17: {                        /* ProcessDeviceMap: DriveMap, DriveType[32] (x64: 40 bytes; _EX: Flags, 48) */
        if (len != 36 && len != 40 && len != 48) {    /* (36: the Query part alone, as ReactOS's kernel32 asks) */
            done(c, STATUS_INFO_LENGTH_MISMATCH);
            return;
        }
        uint8_t b[48] = { 0 };
        *(uint32_t *)b = 1u << 2 | 1u << 25;   /* C: and Z: */
        b[4 + 2] = b[4 + 25] = 3;           /* DRIVE_FIXED */
        done(c, out(c, info, len, b, (uint32_t)len, retlen));
        return;
    }
    case 0x24:                          /* ProcessCookie */
        v32 = (uint32_t)c->q.pid * 2654435761u ^ 0x5A17C0DEu;
        done(c, out(c, info, len, &v32, 4, retlen));
        return;
    }
    fprintf(stderr, "not: NtQueryInformationProcess: class %#x not implemented\n", (uint32_t)arg(c, 1));
    done(c, STATUS_INVALID_INFO_CLASS);
}

/* NtOpenProcess(HANDLE *, access, OBJECT_ATTRIBUTES *, CLIENT_ID *): the caller's own process (as the current
   process's handle, -1, which every call takes); others' not yet: no process handles in NOT (access denied) */
void nt_open_process(struct call *c)
{
    uint64_t cid[2] = { 0, 0 };
    if (!arg(c, 0) || !arg(c, 3) || peek(c->q.pid, arg(c, 3), cid, sizeof cid)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (cid[0] == NT_ID(c->q.pid)) {
        uint64_t h = (uint64_t)-1;
        done(c, poke(c->q.pid, arg(c, 0), &h, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
        return;
    }
    static int said;
    if (!said++)
        fprintf(stderr, "not: NtOpenProcess: another process (%#llx): no process handles yet, access denied\n",
                (unsigned long long)cid[0]);
    done(c, STATUS_ACCESS_DENIED);
}

/* NtIsProcessInJob(process, job): no jobs here */
void nt_is_process_in_job(struct call *c)
{
    done(c, 0x00000123u);               /* STATUS_PROCESS_NOT_IN_JOB */
}

/* NtSetInformationProcess(handle, class, info, length): taken note of, nothing more yet */
void nt_set_information_process(struct call *c)
{
    if (verbose)
        fprintf(stderr, "not: NtSetInformationProcess: class %#llx accepted\n", (unsigned long long)arg(c, 1));
    done(c, STATUS_SUCCESS);
}

void sys_basic_info(uint8_t b[0x40])
{
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    memset(b, 0, 0x40);
    *(uint32_t *)(b + 0x04) = 156250;                       /* TimerResolution (100 ns) */
    *(uint32_t *)(b + 0x08) = 4096;                         /* PageSize */
    *(uint32_t *)(b + 0x0C) = (uint32_t)sysconf(_SC_PHYS_PAGES);
    *(uint32_t *)(b + 0x10) = 1;                            /* LowestPhysicalPageNumber */
    *(uint32_t *)(b + 0x14) = (uint32_t)sysconf(_SC_PHYS_PAGES);
    *(uint32_t *)(b + 0x18) = 0x10000;                      /* AllocationGranularity */
    *(uint64_t *)(b + 0x20) = 0x10000;                      /* MinimumUserModeAddress */
    *(uint64_t *)(b + 0x28) = 0x7FFFFFFEFFFFull;            /* MaximumUserModeAddress */
    *(uint64_t *)(b + 0x30) = ncpu >= 64 ? ~0ull : (1ull << ncpu) - 1;
    b[0x38] = (uint8_t)ncpu;                                /* NumberOfProcessors */
}

/* NtQuerySystemInformation(class, info, length, retlen) */
void nt_query_system_information(struct call *c)
{
    uint64_t info = arg(c, 1), len = (uint32_t)arg(c, 2), retlen = arg(c, 3);
    switch ((uint32_t)arg(c, 0)) {
    case 0: {                           /* SystemBasicInformation */
        uint8_t b[0x40];
        sys_basic_info(b);
        done(c, out(c, info, len, b, sizeof b, retlen));
        return;
    }
    case 3: {                           /* SystemTimeOfDayInformation: BootTime, CurrentTime, TimeZoneBias (UTC
                                           here, as the shared page), TimeZoneId, ...; as much as asked for (48) */
        struct timespec rt, bt;
        clock_gettime(CLOCK_REALTIME, &rt);
        clock_gettime(CLOCK_BOOTTIME, &bt);
        uint64_t now = (uint64_t)rt.tv_sec * 10000000 + (uint64_t)rt.tv_nsec / 100 + 116444736000000000ull;
        uint64_t up = (uint64_t)bt.tv_sec * 10000000 + (uint64_t)bt.tv_nsec / 100;
        uint64_t b[6] = { now - up, now, 0, 0, 0, 0 };
        if (len > sizeof b) {
            done(c, STATUS_INFO_LENGTH_MISMATCH);
            return;
        }
        done(c, out(c, info, len, b, len, retlen));
        return;
    }
    case 0x32: {                        /* SystemRangeStartInformation */
        uint64_t v = 0xFFFF080000000000ull;
        done(c, out(c, info, len, &v, 8, retlen));
        return;
    }
    case 1: {                           /* SystemProcessorInformation */
        uint16_t b[6] = { 9 /* AMD64 */, 6, 0, 0, 0, 0 };
        uint32_t f = 0;
        uint8_t o[12];
        memcpy(o, b, 8);
        memcpy(o + 8, &f, 4);
        done(c, out(c, info, len, o, sizeof o, retlen));
        return;
    }
    }
    fprintf(stderr, "not: NtQuerySystemInformation: class %#x not implemented\n", (uint32_t)arg(c, 0));
    done(c, STATUS_INVALID_INFO_CLASS);
}

/* NtQueryInformationThread(handle, class, info, length, retlen) */
void nt_query_information_thread(struct call *c)
{
    uint64_t info = arg(c, 2), len = (uint32_t)arg(c, 3), retlen = arg(c, 4);
    uint64_t tid = (uint64_t)c->q.tid, teb = c->q.teb;
    if (arg(c, 0) != (uint64_t)-2) {
        struct handle *h = handle_get(c->q.pid, arg(c, 0), H_THREAD);
        if (!h) {
            done(c, STATUS_INVALID_HANDLE);
            return;
        }
        tid = h->x[0];
        teb = thread_teb(c->q.pid, tid);
    }
    switch ((uint32_t)arg(c, 1)) {
    case 0: {                           /* ThreadBasicInformation: ExitStatus, TebBaseAddress, ClientId, Affinity, Priority */
        uint64_t b[6] = { thread_exit_status(c->q.pid, tid), teb, NT_ID(c->q.pid), NT_ID(tid), 0xFF, 8 };
        done(c, out(c, info, len, b, 0x30, retlen));
        return;
    }
    case 12: {                          /* ThreadAmILastThread */
        uint32_t v = thread_count(c->q.pid) <= 1;
        done(c, out(c, info, len, &v, 4, retlen));
        return;
    }
    }
    fprintf(stderr, "not: NtQueryInformationThread: class %#x not implemented\n", (uint32_t)arg(c, 1));
    done(c, STATUS_INVALID_INFO_CLASS);
}

void nt_set_information_thread(struct call *c)
{
    if (verbose)
        fprintf(stderr, "not: NtSetInformationThread: class %#llx accepted\n", (unsigned long long)arg(c, 1));
    done(c, STATUS_SUCCESS);
}

/* NtTerminateProcess(handle, status): this one (-1), or (0) all its
   threads but the caller (each ended as it stops: nt_thread.c) */
void nt_terminate_process(struct call *c)
{
    if (arg(c, 0) != (uint64_t)-1 && arg(c, 0) != 0) {
        done(c, STATUS_NOT_IMPLEMENTED);
        return;
    }
    if (arg(c, 0) == 0) {               /* all the others: ended as they stop */
        threads_end_others(c, (uint32_t)arg(c, 1));
        done(c, STATUS_SUCCESS);
        return;
    }
    process_gone(c->q.pid);
    delegate(c, 0, L_exit_group, (uint32_t)arg(c, 1), 0, 0, 0, 0, 0);     /* (no result comes back) */
}

/* NtRaiseHardError(status, nparams, unicode mask, params*, options, response*): told, answered OK */
void nt_raise_hard_error(struct call *c)
{
    fprintf(stderr, "not: %d: hard error %#x\n", c->q.pid, (uint32_t)arg(c, 0));
    uint32_t response = 6;              /* ResponseOk */
    if (arg(c, 5))
        poke(c->q.pid, arg(c, 5), &response, 4);
    done(c, STATUS_SUCCESS);
}

/* the object namespace: only names yet. NtOpenDirectoryObject(handle*, access, oa): none there
   (\KnownDlls: the loader takes system32); NtCreateDirectoryObject: a handle with its name */
void nt_open_directory_object(struct call *c)
{
    char name[512];
    struct handle *h;
    size_t n;
    if (read_oa_name(c, arg(c, 2), name, sizeof name)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    /* \BaseNamedObjects (and a session's): where kernel32 names its objects */
    n = strlen(name);
    if (n < 17 || strcasecmp(name + n - 17, "\\BaseNamedObjects")) {
        done(c, STATUS_OBJECT_NAME_NOT_FOUND);
        return;
    }
    uint64_t hv = handle_new(c->q.pid, H_DIR, &h);
    if (!hv) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    h->name = strdup("\\BaseNamedObjects");
    done(c, poke(c->q.pid, arg(c, 0), &hv, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

void nt_create_directory_object(struct call *c)
{
    char name[512];
    struct handle *h;
    if (read_oa_name(c, arg(c, 2), name, sizeof name)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    uint64_t hv = handle_new(c->q.pid, H_DIR, &h);
    if (!hv) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    h->name = strdup(name);
    done(c, poke(c->q.pid, arg(c, 0), &hv, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

/* NtQueryDebugFilterState(component, level): TRUE prints. As NT's
   defaults: errors (level 0, or mask bit 0) only; NOT_DEBUG=all: all */
void nt_query_debug_filter_state(struct call *c)
{
    static int all = -1;
    if (all < 0)
        all = getenv("NOT_DEBUG") && !strcmp(getenv("NOT_DEBUG"), "all");
    uint32_t level = (uint32_t)arg(c, 1), mask = level < 32 ? 1u << level : level;
    done(c, all || (mask & 1) ? 1 : 0);
}


/* NtQueryPerformanceCounter(counter, frequency): 100 ns ticks */
void nt_query_performance_counter(struct call *c)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now = (uint64_t)ts.tv_sec * 10000000 + (uint64_t)ts.tv_nsec / 100, freq = 10000000;
    if (poke(c->q.pid, arg(c, 0), &now, 8) || (arg(c, 1) && poke(c->q.pid, arg(c, 1), &freq, 8))) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, STATUS_SUCCESS);
}

/* NtQuerySystemTime(time*): NT time (100 ns since 1601) */
void nt_query_system_time(struct call *c)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t t = (uint64_t)ts.tv_sec * 10000000 + (uint64_t)ts.tv_nsec / 100 + 116444736000000000ull;
    done(c, poke(c->q.pid, arg(c, 0), &t, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

/* NtQueryDefaultLocale(user, lcid*), NtQueryDefaultUILanguage(langid*): en-US */
void nt_query_default_locale(struct call *c)
{
    uint32_t v = 0x409;
    done(c, poke(c->q.pid, arg(c, 1), &v, 4) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

void nt_query_default_ui_language(struct call *c)
{
    uint16_t v = 0x409;
    done(c, poke(c->q.pid, arg(c, 0), &v, 2) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

void nt_query_install_ui_language(struct call *c)
{
    nt_query_default_ui_language(c);
}

/* NtOpenSymbolicLinkObject(handle*, access, oa): the drive letters NOT
   has (C: its root, Z: Linux's /) as \??\X: or \GLOBAL??\X:, to device
   names; others are not there. NtQuerySymbolicLinkObject(handle, target*, retlen*) */
void nt_open_symbolic_link_object(struct call *c)
{
    char name[512];
    uint64_t zero = 0;
    struct handle *h;
    if (read_oa_name(c, arg(c, 2), name, sizeof name)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    size_t n = strlen(name);
    char d = n >= 2 && name[n - 1] == ':' ? (char)(name[n - 2] & ~0x20) : 0;
    int ok = (d == 'C' || d == 'Z') && ((n == 6 && !strncmp(name, "\\??\\", 4)) ||
                                        (n == 11 && !strncasecmp(name, "\\GLOBAL??\\", 10)));
    uint64_t hv = ok ? handle_new(c->q.pid, H_LINK, &h) : 0;
    if (!hv) {
        poke(c->q.pid, arg(c, 0), &zero, 8);
        done(c, ok ? STATUS_INSUFFICIENT_RESOURCES : STATUS_OBJECT_NAME_NOT_FOUND);
        return;
    }
    h->name = strdup(name);
    h->path = strdup(d == 'C' ? "\\Device\\NotRoot" : "\\Device\\NotLinuxRoot");
    done(c, poke(c->q.pid, arg(c, 0), &hv, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

void nt_query_symbolic_link_object(struct call *c)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), H_LINK);
    uint16_t us[4], w[64];
    uint64_t buf;
    if (!h) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    uint32_t len = (uint32_t)to_utf16(h->path, w, 64) * 2;
    if (peek(c->q.pid, arg(c, 1), us, 8) || peek(c->q.pid, arg(c, 1) + 8, &buf, 8)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (arg(c, 2))
        poke(c->q.pid, arg(c, 2), &len, 4);
    if (us[1] < len) {
        done(c, STATUS_BUFFER_TOO_SMALL);
        return;
    }
    us[0] = (uint16_t)len;
    if (poke(c->q.pid, buf, w, len) || poke(c->q.pid, arg(c, 1), us, 2)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, STATUS_SUCCESS);
}

/* NtOpenThreadToken(Ex): no thread impersonates (its process's token is the one) */
void nt_open_thread_token(struct call *c)
{
    done(c, 0xC000007Cu);               /* STATUS_NO_TOKEN */
}

/* NtOpenProcessToken(Ex): declined until NOT has tokens (0084): callers
   then do without one (RtlOpenCurrentUser: HKCU is \Registry\User\.DEFAULT) */
void nt_open_process_token(struct call *c)
{
    done(c, STATUS_ACCESS_DENIED);
}
