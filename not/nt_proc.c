/* NOT: processes, threads, the system (ticket 0084). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include "not.h"

/* a small /sys file's first line, its newline dropped (0: none) */
static int read_small(const char *path, char *v, size_t room)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    int ok = fgets(v, (int)room, f) != 0;
    fclose(f);
    if (ok)
        v[strcspn(v, "\n")] = 0;
    return ok;
}

static uint64_t status_kb(int pid, const char *key);
static int process_times(int pid, uint64_t b[4]);

/* NtQueryInformationProcess(handle, class, info, length, retlen) */
void nt_query_information_process(struct call *c)
{
    uint64_t info = arg(c, 2), len = (uint32_t)arg(c, 3), retlen = arg(c, 4);
    if (arg(c, 0) != (uint64_t)-1 && proc_query(c))     /* (one it made) */
        return;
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
    case 4: {                           /* ProcessTimes: KERNEL_USER_TIMES (creation, exit, kernel, user), the host's
                                           process's own as /proc tells them, its threads' together (FFmpeg's) */
        uint64_t b[4];
        if (process_times(c->q.pid, b)) {
            done(c, STATUS_INVALID_HANDLE);
            return;
        }
        done(c, out(c, info, len, b, sizeof b, retlen));
        return;
    }
    case 1: {                           /* ProcessQuotaLimits: none (the working set's Windows' defaults) */
        uint64_t q[6] = { ~0ull, ~0ull, 204800, 1413120, ~0ull, 0 };
        done(c, out(c, info, len, q, sizeof q, retlen));
        return;
    }
    case 3: {                           /* ProcessVmCounters (88; _EX 96, PrivateUsage): from Linux's numbers */
        uint64_t v[12] = { 0 };
        int pid = c->q.pid;
        v[0] = status_kb(pid, "VmPeak") * 1024, v[1] = status_kb(pid, "VmSize") * 1024;
        v[3] = status_kb(pid, "VmHWM") * 1024, v[4] = status_kb(pid, "VmRSS") * 1024;
        v[9] = v[10] = v[11] = status_kb(pid, "RssAnon") * 1024;
        uint64_t n = len >= 96 ? 96 : 88;
        done(c, out(c, info, len, v, n, retlen));
        return;
    }
    case 2: {                           /* ProcessIoCounters: reads, writes (system calls), other 0; their bytes */
        uint64_t v[6] = { 0 };
        char path[64], line[96];
        snprintf(path, sizeof path, "/proc/%d/io", c->q.pid);
        FILE *f = fopen(path, "r");
        while (f && fgets(line, sizeof line, f)) {
            unsigned long long x;
            if (sscanf(line, "syscr: %llu", &x) == 1)
                v[0] = x;
            else if (sscanf(line, "syscw: %llu", &x) == 1)
                v[1] = x;
            else if (sscanf(line, "rchar: %llu", &x) == 1)
                v[3] = x;
            else if (sscanf(line, "wchar: %llu", &x) == 1)
                v[4] = x;
        }
        if (f)
            fclose(f);
        done(c, out(c, info, len, v, sizeof v, retlen));
        return;
    }
    case 7:                             /* ProcessDebugPort: none */
        v64 = 0;
        done(c, out(c, info, len, &v64, 8, retlen));
        return;
    case 0x1A: {                        /* ProcessWow64Information: its PEB32 for a WoW64 process (0200), else 0. The
                                           caller's TEB's WowTebOffset (0x180C) leads to its TEB32, whose
                                           ProcessEnvironmentBlock (0x30) is the PEB32 peload made */
        int32_t off = 0;
        uint32_t peb32 = 0;
        if (c->q.teb && !peek(c->q.pid, c->q.teb + 0x180C, &off, 4) && off)
            peek(c->q.pid, c->q.teb + (int64_t)off + 0x30, &peb32, 4);
        v64 = peb32;
        done(c, out(c, info, len, &v64, 8, retlen));
        return;
    }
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

/* NtOpenProcess(HANDLE *, access, OBJECT_ATTRIBUTES *, CLIENT_ID *): the caller's own process (a real handle), or
   one NOT started and still knows (running, or a handle to it held); others: access denied */
void nt_open_process(struct call *c)
{
    uint64_t cid[2] = { 0, 0 };
    if (!arg(c, 0) || !arg(c, 3) || peek(c->q.pid, arg(c, 3), cid, sizeof cid)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (cid[0] == NT_ID(c->q.pid)) {    /* (itself: a real handle, not the pseudo-handle -1, which means the
                                           holder's own process: Crashpad hands it to its handler process) */
        uint64_t h = proc_self_handle(c->q.pid, (uint32_t)arg(c, 1), 0);
        if (!h) {
            done(c, STATUS_INSUFFICIENT_RESOURCES);
            return;
        }
        done(c, poke(c->q.pid, arg(c, 0), &h, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
        return;
    }
    uint64_t h = proc_open_handle(c->q.pid, cid[0], (uint32_t)arg(c, 1));
    if (h) {                            /* (one NOT started: its record's handle) */
        done(c, poke(c->q.pid, arg(c, 0), &h, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
        return;
    }
    static int said;
    if (!said++)
        fprintf(stderr, "not: NtOpenProcess: another process (%#llx): not one NOT started, access denied\n",
                (unsigned long long)cid[0]);
    done(c, STATUS_ACCESS_DENIED);
}

/* job objects (0195: libuv puts the children it starts in one, KILL_ON_JOB_CLOSE, and ends without it): a handle of
   its own (H_JOB, x[0] its record, shared by its handles; waitable: never signalled, as a job whose processes have
   not all ended). Its processes (those NOT made) are kept, and KILL_ON_JOB_CLOSE (0x2000, of the basic or extended
   limits) kept: the last handle's close (its process's end too) ends them. Other limits: taken, not enforced */
#define NJOBPROC 64
struct job { int refs; uint32_t flags; int n; int pids[NJOBPROC]; };

void job_handle_dup(struct handle *h)
{
    struct job *j = (struct job *)(uintptr_t)h->x[0];
    if (j)
        j->refs++;
}

void job_handle_close(struct handle *h)
{
    struct job *j = (struct job *)(uintptr_t)h->x[0];
    h->x[0] = 0;
    if (!j || --j->refs > 0)
        return;
    if (j->flags & 0x2000)              /* JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE: its processes end, exit code 0 */
        for (int i = 0; i < j->n; i++)
            proc_kill_pid(j->pids[i], 0);
    free(j);
}

void nt_create_job_object(struct call *c)
{
    struct handle *h;
    struct job *j = calloc(1, sizeof *j);
    uint64_t hv = j ? handle_new(c->q.pid, H_JOB, &h) : 0;
    if (!hv) {
        free(j);
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    j->refs = 1;
    h->x[0] = (uint64_t)(uintptr_t)j;
    h->o = event_obj_new(0, 1);
    h->access = (uint32_t)arg(c, 1);
    done(c, poke(c->q.pid, arg(c, 0), &hv, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

/* NtSetInformationJobObject(job, class, info, len): the basic (2) or extended (9) limits' LimitFlags (at 16)
   kept; the rest taken (see above) */
void nt_set_information_job_object(struct call *c)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), H_JOB);
    struct job *j = h ? (struct job *)(uintptr_t)h->x[0] : 0;
    if (!j) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if ((arg(c, 1) == 2 || arg(c, 1) == 9) && (uint32_t)arg(c, 3) >= 20 &&
        peek(c->q.pid, arg(c, 2) + 16, &j->flags, 4)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (verbose)
        fprintf(stderr, "not: NtSetInformationJobObject: class %llu taken, not enforced\n", (unsigned long long)arg(c, 1));
    done(c, STATUS_SUCCESS);
}

/* NtQueryInformationJobObject(job, class, info, len, retlen*): basic accounting (1: its processes' counts), the
   basic (2) and extended (9) limits (their LimitFlags as set); other classes refused (Firefox's sandbox asks, 0232) */
void nt_query_information_job_object(struct call *c)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), H_JOB);
    struct job *j = h ? (struct job *)(uintptr_t)h->x[0] : 0;
    uint8_t b[144];
    uint32_t n, cls = (uint32_t)arg(c, 1);
    if (!j) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    memset(b, 0, sizeof b);
    if (cls == 1) {
        uint32_t k = (uint32_t)j->n;
        n = 48;
        memcpy(b + 36, &k, 4), memcpy(b + 40, &k, 4);   /* (TotalProcesses, ActiveProcesses: those kept) */
    } else if (cls == 2 || cls == 9) {
        n = cls == 2 ? 64 : 144;
        memcpy(b + 16, &j->flags, 4);
    } else {
        done(c, 0xC0000003u);           /* STATUS_INVALID_INFO_CLASS */
        return;
    }
    if (arg(c, 4) && poke(c->q.pid, arg(c, 4), &n, 4)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if ((uint32_t)arg(c, 3) < n) {
        done(c, 0xC0000004u);           /* STATUS_INFO_LENGTH_MISMATCH */
        return;
    }
    done(c, poke(c->q.pid, arg(c, 2), b, n) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

/* NtAssignProcessToJobObject(job, process): a process NOT made kept in it (others, the caller itself: taken) */
void nt_assign_process_to_job_object(struct call *c)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), H_JOB);
    struct job *j = h ? (struct job *)(uintptr_t)h->x[0] : 0;
    if (!j) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    int lp = proc_pid_of(c->q.pid, arg(c, 1));
    if (lp && j->n < NJOBPROC)
        j->pids[j->n++] = lp;
    done(c, STATUS_SUCCESS);
}

/* NtIsProcessInJob(process, job): no jobs here */
void nt_is_process_in_job(struct call *c)
{
    done(c, 0x00000123u);               /* STATUS_PROCESS_NOT_IN_JOB */
}

/* NtSetInformationProcess(handle, class, info, length): ProcessTlsInformation done; the others taken note of */
void nt_set_information_process(struct call *c)
{
    if (arg(c, 1) == 35) {              /* ProcessTlsInformation: this process's threads' TLS vectors (0022) */
        uint64_t h = arg(c, 0);
        const char *e = getenv("NOT_TLS_INFO");     /* (=0: refused, as a kernel without it: ntdll's fallback tried) */
        if (e && !strcmp(e, "0")) {
            done(c, STATUS_INVALID_INFO_CLASS);
            return;
        }
        done(c, h == (uint64_t)-1 ? threads_tls_replace(c->q.pid, arg(c, 2), (uint32_t)arg(c, 3)) : 0xC00000BBu);
        return;
    }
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

/* ---- the system's numbers, from Linux's /proc ---- */

#define TICK100NS (10000000ull / (uint64_t)sysconf(_SC_CLK_TCK))     /* (a clock tick in 100 ns) */

static uint64_t meminfo(const char *key)        /* its value in kB (0: none) */
{
    FILE *f = fopen("/proc/meminfo", "r");
    char line[128];
    uint64_t v = 0;
    size_t n = strlen(key);
    while (f && fgets(line, sizeof line, f))
        if (!strncmp(line, key, n) && line[n] == ':') {
            v = strtoull(line + n + 1, 0, 10);
            break;
        }
    if (f)
        fclose(f);
    return v;
}

/* /proc/stat's cpu line (cpu -1: all of them): user, nice, system, idle, iowait, irq, softirq; 0: none */
static int cpu_ticks(int cpu, uint64_t t[7])
{
    FILE *f = fopen("/proc/stat", "r");
    char line[256], want[16];
    int ok = 0;
    if (cpu < 0)
        snprintf(want, sizeof want, "cpu ");
    else
        snprintf(want, sizeof want, "cpu%d ", cpu);
    while (f && fgets(line, sizeof line, f))
        if (!strncmp(line, want, strlen(want))) {
            memset(t, 0, 7 * sizeof *t);
            sscanf(line + strlen(want), "%lu %lu %lu %lu %lu %lu %lu", &t[0], &t[1], &t[2], &t[3], &t[4], &t[5], &t[6]);
            ok = 1;
            break;
        }
    if (f)
        fclose(f);
    return ok;
}

static uint64_t boot_nt(void)                   /* the boot's NT time */
{
    struct timespec rt, bt;
    clock_gettime(CLOCK_REALTIME, &rt);
    clock_gettime(CLOCK_BOOTTIME, &bt);
    return ((uint64_t)rt.tv_sec - (uint64_t)bt.tv_sec) * 10000000 + 116444736000000000ull;
}

/* /proc/PID[/task/TID]/stat's numbers after the name: state, ppid, utime, stime, num_threads, starttime, vsize, rss */
struct pstat { char state; int ppid; uint64_t utime, stime, start, vsize, rss; int threads; };

static int pstat_read(const char *path, struct pstat *p)
{
    char b[1024];
    FILE *f = fopen(path, "r");
    size_t n = f ? fread(b, 1, sizeof b - 1, f) : 0;
    if (f)
        fclose(f);
    b[n] = 0;
    char *e = strrchr(b, ')');
    if (!e)
        return -1;
    unsigned long long v[24] = { 0 };
    char st = '?';
    /* after ") ": state(3) ppid(4) pgrp session tty tpgid flags minflt cminflt majflt cmajflt utime(14) stime(15)
       cutime cstime priority nice num_threads(20) itrealvalue starttime(22) vsize(23) rss(24) */
    if (sscanf(e + 2, "%c %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
               &st, &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &v[11], &v[12], &v[13], &v[14], &v[15], &v[16],
               &v[17], &v[18], &v[19], &v[20], &v[21], &v[22], &v[23], &v[0]) < 22)
        return -1;
    p->state = st, p->ppid = (int)v[4], p->utime = v[14], p->stime = v[15], p->threads = (int)v[20];
    p->start = v[22], p->vsize = v[23], p->rss = v[0];
    return 0;
}

static int process_times(int pid, uint64_t b[4])      /* (ProcessTimes: creation, exit, kernel, user) */
{
    char path[64];
    struct pstat ps = { 0 };
    snprintf(path, sizeof path, "/proc/%d/stat", pid);
    if (pstat_read(path, &ps))
        return -1;
    b[0] = boot_nt() + ps.start * TICK100NS, b[1] = 0, b[2] = ps.stime * TICK100NS, b[3] = ps.utime * TICK100NS;
    return 0;
}

static uint64_t status_kb(int pid, const char *key)    /* /proc/PID/status's value in kB */
{
    char path[64], line[128];
    snprintf(path, sizeof path, "/proc/%d/status", pid);
    FILE *f = fopen(path, "r");
    uint64_t v = 0;
    size_t n = strlen(key);
    while (f && fgets(line, sizeof line, f))
        if (!strncmp(line, key, n) && line[n] == ':') {
            v = strtoull(line + n + 1, 0, 10);
            break;
        }
    if (f)
        fclose(f);
    return v;
}

/* a process's image name: its command line's first word ending in .exe (its file name), else its comm */
static int image_name(int pid, char *out, size_t n)
{
    char path[64], b[4096];
    snprintf(path, sizeof path, "/proc/%d/cmdline", pid);
    FILE *f = fopen(path, "r");
    size_t len = f ? fread(b, 1, sizeof b - 1, f) : 0;
    if (f)
        fclose(f);
    b[len] = 0;
    for (size_t at = 0; at < len; at += strlen(b + at) + 1) {
        size_t l = strlen(b + at);
        if (l > 4 && !strcasecmp(b + at + l - 4, ".exe")) {
            const char *s = b + at, *base = s;
            for (; *s; s++)
                if (*s == '/' || *s == '\\')
                    base = s + 1;
            snprintf(out, n, "%s", base);
            return 0;
        }
    }
    snprintf(path, sizeof path, "/proc/%d/comm", pid);
    f = fopen(path, "r");
    len = f && fgets(out, (int)n, f) ? strlen(out) : 0;
    if (f)
        fclose(f);
    if (len && out[len - 1] == '\n')
        out[--len] = 0;
    return len ? 0 : -1;
}

/* SystemProcessInformation: SYSTEM_PROCESS_INFORMATION (x64 0x100) each, its threads' SYSTEM_THREAD_INFORMATION (0x50
   each) after it, then its image name; NOT's processes (the Windows programs it serves) */
static void sys_processes(struct call *c, uint64_t info, uint64_t len, uint64_t retlen)
{
    int pids[64], np = client_pids(pids, 64);
    size_t cap = 0x10000, used = 0;
    uint8_t *b = calloc(1, cap);
    uint64_t boot = boot_nt(), tick = TICK100NS, page = (uint64_t)sysconf(_SC_PAGESIZE);
    size_t last = (size_t)-1;
    for (int i = 0; b && i < np; i++) {
        char path[64];
        struct pstat ps;
        snprintf(path, sizeof path, "/proc/%d/stat", pids[i]);
        if (pstat_read(path, &ps))
            continue;
        char name[256];
        if (image_name(pids[i], name, sizeof name))
            name[0] = 0;
        int tids[256], nt = 0;
        snprintf(path, sizeof path, "/proc/%d/task", pids[i]);
        DIR *d = opendir(path);
        for (struct dirent *e; d && nt < 256 && (e = readdir(d));)
            if (e->d_name[0] >= '0' && e->d_name[0] <= '9')
                tids[nt++] = atoi(e->d_name);
        if (d)
            closedir(d);
        size_t nl = strlen(name), size = 0x100 + 0x50 * (size_t)nt + ((2 * nl + 2 + 7) & ~(size_t)7);
        if (used + size > cap) {
            uint8_t *nb = realloc(b, cap * 2 + size);
            if (!nb)
                break;
            memset(nb + cap, 0, cap + size);
            b = nb, cap = cap * 2 + size;
        }
        uint8_t *p = b + used;
        if (last != (size_t)-1)
            *(uint32_t *)(b + last) = (uint32_t)(used - last);
        last = used;
        *(uint32_t *)(p + 0x04) = (uint32_t)nt;
        *(uint64_t *)(p + 0x20) = boot + ps.start * tick;
        *(uint64_t *)(p + 0x28) = ps.utime * tick;
        *(uint64_t *)(p + 0x30) = ps.stime * tick;
        uint64_t sname = 0x100 + 0x50 * (uint64_t)nt;
        *(uint16_t *)(p + 0x38) = (uint16_t)(2 * nl);
        *(uint16_t *)(p + 0x3A) = (uint16_t)(2 * nl + 2);
        *(uint64_t *)(p + 0x40) = nl ? info + used + sname : 0;
        *(int32_t *)(p + 0x48) = 8;                     /* BasePriority: normal */
        *(uint64_t *)(p + 0x50) = NT_ID(pids[i]);
        *(uint64_t *)(p + 0x58) = NT_ID(ps.ppid);
        *(uint32_t *)(p + 0x60) = (uint32_t)client_handles(pids[i]);
        *(uint64_t *)(p + 0x70) = status_kb(pids[i], "VmPeak") * 1024;
        *(uint64_t *)(p + 0x78) = ps.vsize;
        *(uint64_t *)(p + 0x88) = status_kb(pids[i], "VmHWM") * 1024;
        *(uint64_t *)(p + 0x90) = ps.rss * page;
        *(uint64_t *)(p + 0xB8) = status_kb(pids[i], "RssAnon") * 1024;      /* PagefileUsage: its private memory */
        *(uint64_t *)(p + 0xC0) = *(uint64_t *)(p + 0xB8);
        *(uint64_t *)(p + 0xC8) = *(uint64_t *)(p + 0xB8);
        for (int k = 0; k < nt; k++) {
            uint8_t *t = p + 0x100 + 0x50 * k;
            struct pstat ts = { 0 };
            snprintf(path, sizeof path, "/proc/%d/task/%d/stat", pids[i], tids[k]);
            pstat_read(path, &ts);
            *(uint64_t *)(t + 0x00) = ts.stime * tick;
            *(uint64_t *)(t + 0x08) = ts.utime * tick;
            *(uint64_t *)(t + 0x10) = boot + ts.start * tick;
            *(uint64_t *)(t + 0x28) = NT_ID(pids[i]);
            *(uint64_t *)(t + 0x30) = NT_ID(tids[k]);
            *(int32_t *)(t + 0x38) = 8, *(int32_t *)(t + 0x3C) = 8;
            *(uint32_t *)(t + 0x44) = ts.state == 'R' ? 2 /* Running */ : 5 /* Waiting */;
            *(uint32_t *)(t + 0x48) = 6;                /* WaitReason: UserRequest */
        }
        for (size_t k = 0; k < nl; k++)
            *(uint16_t *)(p + sname + 2 * k) = (uint8_t)name[k];
        used += size;
    }
    if (!b) {
        done(c, STATUS_NO_MEMORY);
        return;
    }
    done(c, out(c, info, len, b, used, retlen));
    free(b);
}

/* NtQuerySystemInformation(class, info, length, retlen) */
/* SMBIOS as Windows' RawSMBIOSData (Used20CallingMethod, major, minor, DMI revision, length, the structures): the
   firmware's table (/sys/firmware/dmi/tables, root's), else one made of what /sys/class/dmi/id tells anyone
   (BIOS, system, board: their strings; no serials). The length, 0 none; *out malloc'd */
static size_t dmi_id(const char *name, char *v, size_t room)
{
    char p[64];
    snprintf(p, sizeof p, "/sys/class/dmi/id/%s", name);
    FILE *f = fopen(p, "r");
    v[0] = 0;
    if (f) {
        if (!fgets(v, (int)room, f))
            v[0] = 0;
        fclose(f);
    }
    size_t l = strlen(v);
    while (l && (v[l - 1] == '\n' || v[l - 1] == ' '))
        v[--l] = 0;
    return l;
}

static uint32_t raw_smbios(uint8_t **out)
{
    uint8_t ep[32];
    *out = 0;
    FILE *e = fopen("/sys/firmware/dmi/tables/smbios_entry_point", "rb"), *t = fopen("/sys/firmware/dmi/tables/DMI", "rb");
    size_t en = e ? fread(ep, 1, sizeof ep, e) : 0;
    if (e && t && en >= 24) {
        uint8_t *b = malloc(8 + 65536);
        size_t tn = b ? fread(b + 8, 1, 65536, t) : 0;
        int v3 = !memcmp(ep, "_SM3_", 5);
        if (b && tn) {
            b[0] = 0, b[1] = ep[v3 ? 7 : 6], b[2] = ep[v3 ? 8 : 7], b[3] = v3 ? ep[9] : 0;
            uint32_t l = (uint32_t)tn;
            memcpy(b + 4, &l, 4);
            fclose(e), fclose(t);
            *out = b;
            return l + 8;
        }
        free(b);
    }
    if (e) fclose(e);
    if (t) fclose(t);
    /* (made: type 0 BIOS, 1 system, 2 board, 127 the end; as SMBIOS 2.4 has them) */
    static const struct { int type, len; const char *s[3]; } st[] = {
        { 0, 0x12, { "bios_vendor", "bios_version", "bios_date" } },
        { 1, 0x08, { "sys_vendor", "product_name", "product_version" } },
        { 2, 0x08, { "board_vendor", "board_name", "board_version" } } };
    uint8_t *b = calloc(1, 8 + 3 * (0x12 + 3 * 130 + 1) + 6);
    char v[3][128];
    size_t at = 8;
    int any = 0;
    if (!b)
        return 0;
    for (int i = 0; i < 3; i++) {
        size_t l[3];
        for (int k = 0; k < 3; k++)
            any |= (l[k] = dmi_id(st[i].s[k], v[k], sizeof v[k])) != 0;
        uint8_t *h = b + at;
        h[0] = (uint8_t)st[i].type, h[1] = (uint8_t)st[i].len, h[2] = (uint8_t)i, h[3] = 0;
        int n = 0;
        uint8_t num[3] = { 0, 0, 0 };
        size_t sa = at + (size_t)st[i].len;
        for (int k = 0; k < 3; k++)
            if (l[k]) {
                num[k] = (uint8_t)++n;
                memcpy(b + sa, v[k], l[k] + 1);
                sa += l[k] + 1;
            }
        if (st[i].type == 0) {          /* vendor 4, version 5, start segment 6, date 8, ROM size 9, characteristics */
            h[4] = num[0], h[5] = num[1], h[6] = 0x00, h[7] = 0xE8, h[8] = num[2], h[9] = 0;
            h[10] = 0x08;               /* (characteristics: "not supported", none told) */
        } else
            h[4] = num[0], h[5] = num[1], h[6] = num[2];
        if (!n)
            b[sa++] = 0;                /* (no strings: the double 0 still) */
        b[sa++] = 0;
        at = sa;
    }
    uint8_t end[6] = { 127, 4, 0xFF, 0xFF, 0, 0 };
    memcpy(b + at, end, 6);
    at += 6;
    if (!any) {
        free(b);
        return 0;
    }
    b[0] = 0, b[1] = 2, b[2] = 4, b[3] = 0;
    uint32_t l = (uint32_t)(at - 8);
    memcpy(b + 4, &l, 4);
    *out = b;
    return (uint32_t)at;
}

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
    case 0x3E: {                        /* SystemEmulationBasicInformation: as a 32-bit process sees it (0200, Wine's
                                           wow64 asks): user space up to 0x7FFEFFFF, 32 processors at most */
        uint8_t b[0x40];
        sys_basic_info(b);
        uint64_t hi = 0x7FFEFFFF, aff;
        memcpy(b + 0x28, &hi, 8);
        memcpy(&aff, b + 0x30, 8);
        aff &= 0xFFFFFFFFull;
        memcpy(b + 0x30, &aff, 8);
        done(c, out(c, info, len, b, sizeof b, retlen));
        return;
    }
    case 0x2c: {                        /* SystemCurrentTimeZoneInformation (RTL_TIME_ZONE_INFORMATION, 172): the
                                           host's zone (nt_tz.c, 0117) */
        uint8_t z[172];
        tz_rtl(z);
        if (len < sizeof z) {
            done(c, STATUS_INFO_LENGTH_MISMATCH);
            return;
        }
        done(c, out(c, info, len, z, sizeof z, retlen));
        return;
    }
    case 3: {                           /* SystemTimeOfDayInformation: BootTime, CurrentTime, TimeZoneBias and
                                           TimeZoneId (the host's zone, as the shared page), ...; as much as asked for (48) */
        struct timespec rt, bt;
        clock_gettime(CLOCK_REALTIME, &rt);
        clock_gettime(CLOCK_BOOTTIME, &bt);
        uint64_t now = (uint64_t)rt.tv_sec * 10000000 + (uint64_t)rt.tv_nsec / 100 + 116444736000000000ull;
        uint64_t up = (uint64_t)bt.tv_sec * 10000000 + (uint64_t)bt.tv_nsec / 100;
        int64_t bias;
        uint32_t id;
        tz_now(&bias, &id);
        uint64_t b[6] = { now - up, now, (uint64_t)bias, id, 0, 0 };
        if (len > sizeof b) {
            done(c, STATUS_INFO_LENGTH_MISMATCH);
            return;
        }
        done(c, out(c, info, len, b, len, retlen));
        return;
    }
    case 2: {                           /* SystemPerformanceInformation (0x138: up to SystemCalls): the idle time,
                                           the memory's pages (available, committed, the commit limit) */
        if (len < 0x138 || len > 0x200) {
            done(c, STATUS_INFO_LENGTH_MISMATCH);
            return;
        }
        uint8_t b[0x200] = { 0 };
        uint64_t t[7] = { 0 };
        cpu_ticks(-1, t);
        *(uint64_t *)b = (t[3] + t[4]) * TICK100NS;
        uint64_t pg = (uint64_t)sysconf(_SC_PAGESIZE) / 1024;
        *(uint32_t *)(b + 0x2C) = (uint32_t)(meminfo("MemAvailable") / pg);
        *(uint32_t *)(b + 0x30) = (uint32_t)(meminfo("Committed_AS") / pg);
        *(uint32_t *)(b + 0x34) = (uint32_t)((meminfo("MemTotal") + meminfo("SwapTotal")) / pg);
        *(uint32_t *)(b + 0x38) = *(uint32_t *)(b + 0x30);
        done(c, out(c, info, len, b, len, retlen));
        return;
    }
    case 8: {                           /* SystemProcessorPerformanceInformation: each CPU's idle, kernel (idle in
                                           it, as NT), user, DPC, interrupt times, as many CPUs as fit */
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        uint64_t n = len / 48 < (uint64_t)ncpu ? len / 48 : (uint64_t)ncpu;
        if (!n) {
            done(c, STATUS_INFO_LENGTH_MISMATCH);
            return;
        }
        uint8_t *b = calloc(n, 48);
        for (uint64_t i = 0; b && i < n; i++) {
            uint64_t t[7] = { 0 }, k = TICK100NS;
            cpu_ticks((int)i, t);
            uint64_t *o = (uint64_t *)(b + 48 * i);
            o[0] = (t[3] + t[4]) * k;
            o[1] = (t[2] + t[3] + t[4]) * k;
            o[2] = (t[0] + t[1]) * k;
            o[3] = t[6] * k;
            o[4] = t[5] * k;
        }
        done(c, b ? out(c, info, len, b, 48 * n, retlen) : STATUS_NO_MEMORY);
        free(b);
        return;
    }
    case 0x10: {                        /* SystemHandleInformation: NumberOfHandles (their entries not given: as
                                           too small a buffer is told) */
        int pids[64], np = client_pids(pids, 64);
        uint32_t nh = 0;
        for (int i = 0; i < np; i++)
            nh += (uint32_t)client_handles(pids[i]);
        uint32_t need = 8 + 24 * nh;
        if (len >= 4 && poke(c->q.pid, info, &nh, 4)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
        if (retlen)
            poke(c->q.pid, retlen, &need, 4);
        done(c, STATUS_INFO_LENGTH_MISMATCH);
        return;
    }
    case 0x15: {                        /* SystemFileCacheInformation: the page cache's size */
        uint64_t b[8] = { 0 };
        b[0] = b[1] = meminfo("Cached") * 1024;
        b[5] = b[6] = b[0] / (uint64_t)sysconf(_SC_PAGESIZE);
        done(c, len < sizeof b ? STATUS_INFO_LENGTH_MISMATCH : out(c, info, len, b, sizeof b, retlen));
        return;
    }
    case 5:                             /* SystemProcessInformation */
        sys_processes(c, info, len, retlen);
        return;
    case 76: {                          /* SystemFirmwareTableInformation: { provider, action (0 enumerate, 1 get),
                                           table id, its length, then the table }; 'RSMB' (SMBIOS) only */
        uint32_t h[4];
        if (len < 16 || peek(c->q.pid, info, h, 16)) {
            done(c, len < 16 ? STATUS_INFO_LENGTH_MISMATCH : STATUS_ACCESS_VIOLATION);
            return;
        }
        if (h[0] != 0x52534D42u /* 'RSMB' */ || h[1] > 1) {
            done(c, STATUS_NOT_IMPLEMENTED);
            return;
        }
        uint8_t *tab = 0;
        uint32_t n = 0;
        uint32_t zero = 0;
        if (h[1] == 0)                  /* (enumerate: its one table, id 0) */
            n = 4, tab = malloc(4), tab && memcpy(tab, &zero, 4);
        else
            n = raw_smbios(&tab);
        if (!n || !tab) {
            free(tab);
            done(c, 0xC0000034u);       /* STATUS_OBJECT_NAME_NOT_FOUND: (no SMBIOS) */
            return;
        }
        h[3] = n;
        uint32_t total = 16 + n, st = STATUS_SUCCESS;
        if (poke(c->q.pid, info, h, 16))
            st = STATUS_ACCESS_VIOLATION;
        else if (len < total)
            st = 0xC0000023u;           /* STATUS_BUFFER_TOO_SMALL: (the length it needs told) */
        else if (poke(c->q.pid, info + 16, tab, n))
            st = STATUS_ACCESS_VIOLATION;
        if (retlen)
            poke(c->q.pid, retlen, &total, 4);
        free(tab);
        done(c, st);
        return;
    }
    case 0x32: {                        /* SystemRangeStartInformation */
        uint64_t v = 0xFFFF080000000000ull;
        done(c, out(c, info, len, &v, 8, retlen));
        return;
    }
    case 0x49: {                        /* SystemLogicalProcessorInformation (GetLogicalProcessorInformation; Inno
                                           Setup's .tmp asks): 32-byte entries { mask, relationship, 16 bytes }: a
                                           core per CPU, one package, one NUMA node, and the caches /sys tells */
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        if (ncpu < 1)
            ncpu = 1;
        if (ncpu > 64)
            ncpu = 64;
        uint64_t all = ncpu == 64 ? ~0ull : (1ull << ncpu) - 1, n = 0;
        uint8_t b[32 * 96];
        memset(b, 0, sizeof b);
#define SLPI(mask, rel) (memcpy(b + 32 * n, &(uint64_t){ mask }, 8), memcpy(b + 32 * n + 8, &(uint32_t){ rel }, 4), b + 32 * n++ + 16)
        for (long i = 0; i < ncpu; i++)
            SLPI(1ull << i, 0);          /* RelationProcessorCore, Flags 0 (no SMT told) */
        SLPI(all, 3);                   /* RelationProcessorPackage */
        SLPI(all, 1);                   /* RelationNumaNode, node 0 */
        for (int x = 0; x < 8 && n < 96; x++) {     /* caches: cpu0's, shared by all as /sys says, else each its own */
            char pth[96], v[64];
            unsigned lvl = 0, kb = 0, line = 64, ways = 0;
            char type[16] = "";
            uint64_t shared = 0;
#define RD(name) (snprintf(pth, sizeof pth, "/sys/devices/system/cpu/cpu0/cache/index%d/" name, x), read_small(pth, v, sizeof v))
            if (!RD("level"))
                break;
            lvl = (unsigned)atoi(v);
            if (RD("size"))
                kb = (unsigned)atoi(v);
            if (RD("coherency_line_size"))
                line = (unsigned)atoi(v);
            if (RD("ways_of_associativity"))
                ways = (unsigned)atoi(v);
            if (RD("type"))
                snprintf(type, sizeof type, "%.15s", v);
            if (RD("shared_cpu_list")) {
                for (char *q = v; *q;) {
                    long lo = strtol(q, &q, 10), hi = lo;
                    if (*q == '-')
                        hi = strtol(q + 1, &q, 10);
                    for (long k = lo; k <= hi && k < 64; k++)
                        shared |= 1ull << k;
                    if (*q != ',')
                        break;
                    q++;
                }
            }
#undef RD
            if (!lvl || !kb)
                continue;
            uint32_t t = !strncmp(type, "Instruction", 11) ? 1 : !strncmp(type, "Data", 4) ? 2 : 0;   /* Cache{Unified,Instruction,Data} */
            int each = !shared || shared == 1;
            for (long i = 0; i < (each ? ncpu : 1) && n < 96; i++) {
                uint8_t *d = SLPI(each ? 1ull << i : (shared & all), 2);   /* RelationCache: Level, Associativity, LineSize, Size, Type */
                d[0] = (uint8_t)lvl;
                d[1] = (uint8_t)ways;
                memcpy(d + 2, &(uint16_t){ (uint16_t)line }, 2);
                memcpy(d + 4, &(uint32_t){ kb * 1024 }, 4);
                memcpy(d + 8, &t, 4);
            }
        }
#undef SLPI
        done(c, out(c, info, len, b, 32 * n, retlen));
        return;
    }
    case 0x1C: {                        /* SystemTimeAdjustmentInformation (GetSystemTimeAdjustment): no adjustment
                                           (Enable: TRUE, the clock disciplined by the host), the 15.625 ms tick */
        uint32_t b[3] = { 156250, 156250, 1 };
        done(c, out(c, info, len, b, sizeof b, retlen));
        return;
    }
    case 0x37: {                        /* SystemNumaProcessorMap: one node (HighestNodeNumber 0), every processor in
                                           it (GetNumaHighestNodeNumber, GetNumaNodeProcessorMask: Git's) */
        uint8_t b[8 + 8 * 64] = { 0 };
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        uint64_t m = ncpu >= 64 ? ~0ull : (1ull << ncpu) - 1;
        memcpy(b + 8, &m, 8);
        done(c, out(c, info, len, b, len < sizeof b && len >= 16 ? len : sizeof b, retlen));
        return;
    }
    case 0x40: {                        /* SystemExtendedHandleInformation: no handles listed (NumberOfHandles 0: NOT
                                           keeps no system-wide handle table; programs look in it for who holds a file) */
        uint64_t b[2] = { 0, 0 };
        done(c, out(c, info, len, b, sizeof b, retlen));
        return;
    }
    case 1: case 0x3F: {                /* SystemProcessorInformation; SystemEmulationProcessorInformation (a 32-bit
                                           kernel32's GetSystemInfo, 0200: Inno Setup's .tmp ended 1 without it): i386 */
        uint16_t b[6] = { (uint32_t)arg(c, 0) == 0x3F ? 0 /* INTEL */ : 9 /* AMD64 */, 6, 0, 0, 0, 0 };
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
static int wow_ctx(struct call *c, int set);

void nt_query_information_thread(struct call *c)
{
    uint64_t info = arg(c, 2), len = (uint32_t)arg(c, 3), retlen = arg(c, 4);
    uint64_t tid = (uint64_t)c->q.tid, teb = c->q.teb;
    int tpid = c->q.pid;
    if (arg(c, 1) == 0x1D) {            /* ThreadWow64Context: the caller's own */
        uint32_t st = wow_ctx(c, 0);
        if (!st && retlen)
            poke(c->q.pid, retlen, &(uint32_t){ 0x2CC }, 4);
        done(c, st);
        return;
    }
    if (proc_query_thread(c))           /* (another process's main thread) */
        return;
    if (arg(c, 0) != (uint64_t)-2) {
        struct handle *h = handle_get(c->q.pid, arg(c, 0), H_THREAD);
        if (!h) {
            done(c, STATUS_INVALID_HANDLE);
            return;
        }
        tid = h->x[0];
        tpid = h->x[3] ? (int)h->x[3] : c->q.pid;
        teb = thread_teb(tpid, tid);
    }
    switch ((uint32_t)arg(c, 1)) {
    case 0: {                           /* ThreadBasicInformation: ExitStatus, TebBaseAddress, ClientId, Affinity, Priority */
        uint64_t b[6] = { thread_exit_status(tpid, tid), teb, NT_ID(tpid), NT_ID(tid), 0xFF, 8 };
        done(c, out(c, info, len, b, 0x30, retlen));
        return;
    }
    case 16: {                          /* ThreadIsIoPending: none (NOT's operations answer the call, not the thread) */
        uint32_t v = 0;
        done(c, out(c, info, len, &v, 4, retlen));
        return;
    }
    case 1: {                           /* ThreadTimes: KERNEL_USER_TIMES (creation, exit, kernel, user), the host's
                                           thread's own as /proc tells them */
        char path[64];
        struct pstat ts = { 0 };
        snprintf(path, sizeof path, "/proc/%d/task/%d/stat", tpid, (int)tid);
        if (pstat_read(path, &ts)) {
            done(c, STATUS_INVALID_HANDLE);
            return;
        }
        uint64_t b[4] = { boot_nt() + ts.start * TICK100NS, 0, ts.stime * TICK100NS, ts.utime * TICK100NS };
        done(c, out(c, info, len, b, sizeof b, retlen));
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

/* ThreadWow64Context (0x1D): the thread's i386 CONTEXT, in its CPU area (TlsSlots[WOW64_TLS_CPURESERVED] + 4) as
   wow64cpu keeps it; the parts ContextFlags names. The calling thread's only (Wine's wow64: NtContinue, the
   32-bit NtSetContextThread / NtGetContextThread on itself) */
static int wow_ctx(struct call *c, int set)
{
    static const struct { uint32_t flag, at, end; } parts[] = {
        { 0x01, 0xB4, 0xCC }, { 0x02, 0x9C, 0xB4 }, { 0x04, 0x8C, 0x9C }, { 0x08, 0x1C, 0x8C }, { 0x10, 0x04, 0x1C },
        { 0x20, 0xCC, 0x2CC },
    };
    uint64_t h = arg(c, 0), info = arg(c, 2), cpu = 0;
    uint32_t len = (uint32_t)arg(c, 3), fl = 0;
    uint16_t machine = 0;
    uint8_t mine[0x2CC], theirs[0x2CC];
    if (h != (uint64_t)-2 || len < 0x2CC)
        return STATUS_INVALID_PARAMETER;
    if (peek(c->q.pid, c->q.teb + 0x1488, &cpu, 8) || !cpu || peek(c->q.pid, cpu + 2, &machine, 2) || machine != 0x14C)
        return STATUS_INVALID_PARAMETER;
    if (peek(c->q.pid, cpu + 4, mine, sizeof mine) || peek(c->q.pid, info, theirs, sizeof theirs))
        return STATUS_ACCESS_VIOLATION;
    fl = *(uint32_t *)theirs;
    for (unsigned i = 0; i < sizeof parts / sizeof *parts; i++)
        if (fl & parts[i].flag) {
            uint32_t at = parts[i].at, n = parts[i].end - at;
            memcpy(set ? mine + at : theirs + at, set ? theirs + at : mine + at, n);
        }
    if (set ? poke(c->q.pid, cpu + 4, mine, sizeof mine) : poke(c->q.pid, info, theirs, sizeof theirs))
        return STATUS_ACCESS_VIOLATION;
    if (set) {                          /* (WOW64_CPURESERVED_FLAG_RESET_STATE: all registers restored on the way back) */
        uint16_t f = 0;
        if (!peek(c->q.pid, cpu, &f, 2)) {
            f |= 1;
            poke(c->q.pid, cpu, &f, 2);
        }
    }
    return STATUS_SUCCESS;
}

void nt_set_information_thread(struct call *c)
{
    if (arg(c, 1) == 0x1D) {            /* ThreadWow64Context */
        done(c, wow_ctx(c, 1));
        return;
    }
    if (verbose)
        fprintf(stderr, "not: NtSetInformationThread: class %#llx accepted\n", (unsigned long long)arg(c, 1));
    done(c, STATUS_SUCCESS);
}

/* NtTerminateProcess(handle, status): this one (-1), or (0) all its
   threads but the caller (each ended as it stops: nt_thread.c) */
void nt_terminate_process(struct call *c)
{
    if (arg(c, 0) != (uint64_t)-1 && arg(c, 0) != 0 && proc_terminate(c))      /* (one it made) */
        return;
    if (arg(c, 0) != (uint64_t)-1 && arg(c, 0) != 0) {
        done(c, STATUS_NOT_IMPLEMENTED);
        return;
    }
    if (arg(c, 0) == 0) {               /* all the others: ended as they stop */
        threads_end_others(c, (uint32_t)arg(c, 1));
        done(c, STATUS_SUCCESS);
        return;
    }
    proc_exiting(c->q.pid, (uint32_t)arg(c, 1));       /* (its status: for who made it) */
    process_gone(c->q.pid);
    delegate(c, 0, L_exit_group, (uint32_t)arg(c, 1), 0, 0, 0, 0, 0);     /* (no result comes back) */
}

/* NtRaiseHardError(status, nparams, unicode mask, params*, options, response*): told, answered OK */
void nt_raise_hard_error(struct call *c)
{
    char name[96] = "?";
    image_name(c->q.pid, name, sizeof name);
    fprintf(stderr, "not: %d: hard error %#x (%s)\n", c->q.pid, (uint32_t)arg(c, 0), name);
    uint32_t np = (uint32_t)arg(c, 1), mask = (uint32_t)arg(c, 2);
    for (uint32_t i = 0; i < np && i < 4 && arg(c, 3); i++) {   /* (its strings: c0000139's procedure and DLL, say) */
        uint64_t p = 0;
        char s[160];
        if (peek(c->q.pid, arg(c, 3) + 8 * i, &p, 8) < 0)
            break;
        if (mask & 1u << i) {
            read_ustr(c, p, s, sizeof s);
            fprintf(stderr, "not: %d:   its %u: %s\n", c->q.pid, i, s);
        } else
            fprintf(stderr, "not: %d:   its %u: %#llx\n", c->q.pid, i, (unsigned long long)p);
    }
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
/* NtQueryDefaultLocale(user, lcid*): the user's: the host's (nt_locale.c, 0117); the system's: en-US (NOT's code
   page tables are 1252's) */
void nt_query_default_locale(struct call *c)
{
    uint32_t v = (uint8_t)arg(c, 0) ? host_user_lcid() : 0x409;
    done(c, poke(c->q.pid, arg(c, 1), &v, 4) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

void nt_query_default_ui_language(struct call *c)
{
    uint16_t v = host_ui_lang();        /* (the host's: nt_locale.c, 0117) */
    done(c, poke(c->q.pid, arg(c, 0), &v, 2) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

void nt_query_install_ui_language(struct call *c)
{
    uint16_t v = 0x409;                 /* (what ReactOS was installed as) */
    done(c, poke(c->q.pid, arg(c, 0), &v, 2) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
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

/* NtApphelpCacheControl(service, data): the shim cache, empty (a lookup: not found; the rest: done) */
void nt_apphelp_cache_control(struct call *c)
{
    uint32_t svc = (uint32_t)arg(c, 0);
    done(c, svc == 0 /* ApphelpCacheServiceLookup */ ? 0xC0000225u /* STATUS_NOT_FOUND */ : STATUS_SUCCESS);
}

/* NtAllocateLocallyUniqueId(LUID*): NOT's counter (above the well-known ones) */
void nt_allocate_locally_unique_id(struct call *c)
{
    static uint64_t next = 0x10000;
    uint64_t v = next++;
    done(c, poke(c->q.pid, arg(c, 0), &v, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

/* NtSetUuidSeed(seed[6]): kept (the node part of the UUIDs NtAllocateUuids would give) */
static uint8_t uuid_seed[6];
void nt_set_uuid_seed(struct call *c)
{
    done(c, peek(c->q.pid, arg(c, 0), uuid_seed, 6) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

/* NtPowerInformation(level, in, in length, out, out length): a machine on AC with no sleep states (what
   powrprof's callers ask for: capabilities, battery state, the policies, processors; zeros but AC) */
void nt_power_information(struct call *c)
{
    uint32_t level = (uint32_t)arg(c, 0), len = (uint32_t)arg(c, 4);
    uint64_t outp = arg(c, 3);
    uint8_t b[512];
    uint32_t need;
    memset(b, 0, sizeof b);
    switch (level) {
    case 0: case 1: case 8: need = 232; break;              /* SystemPowerPolicyAc, Dc, Current */
    case 4: need = 76; break;                               /* SystemPowerCapabilities: none */
    case 5: need = 32; b[0] = 1; break;                     /* SystemBatteryState: AcOnLine */
    case 11: {                                              /* ProcessorInformation: one each, 1000 MHz */
        long n = sysconf(_SC_NPROCESSORS_ONLN);
        if (n < 1) n = 1;
        if (n > 20) n = 20;
        need = (uint32_t)n * 24;
        for (long i = 0; i < n; i++) {
            uint32_t *p = (uint32_t *)(b + i * 24);
            p[0] = (uint32_t)i, p[1] = 1000, p[2] = 1000, p[3] = 1000;
        }
        break;
    }
    case 12: need = 16; break;                              /* SystemPowerInformation */
    case 14: case 15: need = 8; break;                      /* LastWakeTime, LastSleepTime */
    default:
        done(c, STATUS_INVALID_PARAMETER);
        return;
    }
    if (!outp) {
        done(c, STATUS_SUCCESS);    /* (a set, or a level asked with no buffer: taken) */
        return;
    }
    if (len < need) {
        done(c, 0xC0000023u);       /* STATUS_BUFFER_TOO_SMALL */
        return;
    }
    done(c, poke(c->q.pid, outp, b, need) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}
