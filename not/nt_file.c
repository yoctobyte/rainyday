/* NOT: files and sections (ticket 0084).

   Names: an NT file name (\??\C:\ReactOS\system32\kernel32.dll) is a
   Linux path: drive C: is NOT_ROOT/c, Z: is /; each component found
   without regard to case, as NT does. NOT finds it (it sees the same
   tree), the client opens it (a delegated openat, the path put below its
   stack pointer), so the fd is the client's own and reads and writes go
   straight to it.

   Sections: an image section (SEC_IMAGE) is a PE file; its view is the
   image laid out as its headers say (NOT copies the headers and sections
   into an anonymous mapping of the client, then sets each section's
   protection). Not relocated, as with NT: a view not at the image's base
   gets STATUS_IMAGE_NOT_AT_BASE and ntdll's loader relocates it. A data
   section over a file is mmap of the fd. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include "not.h"
#include "pe_il.h"
#include "impfix.h"

static const char *root(void)
{
    const char *r = getenv("NOT_ROOT");
    return r ? r : "/usr/lib/not";
}

/* the profiles' folders, as setup and a first logon make them (userenv's CreateUserProfile): the Default and All
   Users ones, under C:\Users (ProfileList's names), with the names shell32 gives its special folders when no
   User Shell Folders are written (XP's); made when missing (a read-only root: left as it is). explorer's Start
   menu is its folders: without them none. */
void profiles_init(void)
{
    static const char *const user[] = { "Desktop", "Favorites", "My Documents", "My Documents/My Music",
        "My Documents/My Pictures", "My Documents/My Videos", "Start Menu", "Start Menu/Programs",
        "Start Menu/Programs/Startup", "Start Menu/Programs/Administrative Tools", "Application Data",
        "Local Settings", "Local Settings/Application Data", "Local Settings/Temp", "Local Settings/History",
        "Local Settings/Temporary Internet Files", "Templates", "SendTo", "Recent", "NetHood", "PrintHood", "Cookies", 0 };
    static const char *const profile[] = { "Default", "All Users", 0 };
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s/c/Users", root());
    if (mkdir(p, 0755) && errno != EEXIST)
        return;
    for (int i = 0; profile[i]; i++) {
        snprintf(p, sizeof p, "%s/c/Users/%s", root(), profile[i]);
        mkdir(p, 0755);
        for (int k = 0; user[k]; k++) {
            snprintf(p, sizeof p, "%s/c/Users/%s/%s", root(), profile[i], user[k]);
            mkdir(p, 0755);
        }
    }
}

/* a program's name (.exe, .com, .scr): NOT makes such files runnable (mode +x, as umask allows), so a program an
   installer put there starts from a Linux shell or menu as on Windows (NOT's own CreateProcess needs no mode) */
static int runnable_name(const char *p)
{
    size_t n = strlen(p);
    return n > 4 && p[n - 4] == '.' && (!strcasecmp(p + n - 3, "exe") || !strcasecmp(p + n - 3, "com") ||
                                        !strcasecmp(p + n - 3, "scr"));
}

/* a component of dir, without regard to case: its real name into out */
static int find_ci(const char *dir, const char *name, char *out, size_t n)
{
    char p[PATH_MAX];
    struct stat st;
    snprintf(p, sizeof p, "%s/%s", dir, name);
    if (!lstat(p, &st)) {
        snprintf(out, n, "%s", name);
        return 0;
    }
    DIR *d = opendir(*dir ? dir : "/");
    if (!d)
        return -1;
    struct dirent *e;
    int found = -1;
    while ((e = readdir(d)))
        if (!strcasecmp(e->d_name, name)) {
            snprintf(out, n, "%s", e->d_name);
            found = 0;
            break;
        }
    closedir(d);
    return found;
}

/* an NT name to a Linux path; all but the last component must exist */
uint32_t nt_to_linux(const char *nt, char *lin, size_t n)
{
    const char *p = nt;
    static const char *prefix[] = { "\\??\\", "\\DosDevices\\", "\\GLOBAL??\\", 0 };
    char sysroot[PATH_MAX];
    for (int i = 0; prefix[i]; i++)
        if (!strncasecmp(p, prefix[i], strlen(prefix[i]))) {
            p += strlen(prefix[i]);
            break;
        }
    if (!strncasecmp(p, "\\SystemRoot", 11) && (p[11] == '\\' || !p[11])) {
        snprintf(sysroot, sizeof sysroot, "C:\\ReactOS%s", p + 11);
        p = sysroot;
    }
    if (!p[0] || p[1] != ':' || (p[2] && p[2] != '\\'))
        return STATUS_OBJECT_PATH_NOT_FOUND;
    char drive = (char)(p[0] | 0x20);
    size_t at;
    if (drive == 'c')
        at = (size_t)snprintf(lin, n, "%s/c", root());
    else if (drive == 'z')
        at = (size_t)snprintf(lin, n, "%s", "");
    else
        return STATUS_OBJECT_PATH_NOT_FOUND;
    p += 2;
    size_t top = at;                    /* (.. stops at the drive's root) */
    while (*p) {
        while (*p == '\\')
            p++;
        if (!*p)
            break;
        char comp[NAME_MAX + 1], real[NAME_MAX + 1];
        size_t k = 0;
        while (*p && *p != '\\' && k < NAME_MAX)
            comp[k++] = *p++;
        comp[k] = 0;
        if (!strcmp(comp, "."))
            continue;
        if (!strcmp(comp, "..")) {
            char *s = strrchr(lin, '/');
            if (s && (size_t)(s - lin) >= top) {
                *s = 0;
                at = (size_t)(s - lin);
            }
            continue;
        }
        int last = !*p || !p[strspn(p, "\\")];
        if (find_ci(lin, comp, real, sizeof real) < 0) {
            if (!last)
                return STATUS_OBJECT_PATH_NOT_FOUND;
            snprintf(real, sizeof real, "%s", comp);
        }
        at += (size_t)snprintf(lin + at, at < n ? n - at : 0, "/%s", real);
        if (at >= n)
            return STATUS_OBJECT_NAME_INVALID;
    }
    if (!*lin)
        snprintf(lin, n, "/");
    return 0;
}

static void basic_info(const struct stat *st, uint8_t b[0x28])
{
    memset(b, 0, 0x28);
    uint64_t t[4] = {
        (uint64_t)st->st_ctim.tv_sec * 10000000 + (uint64_t)st->st_ctim.tv_nsec / 100,
        (uint64_t)st->st_atim.tv_sec * 10000000 + (uint64_t)st->st_atim.tv_nsec / 100,
        (uint64_t)st->st_mtim.tv_sec * 10000000 + (uint64_t)st->st_mtim.tv_nsec / 100,
        (uint64_t)st->st_ctim.tv_sec * 10000000 + (uint64_t)st->st_ctim.tv_nsec / 100 };
    for (int i = 0; i < 4; i++)
        t[i] += 116444736000000000ull;
    memcpy(b, t, 32);
    *(uint32_t *)(b + 0x20) = S_ISDIR(st->st_mode) ? 0x10 : 0x80;   /* DIRECTORY : NORMAL */
}

/* a Linux path as a DOS one: NOT's root's c/ is C:, the rest Z: (the whole Linux tree) */
void linux_to_dos(const char *lin, char *dos, size_t n)
{
    char c[PATH_MAX];
    snprintf(c, sizeof c, "%s/c", root());
    size_t k = strlen(c);
    const char *p = lin;
    char d = 'Z';
    if (!strncmp(lin, c, k) && (lin[k] == '/' || !lin[k]))
        p = lin + k, d = 'C';
    size_t o = (size_t)snprintf(dos, n, "%c:", d);
    if (*p != '/' && o + 1 < n)
        dos[o++] = '\\';
    for (; *p && o + 1 < n; p++)
        dos[o++] = *p == '/' ? '\\' : *p;
    dos[o < n ? o : n - 1] = 0;
}

static uint32_t iosb(struct call *c, uint64_t addr, uint32_t status, uint64_t info)
{
    uint64_t b[2] = { status, info };   /* Status (pointer-sized), Information */
    if (addr && poke(c->q.pid, addr, b, sizeof b))
        return STATUS_ACCESS_VIOLATION;
    return status;
}

/* ---- NtReadFile, NtWriteFile (handle, event, apc, apcctx, iosb, buffer, length, offset*, key) ---- */

/* /proc/<pid>/fd/<fd>, by one of its threads still running when its first one is gone (its file table went
   with it: Linux's way too) */
static void fd_proc_path(char *p, size_t n, int pid, int fd)
{
    struct stat st;
    snprintf(p, n, "/proc/%d/fd/%d", pid, fd);
    int t;
    if (lstat(p, &st) < 0 && (t = thread_live_tid(pid)))
        snprintf(p, n, "/proc/%d/fd/%d", t, fd);
}

/* code page 437's upper half, as Unicode */
const uint16_t cp437[128] = {     /* (the console too: nt_con.c) */
    0x00c7, 0x00fc, 0x00e9, 0x00e2, 0x00e4, 0x00e0, 0x00e5, 0x00e7,
    0x00ea, 0x00eb, 0x00e8, 0x00ef, 0x00ee, 0x00ec, 0x00c4, 0x00c5,
    0x00c9, 0x00e6, 0x00c6, 0x00f4, 0x00f6, 0x00f2, 0x00fb, 0x00f9,
    0x00ff, 0x00d6, 0x00dc, 0x00a2, 0x00a3, 0x00a5, 0x20a7, 0x0192,
    0x00e1, 0x00ed, 0x00f3, 0x00fa, 0x00f1, 0x00d1, 0x00aa, 0x00ba,
    0x00bf, 0x2310, 0x00ac, 0x00bd, 0x00bc, 0x00a1, 0x00ab, 0x00bb,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
    0x2555, 0x2563, 0x2551, 0x2557, 0x255d, 0x255c, 0x255b, 0x2510,
    0x2514, 0x2534, 0x252c, 0x251c, 0x2500, 0x253c, 0x255e, 0x255f,
    0x255a, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256c, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256b,
    0x256a, 0x2518, 0x250c, 0x2588, 0x2584, 0x258c, 0x2590, 0x2580,
    0x03b1, 0x00df, 0x0393, 0x03c0, 0x03a3, 0x03c3, 0x00b5, 0x03c4,
    0x03a6, 0x0398, 0x03a9, 0x03b4, 0x221e, 0x03c6, 0x03b5, 0x2229,
    0x2261, 0x00b1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00f7, 0x2248,
    0x00b0, 0x2219, 0x00b7, 0x221a, 0x207f, 0x00b2, 0x25a0, 0x00a0
};

static uint32_t fd_device_type(int pid, int fd);

/* a write to a terminal, its bytes in the console's code page (437), as
   UTF-8: what Windows' console does when it draws them. 0: as they are
   (nothing above 0x7F, too long, not 437); else the UTF-8's length, in out */
static size_t oem_to_utf8(struct call *c, uint64_t buf, uint64_t len, uint8_t *out, size_t room)
{
    uint8_t in[4096];
    uint32_t *cp = console_cp(c->q.pid, 1);
    if (len > sizeof in || !cp || *cp != 437 || peek(c->q.pid, buf, in, len))
        return 0;
    size_t n = 0;
    int high = 0;
    for (uint64_t i = 0; i < len; i++) {
        uint32_t u = in[i] < 0x80 ? in[i] : cp437[in[i] - 0x80];
        high |= in[i] >= 0x80;
        if (n + 3 > room)
            return 0;
        if (u < 0x80)
            out[n++] = (uint8_t)u;
        else if (u < 0x800) {
            out[n++] = (uint8_t)(0xC0 | u >> 6);
            out[n++] = (uint8_t)(0x80 | (u & 0x3F));
        } else {
            out[n++] = (uint8_t)(0xE0 | u >> 12);
            out[n++] = (uint8_t)(0x80 | (u >> 6 & 0x3F));
            out[n++] = (uint8_t)(0x80 | (u & 0x3F));
        }
    }
    return high ? n : 0;
}

/* v: 0 the Linux call, 1 the length asked, 2 1: written as UTF-8 (the length asked is the answer) */
static void rw_done(struct call *c, int64_t r)
{
    uint32_t st = STATUS_SUCCESS;
    if (r >= 0 && c->v[2])
        r = (int64_t)c->v[1];
    if (r < 0)
        st = from_errno(r);
    else if (r == 0 && c->v[1] && c->v[0] == L_read)
        st = STATUS_END_OF_FILE;
    done(c, iosb(c, arg(c, 4), st, r < 0 ? 0 : (uint64_t)r));
}

static void rw(struct call *c, int write)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), H_FILE), *p;
    if (!h && (p = handle_get(c->q.pid, arg(c, 0), H_PIPE))) {
        pipe_rw(c, p, write);
        return;
    }
    if (!h) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    uint64_t off_p = arg(c, 7), buf = arg(c, 5), len = (uint32_t)arg(c, 6);
    int64_t off = -2;
    if (off_p && peek(c->q.pid, off_p, &off, 8)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (!len) {                         /* (none asked: done, its buffer never touched, a NULL one too, as Windows;
                                           Notepad3 32-bit's ReadFile of 0 bytes at the end of a file) */
        done(c, iosb(c, arg(c, 4), STATUS_SUCCESS, 0));
        return;
    }
    c->v[1] = len;
    if (verbose)
        fprintf(stderr, "not:   %s fd %d, %llu bytes\n", write ? "write" : "read", h->fd, (unsigned long long)len);
    if (off >= 0) {
        c->v[0] = write ? L_pwrite64 : L_pread64;
        delegate(c, rw_done, c->v[0], (uint64_t)h->fd, buf, len, (uint64_t)off, 0, 0);
    } else {                            /* (-1: at the end; -2: at the file's position) */
        c->v[0] = write ? L_write : L_read;
        if (write && gpu_handle(h)) {   /* (not-gpu gone: an error back, not SIGPIPE killing the program: 0120;
                                           and its bytes as they are, never a console's: 0120) */
            delegate(c, rw_done, 44 /* sendto */, (uint64_t)h->fd, buf, len, 0x4000 /* MSG_NOSIGNAL */, 0, 0);
            return;
        }
        static uint8_t u8[3 * 4096];
        size_t n;
        if (write && len && fd_device_type(c->q.pid, h->fd) == 0x28 &&
            (n = oem_to_utf8(c, buf, len, u8, sizeof u8)) != 0) {
            c->v[2] = 1;
            delegate(c, rw_done, L_write, (uint64_t)h->fd, scratch(c, 0, u8, n), n, 0, 0, 0);
            return;
        }
        delegate(c, rw_done, c->v[0], (uint64_t)h->fd, buf, len, 0, 0, 0);
    }
}

void nt_read_file(struct call *c) { rw(c, 0); }
void nt_write_file(struct call *c) { rw(c, 1); }

/* ---- NtClose ---- */

static void close_done(struct call *c, int64_t r)
{
    (void)r;
    handle_free(c->q.pid, arg(c, 0));
    done(c, STATUS_SUCCESS);
}

/* (closed: deleted, if it was to be) */
static void close_closed(struct call *c, int64_t r)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), H_FILE);
    if (h && h->x[1] && h->path) {
        h->x[1] = 0;
        delegate(c, close_done, L_unlinkat, (uint64_t)-100, scratch(c, 0, h->path, strlen(h->path) + 1),
                 h->x[0] ? 0x200 /* AT_REMOVEDIR */ : 0, 0, 0, 0);
        return;
    }
    close_done(c, r);
}

/* NtQueryObject(h, class, buf, len, retlen*): 0 basic (the access granted),
   1 the name (as NOT has it: keys \\REGISTRY\\..., files as opened), 2 the type's name */
void nt_query_object(struct call *c)
{
    static const char *const types[] = { "", "File", "Key", "Section", "Event", "ALPC Port", "Directory",
                                         "KeyedEvent", "Thread", "Mutant", "Semaphore", "Timer", "SymbolicLink",
                                         "File", "File", "IoCompletion", "Process", "Token", "File", "Job" };
    uint64_t hv = arg(c, 0), buf = arg(c, 2);
    uint32_t cls = (uint32_t)arg(c, 1), len = (uint32_t)arg(c, 3);
    int pseudo = hv >= (uint64_t)-6;
    struct handle *h = pseudo ? 0 : handle_get(c->q.pid, hv, -1);
    if (!h && !pseudo) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    uint8_t out[1024];
    uint32_t n = 0;
    memset(out, 0, sizeof out);
    if (cls == 4) {                     /* ObjectHandleFlagInformation: Inherit, ProtectFromClose */
        uint8_t f[2] = { h && h->inherit, 0 };
        if (arg(c, 4)) {
            uint32_t two = 2;
            poke(c->q.pid, arg(c, 4), &two, 4);
        }
        done(c, len < 2 ? 0xC0000004u : poke(c->q.pid, buf, f, 2) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
        return;
    }
    if (cls == 0) {                     /* OBJECT_BASIC_INFORMATION */
        *(uint32_t *)(out + 4) = h && h->access ? h->access : 0x1FFFFF;
        *(uint32_t *)(out + 8) = 1, *(uint32_t *)(out + 12) = 1;
        n = 56;
    } else if (cls == 1 || cls == 2) {  /* OBJECT_NAME_INFORMATION; OBJECT_TYPE_INFORMATION (its name first) */
        const char *nm = cls == 1 ? (h && h->name ? h->name : "")
                         : h ? (h->kind < (int)(sizeof types / sizeof *types) ? types[h->kind] : "")
                         : hv == (uint64_t)-1 ? "Process" : "Thread";
        uint32_t head = cls == 1 ? 16 : 104;
        size_t u = to_utf16(nm, (uint16_t *)(out + head), (sizeof out - head) / 2 - 1);
        *(uint16_t *)out = (uint16_t)(u * 2);
        *(uint16_t *)(out + 2) = (uint16_t)(u * 2 + 2);
        *(uint64_t *)(out + 8) = u ? buf + head : 0;
        n = head + (uint32_t)u * 2 + 2;
    } else {
        done(c, STATUS_INVALID_INFO_CLASS);
        return;
    }
    if (arg(c, 4))
        poke(c->q.pid, arg(c, 4), &n, 4);
    if (len < n) {
        done(c, 0xC0000004u);           /* STATUS_INFO_LENGTH_MISMATCH */
        return;
    }
    done(c, poke(c->q.pid, buf, out, n) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

void nt_close(struct call *c)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), -1);
    if (!h) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if (h->kind == H_FILE && h->x[1] && h->path)       /* (delete on close) */
        delegate(c, close_closed, L_close, (uint64_t)h->fd, 0, 0, 0, 0, 0);
    else if (h->fd >= 0)
        delegate(c, close_done, L_close, (uint64_t)h->fd, 0, 0, 0, 0, 0);
    else
        close_done(c, 0);
}

/* ---- NtCreateFile, NtOpenFile ---- */

#define FILE_DIRECTORY_FILE     0x1
#define FILE_NON_DIRECTORY_FILE 0x40

/* v: 0 the disposition's IOSB Information, 1 is a directory; p: the names */
struct names { char nt[1024], lin[PATH_MAX]; };

static void open_done(struct call *c, int64_t r)
{
    struct names *nm = c->p;
    if (r < 0) {
        free(nm);
        done(c, iosb(c, arg(c, 3), from_errno(r), 0));
        return;
    }
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_FILE, &h);
    if (!hv) {                          /* (the fd stays open in the client: rare, later) */
        free(nm);
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    h->fd = (int)r;
    h->x[0] = c->v[1];
    h->x[4] = c->v[3] & 0x30;           /* (FILE_SYNCHRONOUS_IO_*: NtNotifyChangeDirectoryFile holds the caller) */
    h->x[1] = (c->v[3] & 0x1000) != 0;  /* (FILE_DELETE_ON_CLOSE: gone at its close, as a disposition's; Qt 6's
                                           QLockFile lets go of its lock so, and KeePassXC waited for ever on it, 0234) */
    h->name = strdup(nm->nt);
    h->path = strdup(nm->lin);
    free(nm);
    if (poke(c->q.pid, arg(c, 0), &hv, 8)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, iosb(c, arg(c, 3), STATUS_SUCCESS, c->v[0]));
}

/* a directory made (NtCreateFile with FILE_DIRECTORY_FILE): now opened */
static void mkdir_done(struct call *c, int64_t r)
{
    struct names *nm = c->p;
    if (r < 0 && r != -EEXIST) {
        free(nm);
        done(c, iosb(c, arg(c, 3), from_errno(r), 0));
        return;
    }
    delegate(c, open_done, L_openat, (uint64_t)-100, c->v[2], (uint64_t)(O_RDONLY | O_DIRECTORY | O_CLOEXEC), 0, 0, 0);
}

static void open_file(struct call *c, uint32_t disposition, uint32_t options, int create)
{
    struct names *nm = malloc(sizeof *nm);
    if (!nm) {
        done(c, STATUS_NO_MEMORY);
        return;
    }
    uint32_t st = read_oa_name(c, arg(c, 2), nm->nt, sizeof nm->nt);
    if (!st && pipe_open(c, nm->nt, options)) {        /* (a pipe's name: nt_pipe.c's) */
        free(nm);
        return;
    }
    if (!st && (!strcasecmp(nm->nt, "\\??\\NotHost") || !strcasecmp(nm->nt, "\\Device\\NotHost"))) {
        free(nm);                       /* (NOT's host device: the host desktop's dialogs, nt_host.c) */
        host_device_open(c);
        return;
    }
    if (!st && gpu_open(c, nm->nt)) {  /* (the host's GPU: nt_gpu.c) */
        free(nm);
        return;
    }
    if (!st && afd_open(c, nm->nt, create ? arg(c, 9) : 0, create ? (uint32_t)arg(c, 10) : 0)) {
        free(nm);                       /* (Winsock's \Device\Afd: nt_afd.c) */
        return;
    }
    if (!st && (!strcasecmp(nm->nt, "\\??\\NUL") || !strcasecmp(nm->nt, "\\Device\\Null")))
        snprintf(nm->lin, sizeof nm->lin, "/dev/null");   /* (the NUL device: Linux's; FILE_DEVICE_NULL by its rdev.
                                           Node opens it for a standard handle that is not there, 0195) */
    else if (!st)
        st = nt_to_linux(nm->nt, nm->lin, sizeof nm->lin);
    if (verbose || traced("open"))       /* (NOT_TRACE=open: every file a program opens, and what it became) */
        fprintf(stderr, "not:   %s -> %s%s\n", nm->nt, st ? "?" : nm->lin, st || !access(nm->lin, F_OK) ? "" : " (none)");
    if (st) {
        free(nm);
        done(c, iosb(c, arg(c, 3), st, 0));
        return;
    }
    struct stat sb;
    int exists = !stat(nm->lin, &sb), isdir = exists && S_ISDIR(sb.st_mode);
    uint32_t access = (uint32_t)arg(c, 1);
    int writes = (access & (0x40000000u | 0x10000000u | 0x2 | 0x4 | 0x100)) != 0;
    int flags = O_CLOEXEC;
    uint64_t info = 1;                  /* FILE_OPENED */
    switch (disposition) {
    case 0: flags |= O_CREAT | O_TRUNC; info = exists ? 0 : 2; break;     /* SUPERSEDE */
    case 1: break;                                                          /* OPEN */
    case 2: flags |= O_CREAT | O_EXCL; info = 2; break;                     /* CREATE */
    case 3: flags |= O_CREAT; info = exists ? 1 : 2; break;                 /* OPEN_IF */
    case 4: flags |= O_TRUNC; info = 3; break;                              /* OVERWRITE */
    case 5: flags |= O_CREAT | O_TRUNC; info = exists ? 3 : 2; break;       /* OVERWRITE_IF */
    default:
        free(nm);
        done(c, STATUS_INVALID_PARAMETER);
        return;
    }
    if (isdir && (options & FILE_NON_DIRECTORY_FILE)) {
        free(nm);
        done(c, iosb(c, arg(c, 3), STATUS_FILE_IS_A_DIRECTORY, 0));
        return;
    }
    if (exists && !isdir && (options & FILE_DIRECTORY_FILE)) {
        free(nm);
        done(c, iosb(c, arg(c, 3), STATUS_NOT_A_DIRECTORY, 0));
        return;
    }
    c->v[3] = options & 0x1030;         /* (FILE_SYNCHRONOUS_IO_*; FILE_DELETE_ON_CLOSE: open_done's) */
    if (isdir || (options & FILE_DIRECTORY_FILE)) {
        flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
        if (!exists && disposition != 2 && disposition != 3) {     /* (only CREATE and OPEN_IF make one) */
            free(nm);
            done(c, iosb(c, arg(c, 3), STATUS_OBJECT_NAME_NOT_FOUND, 0));
            return;
        }
        if (!exists) {                  /* (made, by the client, then opened as any) */
            uint64_t path = scratch(c, 0, nm->lin, strlen(nm->lin) + 1);
            if (!path) {
                free(nm);
                done(c, STATUS_OBJECT_NAME_INVALID);
                return;
            }
            c->v[0] = 2;                /* FILE_CREATED */
            c->v[1] = 1;
            c->v[2] = path;
            c->p = nm;
            delegate(c, mkdir_done, L_mkdirat, (uint64_t)-100 /* AT_FDCWD */, path, 0755, 0, 0, 0);
            return;
        }
    } else {
        flags |= writes ? O_RDWR : O_RDONLY;
    }
    uint64_t path = scratch(c, 0, nm->lin, strlen(nm->lin) + 1);
    if (!path) {
        free(nm);
        done(c, STATUS_OBJECT_NAME_INVALID);
        return;
    }
    c->v[0] = info;
    c->v[1] = (uint64_t)isdir;
    c->p = nm;
    delegate(c, open_done, L_openat, (uint64_t)-100 /* AT_FDCWD */, path, (uint64_t)flags,
             runnable_name(nm->lin) ? 0755 : 0644, 0, 0);
}

/* NtCreateFile(handle*, access, oa, iosb, allocsize, attrs, share, disposition, options, ea, ealen) */
void nt_create_file(struct call *c) { open_file(c, (uint32_t)arg(c, 7), (uint32_t)arg(c, 8), 1); }
/* NtOpenFile(handle*, access, oa, iosb, share, options) */
void nt_open_file(struct call *c) { open_file(c, 1, (uint32_t)arg(c, 5), 0); }

/* NtQueryAttributesFile(oa, FILE_BASIC_INFORMATION*); full (1): NtQueryFullAttributesFile(oa,
   FILE_NETWORK_OPEN_INFORMATION*): the four times, allocation size, end of file, attributes */
static void query_attributes(struct call *c, int full)
{
    char nt[1024], lin[PATH_MAX];
    struct stat st;
    uint32_t s = read_oa_name(c, arg(c, 0), nt, sizeof nt);
    if (!s)
        s = nt_to_linux(nt, lin, sizeof lin);
    if (!s && stat(lin, &st) < 0)
        s = STATUS_OBJECT_NAME_NOT_FOUND;
    if (verbose || traced("open"))
        fprintf(stderr, "not:   attributes %s -> %s\n", nt, s ? "?" : lin);
    if (s) {
        done(c, s);
        return;
    }
    uint8_t b[0x38];
    basic_info(&st, b);
    if (full) {
        uint32_t a = *(uint32_t *)(b + 0x20);
        int64_t sz[2] = { S_ISDIR(st.st_mode) ? 0 : (int64_t)st.st_blocks * 512, S_ISDIR(st.st_mode) ? 0 : (int64_t)st.st_size };
        memcpy(b + 0x20, sz, 16);
        memcpy(b + 0x30, &a, 4);
        memset(b + 0x34, 0, 4);
    }
    done(c, poke(c->q.pid, arg(c, 1), b, full ? 0x38 : 0x28) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

void nt_query_attributes_file(struct call *c) { query_attributes(c, 0); }
void nt_query_full_attributes_file(struct call *c) { query_attributes(c, 1); }

/* NtQueryInformationFile(handle, iosb, info, length, class) */
/* (FilePositionInformation: where the fd is) */
static void position_done(struct call *c, int64_t r)
{
    if (r < 0) {
        done(c, iosb(c, arg(c, 1), from_errno(r), 0));
        return;
    }
    done(c, poke(c->q.pid, arg(c, 2), &r, 8) ? STATUS_ACCESS_VIOLATION : iosb(c, arg(c, 1), STATUS_SUCCESS, 8));
}

void nt_query_information_file(struct call *c)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), H_FILE), *p;
    uint64_t info = arg(c, 2), len = (uint32_t)arg(c, 3);
    if (!h && (p = handle_get(c->q.pid, arg(c, 0), H_PIPE))) {
        if (!pipe_query_info(c, p)) {
            fprintf(stderr, "not: NtQueryInformationFile: class %#x of a pipe: not implemented\n", (uint32_t)arg(c, 4));
            done(c, STATUS_INVALID_INFO_CLASS);
        }
        return;
    }
    if (!h) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if ((uint32_t)arg(c, 4) == 0xE) {   /* FilePositionInformation: CurrentByteOffset */
        if (len < 8)
            done(c, STATUS_INFO_LENGTH_MISMATCH);
        else
            delegate(c, position_done, L_lseek, (uint64_t)h->fd, 0, 1 /* SEEK_CUR */, 0, 0, 0);
        return;
    }
    struct stat st;
    memset(&st, 0, sizeof st);
    st.st_mode = S_IFCHR;
    if (h->path && stat(h->path, &st) < 0) {
        done(c, iosb(c, arg(c, 1), STATUS_OBJECT_NAME_NOT_FOUND, 0));
        return;
    }
    if ((uint32_t)arg(c, 4) == 0x23) {  /* FileAttributeTagInformation: FileAttributes, ReparseTag */
        uint32_t b[2] = { S_ISDIR(st.st_mode) ? 0x10u : 0x80u, 0 };
        if (len < 8) {
            done(c, STATUS_INFO_LENGTH_MISMATCH);
            return;
        }
        done(c, poke(c->q.pid, info, b, 8) ? STATUS_ACCESS_VIOLATION : iosb(c, arg(c, 1), STATUS_SUCCESS, 8));
        return;
    }
    if ((uint32_t)arg(c, 4) == 9 || (uint32_t)arg(c, 4) == 0x12) {   /* FileNameInformation: FileNameLength, FileName
                                           (on its volume: no drive); FileAllInformation: the same after its fixed
                                           part (libuv's stat, Node, 0195) */
        uint32_t all = (uint32_t)arg(c, 4) == 0x12 ? 96 : 0;
        const char *nm = h->name ? h->name : "\\";
        if (!strncmp(nm, "\\??\\", 4) && nm[4] && nm[5] == ':')
            nm += 6;
        char t[1024];
        snprintf(t, sizeof t, "%s", *nm ? nm : "\\");
        size_t tl = strlen(t);
        if (tl > 1 && t[tl - 1] == '\\')
            t[tl - 1] = 0;
        uint8_t fb[96 + 4 + 2048] = { 0 };
        if (all) {                      /* Basic 0, Standard 40, Internal 64, Ea 72, Access 76, Position 80 (0: not
                                           read here; libuv's stat does not use it), Mode 88, Alignment 92, Name 96 */
            basic_info(&st, fb);
            *(uint64_t *)(fb + 40) = (uint64_t)st.st_blocks * 512;
            *(uint64_t *)(fb + 48) = (uint64_t)st.st_size;
            *(uint32_t *)(fb + 56) = (uint32_t)st.st_nlink;
            fb[61] = S_ISDIR(st.st_mode);
            *(uint64_t *)(fb + 64) = (uint64_t)st.st_ino;
            *(uint32_t *)(fb + 76) = h->access ? h->access : 0x1FFFFF;
            *(uint32_t *)(fb + 88) = (uint32_t)h->x[4];   /* (its FILE_SYNCHRONOUS_IO_* options) */
        }
        uint32_t wl = (uint32_t)to_utf16(t, (uint16_t *)(fb + all + 4), 1024) * 2;
        *(uint32_t *)(fb + all) = wl;
        if (len < all + 4) {
            done(c, STATUS_INFO_LENGTH_MISMATCH);
            return;
        }
        uint32_t k = all + 4 + wl <= len ? all + 4 + wl : (uint32_t)len;
        if (poke(c->q.pid, info, fb, k)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
        done(c, iosb(c, arg(c, 1), k < all + 4 + wl ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS, k));
        return;
    }
    uint8_t b[0x40] = { 0 };
    uint64_t n;
    switch ((uint32_t)arg(c, 4)) {
    case 4:                             /* FileBasicInformation */
        basic_info(&st, b);
        n = 0x28;
        break;
    case 5:                             /* FileStandardInformation */
        *(uint64_t *)(b + 0) = (uint64_t)st.st_blocks * 512;
        *(uint64_t *)(b + 8) = (uint64_t)st.st_size;
        *(uint32_t *)(b + 16) = (uint32_t)st.st_nlink;
        b[21] = S_ISDIR(st.st_mode);
        n = 0x18;
        break;
    case 6:                             /* FileInternalInformation: IndexNumber (GetFileInformationByHandle's file
                                           index: the inode, the same file's whatever its name) */
        *(uint64_t *)b = (uint64_t)st.st_ino;
        n = 8;
        break;
    case 0x1c:                          /* FileCompressionInformation (GetCompressedFileSize): not compressed, its
                                           size as it is, format 0 (COMPRESSION_FORMAT_NONE) */
        *(uint64_t *)b = (uint64_t)st.st_size;
        n = 0x10;
        break;
    case 0x10:                          /* FileModeInformation: the open's FILE_SYNCHRONOUS_IO_* options (0195) */
        *(uint32_t *)b = (uint32_t)h->x[4];
        n = 4;
        break;
    case 8:                             /* FileAccessInformation: the access the handle was granted */
        *(uint32_t *)b = h->access ? h->access : 0x1FFFFF;
        n = 4;
        break;
    case 0x3b:                          /* FileIdInformation (Windows 8: GetFileInformationByHandleEx's FileIdInfo,
                                           CPython's os.stat): VolumeSerialNumber as FileFsVolumeInformation's, FileId
                                           128 bits, the inode in its low half (as FileInternalInformation's) */
        *(uint64_t *)b = (uint32_t)(st.st_dev * 2654435761u) ^ 0x52594E44u;
        *(uint64_t *)(b + 8) = (uint64_t)st.st_ino;
        n = 0x18;
        break;
    case 0x22:                          /* FileNetworkOpenInformation */
        basic_info(&st, b);
        *(uint64_t *)(b + 0x20) = (uint64_t)st.st_blocks * 512;
        *(uint64_t *)(b + 0x28) = (uint64_t)st.st_size;
        *(uint32_t *)(b + 0x30) = S_ISDIR(st.st_mode) ? 0x10 : 0x80;
        n = 0x38;
        break;
    default:
        fprintf(stderr, "not: NtQueryInformationFile: class %#x not implemented\n", (uint32_t)arg(c, 4));
        done(c, STATUS_INVALID_INFO_CLASS);
        return;
    }
    if (len < n) {
        done(c, STATUS_INFO_LENGTH_MISMATCH);
        return;
    }
    if (poke(c->q.pid, info, b, n)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, iosb(c, arg(c, 1), STATUS_SUCCESS, n));
}

/* NtQueryVolumeInformationFile(handle, iosb, info, length, class) */
/* what a client's fd is, as an NT device type (GetFileType's source: DISK
   a file, NAMED_PIPE a pipe or socket, NULL /dev/null, SCREEN another
   character device: a terminal) */
static uint32_t fd_device_type(int pid, int fd)
{
    char p[64];
    struct stat st;
    fd_proc_path(p, sizeof p, pid, fd);
    if (fd < 0)
        return 0x28;                    /* (FILE_DEVICE_SCREEN: a character device) */
    if (stat(p, &st) < 0) {             /* (a socket's or pipe's link may not resolve: its name says) */
        char l[32];
        ssize_t n = readlink(p, l, sizeof l - 1);
        l[n > 0 ? n : 0] = 0;
        return !strncmp(l, "socket:[", 8) || !strncmp(l, "pipe:[", 6) ? 0x11 : n > 0 && l[0] != '/' ? 0x07 : 0x28;
    }
    if (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode))
        return 0x11;                    /* FILE_DEVICE_NAMED_PIPE */
    if (S_ISCHR(st.st_mode))
        return st.st_rdev == makedev(1, 3) ? 0x15 /* FILE_DEVICE_NULL */ : 0x28;
    return 0x07;                        /* FILE_DEVICE_DISK */
}

void nt_query_volume_information_file(struct call *c)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), H_FILE);
    if (!h && handle_get(c->q.pid, arg(c, 0), H_PIPE) && (uint32_t)arg(c, 4) == 4) {
        uint32_t b[2] = { 0x11 /* FILE_DEVICE_NAMED_PIPE */, 0 };
        done(c, (uint32_t)arg(c, 3) < 8 ? STATUS_INFO_LENGTH_MISMATCH : poke(c->q.pid, arg(c, 2), b, 8)
                ? STATUS_ACCESS_VIOLATION : iosb(c, arg(c, 1), STATUS_SUCCESS, 8));
        return;
    }
    if (!h) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if ((uint32_t)arg(c, 4) == 4) {               /* FileFsDeviceInformation: DeviceType, Characteristics */
        uint32_t b[2] = { h->path ? 0x07u /* DISK */ : fd_device_type(c->q.pid, h->fd), 0 };
        if ((uint32_t)arg(c, 3) < 8) {
            done(c, STATUS_INFO_LENGTH_MISMATCH);
            return;
        }
        done(c, poke(c->q.pid, arg(c, 2), b, 8) ? STATUS_ACCESS_VIOLATION : iosb(c, arg(c, 1), STATUS_SUCCESS, 8));
        return;
    }
    if ((uint32_t)arg(c, 4) == 1) {     /* FileFsVolumeInformation: CreationTime, SerialNumber, LabelLength,
                                           SupportsObjects, Label (none): the serial from the file system's device */
        struct stat st;
        uint8_t b[0x18] = { 0 };
        char p[64];
        fd_proc_path(p, sizeof p, c->q.pid, h->fd);
        if (stat(h->path ? h->path : p, &st) == 0)
            *(uint32_t *)(b + 8) = (uint32_t)(st.st_dev * 2654435761u) ^ 0x52594E44u;
        if ((uint32_t)arg(c, 3) < 0x12) {
            done(c, STATUS_INFO_LENGTH_MISMATCH);
            return;
        }
        done(c, poke(c->q.pid, arg(c, 2), b, 0x12) ? STATUS_ACCESS_VIOLATION : iosb(c, arg(c, 1), STATUS_SUCCESS, 0x12));
        return;
    }
    if ((uint32_t)arg(c, 4) == 5) {     /* FileFsAttributeInformation: attributes, MaximumComponentNameLength, the
                                           name's length, the name: as NTFS (what programs look for), case kept */
        uint8_t b[20] = { 0 };
        *(uint32_t *)b = 0x1 | 0x2 | 0x4;   /* FILE_CASE_SENSITIVE_SEARCH, _CASE_PRESERVED_NAMES, _UNICODE_ON_DISK */
        *(uint32_t *)(b + 4) = 255;
        *(uint32_t *)(b + 8) = 8;
        memcpy(b + 12, (const uint16_t[]){ 'N', 'T', 'F', 'S' }, 8);
        uint32_t len = (uint32_t)arg(c, 3);
        if (len < 12) {
            done(c, STATUS_INFO_LENGTH_MISMATCH);
            return;
        }
        uint32_t n = len < 20 ? len : 20;
        done(c, poke(c->q.pid, arg(c, 2), b, n) ? STATUS_ACCESS_VIOLATION
                                                 : iosb(c, arg(c, 1), n < 20 ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS, n));
        return;
    }
    if ((uint32_t)arg(c, 4) == 3 || (uint32_t)arg(c, 4) == 7) {
        /* FileFsSizeInformation: TotalAllocationUnits, AvailableAllocationUnits, SectorsPerAllocationUnit,
           BytesPerSector; FileFsFullSizeInformation: the available twice (the caller's, the volume's) */
        struct statvfs vs;
        char p[64];
        fd_proc_path(p, sizeof p, c->q.pid, h->fd);
        if (statvfs(h->path ? h->path : p, &vs) < 0)
            memset(&vs, 0, sizeof vs);
        uint64_t unit = vs.f_frsize ? vs.f_frsize : 4096, b[4];
        uint32_t full = (uint32_t)arg(c, 4) == 7, n = full ? 32 : 24;
        b[0] = vs.f_blocks, b[1] = vs.f_bavail, b[2] = full ? vs.f_bfree : 0;
        uint8_t out[32];
        memcpy(out, b, full ? 24 : 16);
        *(uint32_t *)(out + n - 8) = (uint32_t)(unit / 512 ? unit / 512 : 1);
        *(uint32_t *)(out + n - 4) = 512;
        if ((uint32_t)arg(c, 3) < n) {
            done(c, STATUS_INFO_LENGTH_MISMATCH);
            return;
        }
        done(c, poke(c->q.pid, arg(c, 2), out, n) ? STATUS_ACCESS_VIOLATION : iosb(c, arg(c, 1), STATUS_SUCCESS, n));
        return;
    }
    fprintf(stderr, "not: NtQueryVolumeInformationFile: class %#x not implemented\n", (uint32_t)arg(c, 4));
    done(c, STATUS_INVALID_INFO_CLASS);
}

/* ---- sections ---- */

#define SEC_IMAGE 0x1000000

/* a DOS program (0218): an MZ image with no newer header after it (PE, NE, LE, LX), or a .COM file; only when a DOS
   runner is installed (NOT_DOSRUN, default /usr/lib/not/dosrun: DOSBox behind a script). Its image section is then
   of a kind of its own (x[0] 2), and its process runs the runner (nt_spawn.c), as 64-bit Windows has no NTVDM */
const char *dos_runner(void)
{
    const char *r = getenv("NOT_DOSRUN") ? getenv("NOT_DOSRUN") : "/usr/lib/not/dosrun";
    return access(r, X_OK) == 0 ? r : 0;
}

int dos_image(const char *path, const uint8_t *hdr, long n)
{
    if (n < 2)
        return 0;
    if (hdr[0] != 'M' || hdr[1] != 'Z') {   /* (a .COM: any bytes, by its name) */
        size_t l = strlen(path);
        return n > 0 && l > 4 && !strcasecmp(path + l - 4, ".com");
    }
    if (n < 0x40)
        return 1;                       /* (a DOS header only) */
    uint32_t e = *(const uint32_t *)(hdr + 0x3C);
    if (*(const uint16_t *)(hdr + 0x18) < 0x40 || e < 0x40 || e + 4 > (uint32_t)n)
        return 1;                       /* (e_lfarlc under 0x40: no new header, by the old rule) */
    return memcmp(hdr + e, "PE\0\0", 4) && memcmp(hdr + e, "NE", 2) && memcmp(hdr + e, "LE", 2) &&
           memcmp(hdr + e, "LX", 2);
}

/* a Win16 program (0218): an NE image. Run by otvdm (winevdm: its own 16-bit CPU, no LDT), a 32-bit Windows
   program, when it is at C:\otvdm\otvdm.exe: the section is otvdm's image (kind 3), and the process's command line
   gets otvdm's name in front (nt_spawn.c) */
const char *win16_runner(void)
{
    static char p[600];
    snprintf(p, sizeof p, "%s/c/otvdm/otvdm.exe", root());
    return access(p, R_OK) == 0 ? p : 0;
}

int ne_image(const uint8_t *hdr, long n)
{
    if (n < 0x40 || hdr[0] != 'M' || hdr[1] != 'Z')
        return 0;
    uint32_t e = *(const uint32_t *)(hdr + 0x3C);
    return *(const uint16_t *)(hdr + 0x18) >= 0x40 && e >= 0x40 && e + 2 <= (uint32_t)n && !memcmp(hdr + e, "NE", 2);
}

/* NtCreateSection(handle*, access, oa, maxsize*, protect, attributes, file) */
static void section_fd(struct call *c, int64_t r)
{
    struct handle *h = handle_get(c->q.pid, c->v[5], H_SECTION);
    if (r < 0 && r > -4096) {
        if (h)
            handle_free(c->q.pid, c->v[5]);
        done(c, from_errno(r));
        return;
    }
    if (h)
        h->fd = (int)r, h->x[3] = (uint64_t)r;
    done(c, poke(c->q.pid, arg(c, 0), &c->v[5], 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

/* a pagefile section's memfd made (else its views anonymous, as before), then sized */
static void pagefile_sized(struct call *c, int64_t r)
{
    struct handle *h = handle_get(c->q.pid, c->v[5], H_SECTION);
    if (r < 0 && r > -4096 && h) {      /* (not sized: anonymous views instead; its fd closed with the handle) */
        h->x[3] = (uint64_t)-1, h->x[5] = 0;
    }
    done(c, poke(c->q.pid, arg(c, 0), &c->v[5], 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

static void pagefile_fd(struct call *c, int64_t r)
{
    struct handle *h = handle_get(c->q.pid, c->v[5], H_SECTION);
    if (r < 0 && r > -4096) {           /* (no memfd: the views anonymous, as before) */
        done(c, poke(c->q.pid, arg(c, 0), &c->v[5], 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
        return;
    }
    if (h)
        h->fd = (int)r, h->x[3] = (uint64_t)r, h->x[5] = 1;
    delegate(c, pagefile_sized, L_ftruncate, (uint64_t)r, (c->v[6] + 0xFFF) & ~0xFFFull, 0, 0, 0, 0);
}

void nt_create_section(struct call *c)
{
    uint32_t attrs = (uint32_t)arg(c, 5), prot = (uint32_t)arg(c, 4);
    struct handle *f = arg(c, 6) ? handle_get(c->q.pid, arg(c, 6), H_FILE) : 0;
    if (arg(c, 6) && !f) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    uint64_t size = 0;
    if (arg(c, 3) && peek(c->q.pid, arg(c, 3), &size, 8)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (!f) {                           /* backed by the pagefile: anonymous memory */
        if (!size || (attrs & SEC_IMAGE)) {
            done(c, STATUS_INVALID_PARAMETER);
            return;
        }
    } else if (!f->path) {
        done(c, STATUS_INVALID_PARAMETER);
        return;
    }
    int dos = 0;
    const char *ipath = f ? f->path : 0;    /* (the image's file: otvdm's for a Win16 program) */
    if (f && (attrs & SEC_IMAGE)) {
        uint8_t hdr[4096];
        int fd = open(f->path, O_RDONLY | O_CLOEXEC);
        ssize_t n0 = fd < 0 ? -1 : pread(fd, hdr, sizeof hdr, 0);
        if (n0 > 0 && ne_image(hdr, n0) && win16_runner()) {
            close(fd);
            ipath = win16_runner();
            dos = 3;
            fd = open(ipath, O_RDONLY | O_CLOEXEC);
        }
        ssize_t n = fd < 0 ? -1 : pread(fd, hdr, sizeof hdr, 0);
        int wow = wow_process(c);      /* (a WoW64 process's: PE32 images as they are, 0200) */
        int isdos = n > 0 && dos_image(f->path, hdr, n);   /* (before the .NET look: its header none) */
        int il = n > 0 && !wow && !isdos ? pe_il64(hdr, (size_t)n, fd, 0, 0) : 0;   /* (a .NET image: seen as PE32+) */
        if (fd >= 0)
            close(fd);
        if (il < 0)
            n = -1;
        uint32_t pe = n >= 0x40 ? *(uint32_t *)(hdr + 0x3C) : 0;
        if (dos != 3 && isdos && dos_runner())
            dos = 1;                    /* (a DOS program's: run by the DOS runner, 0218) */
        else if (n < 0x40 || hdr[0] != 'M' || hdr[1] != 'Z' || pe + 0x18 + 2 > (uint32_t)n ||
            memcmp(hdr + pe, "PE\0\0", 4) ||
            (*(uint16_t *)(hdr + pe + 0x18) != 0x20B && *(uint16_t *)(hdr + pe + 0x18) != 0x10B)) {
            /* (a PE32 image from a 64-bit caller too: a 32-bit program it starts, as Windows; its view in a
               64-bit process is refused at the mapping) */
            /* (no MZ at all: kernel32 then runs a .bat or .cmd through cmd.exe, as make's recipes, 0161) */
            done(c, n >= 0 && (n < 2 || hdr[0] != 'M' || hdr[1] != 'Z') ? STATUS_INVALID_IMAGE_NOT_MZ
                                                                   : STATUS_INVALID_IMAGE_FORMAT);
            return;
        }
    } else if (f && !size) {
        struct stat st;
        if (stat(f->path, &st) < 0) {
            done(c, STATUS_OBJECT_NAME_NOT_FOUND);
            return;
        }
        size = (uint64_t)st.st_size;
    }
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_SECTION, &h);
    if (!hv) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    h->fd = -1;
    h->x[0] = dos == 3 ? 3 : dos ? 2 : (attrs & SEC_IMAGE) != 0;
    h->x[1] = size;
    h->x[2] = prot;
    h->x[3] = (uint64_t)-1;             /* (a data view maps this fd: the section's own, x[3] and fd) */
    h->path = ipath ? strdup(ipath) : 0;
    if (f && !(attrs & SEC_IMAGE) && f->fd >= 0) {     /* (the section keeps the file: its fd duplicated in the
                                                           process, so closing the file's handle leaves it) */
        c->v[5] = hv;
        delegate(c, section_fd, L_dup, (uint64_t)f->fd, 0, 0, 0, 0, 0);
        return;
    }
    if (!f) {                           /* (the pagefile's: a memfd of the process, so its views share their pages,
                                           as NT's do: Firefox writes a string map through one view and reads it
                                           through another, 0232; without one, each view its own anonymous memory) */
        static const char nm[] = "not-section";
        uint64_t n = scratch(c, 0, nm, sizeof nm);
        if (n) {
            c->v[5] = hv, c->v[6] = size;
            delegate(c, pagefile_fd, L_memfd_create, n, 1 /* MFD_CLOEXEC */, 0, 0, 0, 0);
            return;
        }
    }
    done(c, poke(c->q.pid, arg(c, 0), &hv, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

/* the views mapped (per process): for NtUnmapViewOfSection; their file (0 0: none, the pagefile's) for
   NtAreMappedFilesTheSame */
#define NVIEW 1024
static struct view { int pid; uint64_t base, size, dev, ino; } views[NVIEW];

static void view_add(int pid, uint64_t base, uint64_t size, uint64_t dev, uint64_t ino)
{
    for (int i = 0; i < NVIEW; i++)
        if (!views[i].pid) {
            views[i] = (struct view){ pid, base, size, dev, ino };
            return;
        }
    fprintf(stderr, "not: views full: %d's view at %#llx not kept\n", pid, (unsigned long long)base);
}

void views_process_gone(int pid)        /* (its address space gone with it: a later process with its pid starts empty) */
{
    for (int i = 0; i < NVIEW; i++)
        if (views[i].pid == pid)
            views[i].pid = 0;
}

static struct view *view_at(int pid, uint64_t a)
{
    for (int i = 0; i < NVIEW; i++)
        if (views[i].pid == pid && a >= views[i].base && a < views[i].base + views[i].size)
            return &views[i];
    return 0;
}

/* NtAreMappedFilesTheSame(an image's address, a file view's address): both in views of one file. (The images
   NOT's loader mapped at the start are not views: as another file's) */
void nt_are_mapped_files_the_same(struct call *c)
{
    struct view *a = view_at(c->q.pid, arg(c, 0)), *b = view_at(c->q.pid, arg(c, 1));
    if (!a || !b)
        done(c, 0xC0000141 /* STATUS_INVALID_ADDRESS */);
    else if (!a->ino || a->dev != b->dev || a->ino != b->ino)
        done(c, 0xC00000D4 /* STATUS_NOT_SAME_DEVICE */);
    else
        done(c, STATUS_SUCCESS);
}

/* an image's view: p holds its file and layout */
struct img {
    char path[PATH_MAX];
    uint64_t want, size;
    uint32_t hsize;
    int nsec, next;
    struct { uint32_t va, vsize, raw, rawsize, ch; } sec[97];
    int il;                             /* a .NET image made PE32+ (pe_il.h): its headers from hdr, not the file */
    uint32_t ilrva;                     /* (a program's: its start page, from page) */
    uint8_t hdr[4096], page[4096];
    int fixed;                          /* imports pointed elsewhere (impfix.h): its headers from hdr, fix's page */
    struct impfix fix;
};

static int img_parse(const char *path, struct img *im, int wow)
{
    uint8_t hdr[4096];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : pread(fd, hdr, sizeof hdr, 0);
    im->ilrva = 0;
    im->il = n >= 0x200 && !wow ? pe_il64(hdr, (size_t)n, fd, im->page, &im->ilrva) : 0;
    im->fixed = 0;
    uint32_t pe0 = n >= 0x200 ? *(uint32_t *)(hdr + 0x3C) : 0;
    int pe32 = pe0 && pe0 < (uint32_t)n - 0x1A && *(uint16_t *)(hdr + pe0 + 0x18) == 0x10B;   /* (WoW64's, 0200) */
    const char *bn = strrchr(path, '/');
    if (n >= 0x200 && im->il == 0 && strcasecmp(bn ? bn + 1 : path, "notext.dll")) {   /* (imports ReactOS's DLL
                                           lacks: from its _vista sibling or notext.dll; its overrides) */
        char sys32[PATH_MAX];
        snprintf(sys32, sizeof sys32, "%s/c/ReactOS/%s", root(), pe32 ? "syswow64" : "system32");
        im->fixed = imp_fix(fd, hdr, (size_t)n, sys32, &im->fix);
        if ((im->fixed && verbose) || traced("impfix"))   /* (NOT_TRACE=impfix: each image's, 0 too) */
            fprintf(stderr, "not:   %s: %d imports from the _vista DLL or notext.dll (fixed %d, at %#x)\n", path,
                    im->fixed ? im->fix.n : 0, im->fixed, im->fixed ? im->fix.rva : 0);
    }
    if (fd >= 0)
        close(fd);
    if (n < 0x200 || im->il < 0)
        return -1;
    memcpy(im->hdr, hdr, sizeof hdr);
    uint32_t pe = *(uint32_t *)(hdr + 0x3C);
    if (pe > (uint32_t)n - 0x108)
        return -1;
    const uint8_t *fh = hdr + pe + 4, *oh = fh + 20;
    uint16_t nsec = *(uint16_t *)(fh + 2), ohsize = *(uint16_t *)(fh + 16);
    const uint8_t *s = oh + ohsize;
    if (nsec > 96 || s + 40 * nsec > hdr + n)
        return -1;
    snprintf(im->path, sizeof im->path, "%s", path);
    im->want = pe32 ? *(uint32_t *)(oh + 28) : *(uint64_t *)(oh + 24);
    im->size = (*(uint32_t *)(oh + 56) + 0xFFFull) & ~0xFFFull;
    im->hsize = *(uint32_t *)(oh + 60);
    im->nsec = nsec;
    im->next = -1;
    for (int i = 0; i < nsec; i++, s += 40) {
        im->sec[i].vsize = *(uint32_t *)(s + 8);
        im->sec[i].va = *(uint32_t *)(s + 12);
        im->sec[i].rawsize = *(uint32_t *)(s + 16);
        im->sec[i].raw = *(uint32_t *)(s + 20);
        im->sec[i].ch = *(uint32_t *)(s + 36);
    }
    if (im->il > 0 && im->ilrva) {     /* (the start page: a section of no file bytes, read and run) */
        im->sec[nsec].va = im->ilrva, im->sec[nsec].vsize = 0x1000;
        im->sec[nsec].raw = im->sec[nsec].rawsize = 0, im->sec[nsec].ch = 0x60000000;
        im->nsec++;
    }
    if (im->fixed) {                    /* (the descriptors' page: read only) */
        im->sec[nsec].va = im->fix.rva, im->sec[nsec].vsize = IMF_PAGE;
        im->sec[nsec].raw = im->sec[nsec].rawsize = 0, im->sec[nsec].ch = 0x40000000;
        im->nsec++;
    }
    return 0;
}

/* copy the headers and sections in (through NOT: the view is NOT's to fill) */
static int img_fill(struct call *c, struct img *im, uint64_t base)
{
    int fd = open(im->path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    static uint8_t buf[1 << 20];
    int bad = 0;
    struct { uint32_t off, raw, n; } parts[98];
    int np = 0;
    parts[np++] = (typeof(parts[0])){ 0, 0, im->hsize };
    for (int i = 0; i < im->nsec; i++) {
        uint32_t take = im->sec[i].rawsize;
        if (im->sec[i].vsize && im->sec[i].vsize < take)
            take = im->sec[i].vsize;
        if ((uint64_t)im->sec[i].va + take > im->size)
            bad = 1;
        parts[np++] = (typeof(parts[0])){ im->sec[i].va, im->sec[i].raw, take };
    }
    if (im->il > 0 || im->fixed) {      /* (the headers as made PE32+ or with the imports moved, the start page) */
        uint32_t hn = im->hsize < sizeof im->hdr ? im->hsize : (uint32_t)sizeof im->hdr;
        bad |= poke(c->q.pid, base, im->hdr, hn) != 0;
        if (im->il > 0 && im->ilrva)
            bad |= poke(c->q.pid, base + im->ilrva, im->page, sizeof im->page) != 0;
        parts[0].n = 0;
    }
    for (int i = 0; i < np && !bad; i++)
        for (uint32_t done_n = 0; done_n < parts[i].n;) {
            uint32_t k = parts[i].n - done_n > sizeof buf ? (uint32_t)sizeof buf : parts[i].n - done_n;
            if (pread(fd, buf, k, parts[i].raw + done_n) != (ssize_t)k ||
                poke(c->q.pid, base + parts[i].off + done_n, buf, k)) {
                bad = 1;
                break;
            }
            done_n += k;
        }
    if (im->fixed && !bad) {            /* (the descriptors' page, the import entries changed) */
        bad |= poke(c->q.pid, base + im->fix.rva, im->fix.page, sizeof im->fix.page) != 0;
        for (int i = 0; i < im->fix.n && !bad; i++)
            bad |= poke(c->q.pid, base + im->fix.patch[i].rva, &im->fix.patch[i].v, (size_t)im->fix.w) != 0;
    }
    close(fd);
    return bad ? -1 : 0;
}

/* NtMapViewOfSection(section, process, *base, zerobits, commit, *offset, *viewsize, inherit, type, protect)
   v: 0 the view's base, 1 its size, 2 the status to give */
static void view_finish(struct call *c)
{
    view_add(c->q.pid, c->v[0], c->v[1], c->v[5], c->v[6]);
    if (poke(c->q.pid, arg(c, 2), &c->v[0], 8) || poke(c->q.pid, arg(c, 6), &c->v[1], 8)) {
        free(c->p);
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    free(c->p);
    c->p = 0;
    if (verbose)
        fprintf(stderr, "not:   view at %#llx, %#llx bytes\n", (unsigned long long)c->v[0], (unsigned long long)c->v[1]);
    done(c, (uint32_t)c->v[2]);
}

static int prot_of(uint32_t ch)
{
    return (ch & 0x40000000 ? PROT_READ : 0) | (ch & 0x80000000 ? PROT_WRITE : 0) | (ch & 0x20000000 ? PROT_EXEC : 0);
}

static void img_protect_next(struct call *c, int64_t r)
{
    struct img *im = c->p;
    (void)r;
    for (;;) {
        int i = ++im->next;
        if (i > im->nsec) {
            view_finish(c);
            return;
        }
        uint64_t lo, hi;
        int prot;
        if (i == 0) {                   /* the headers */
            lo = 0;
            hi = 0x1000;
            prot = PROT_READ;
        } else {
            lo = im->sec[i - 1].va & ~0xFFFull;
            hi = ((uint64_t)im->sec[i - 1].va + im->sec[i - 1].vsize + 0xFFF) & ~0xFFFull;
            prot = prot_of(im->sec[i - 1].ch);
            if (hi > im->size)
                hi = im->size;
        }
        if (hi > lo) {
            delegate(c, img_protect_next, L_mprotect, c->v[0] + lo, hi - lo, (uint64_t)prot, 0, 0, 0);
            return;
        }
    }
}

static void img_mapped(struct call *c, int64_t r)
{
    struct img *im = c->p;
    if (r < 0 && r > -4096) {
        if (c->v[3] == 0 && !c->v[4]) { /* (not at its base: anywhere) */
            c->v[3] = 1;
            delegate(c, img_mapped, L_mmap, 0, im->size, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, (uint64_t)-1, 0);
            return;
        }
        fprintf(stderr, "not: %d: image %s: no room (%lld)\n", c->q.pid, im->path, (long long)r);
        free(im);
        done(c, c->v[4] ? STATUS_CONFLICTING_ADDRESSES : STATUS_NO_MEMORY);
        return;
    }
    c->v[0] = (uint64_t)r;
    c->v[1] = im->size;
    c->v[2] = (uint64_t)r == im->want ? STATUS_SUCCESS : STATUS_IMAGE_NOT_AT_BASE;
    if (img_fill(c, im, (uint64_t)r) < 0) {
        fprintf(stderr, "not: %d: image %s: not filled\n", c->q.pid, im->path);
        free(im);
        done(c, STATUS_INVALID_IMAGE_FORMAT);   /* (the client keeps the mapping: rare) */
        return;
    }
    img_protect_next(c, 0);
}

static void data_mapped(struct call *c, int64_t r)
{
    if (r < 0 && r > -4096) {
        done(c, from_errno(r));
        return;
    }
    c->v[0] = (uint64_t)r;
    c->v[2] = STATUS_SUCCESS;
    view_finish(c);
}

void nt_map_view_of_section(struct call *c)
{
    struct handle *s = handle_get(c->q.pid, arg(c, 0), H_SECTION);
    if (!s) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if (arg(c, 1) != (uint64_t)-1) {
        done(c, STATUS_NOT_IMPLEMENTED);        /* (into another process: later) */
        return;
    }
    uint64_t base = 0, vsize = 0, off = 0;
    if (peek(c->q.pid, arg(c, 2), &base, 8) || peek(c->q.pid, arg(c, 6), &vsize, 8) ||
        (arg(c, 5) && peek(c->q.pid, arg(c, 5), &off, 8))) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    c->v[4] = base;
    struct stat st;
    c->v[5] = c->v[6] = 0;
    if (s->path && !stat(s->path, &st))
        c->v[5] = (uint64_t)st.st_dev, c->v[6] = (uint64_t)st.st_ino;
    if (s->x[0]) {
        struct img *im = malloc(sizeof *im);
        if (!im || img_parse(s->path, im, wow_process(c)) < 0) {
            fprintf(stderr, "not: %d: image %s: not mapped (its headers)\n", c->q.pid, s->path ? s->path : "?");
            free(im);
            done(c, STATUS_INVALID_IMAGE_FORMAT);
            return;
        }
        c->p = im;
        c->v[3] = 0;
        delegate(c, img_mapped, L_mmap, base ? base : im->want, im->size, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, (uint64_t)-1, 0);
        return;
    }
    if (!vsize)
        vsize = s->x[1] > off ? s->x[1] - off : 0;
    c->v[1] = (vsize + 0xFFF) & ~0xFFFull;
    uint32_t protect = (uint32_t)arg(c, 9);
    int prot = protect & 0xCC ? PROT_READ | PROT_WRITE : PROT_READ;
    if (protect & 0xF0)
        prot |= PROT_EXEC;
    int flags = (protect & 0x88 ? MAP_PRIVATE : MAP_SHARED) | (base ? MAP_FIXED_NOREPLACE : 0) |
                (s->x[3] == (uint64_t)-1 ? MAP_ANONYMOUS : 0);  /* (one view of a pagefile section: not shared with another yet) */
    delegate(c, data_mapped, L_mmap, base, c->v[1], (uint64_t)prot, (uint64_t)flags, s->x[3], (off & ~0xFFFull) + s->x[4]);
}

/* NtUnmapViewOfSection(process, base) */
static void unmap_done(struct call *c, int64_t r)
{
    done(c, r < 0 ? from_errno(r) : STATUS_SUCCESS);
}

void nt_unmap_view_of_section(struct call *c)
{
    for (int i = 0; i < NVIEW; i++)
        if (views[i].pid == c->q.pid && arg(c, 1) >= views[i].base && arg(c, 1) < views[i].base + views[i].size) {
            uint64_t b = views[i].base, n = views[i].size;
            views[i].pid = 0;
            delegate(c, unmap_done, L_munmap, b, n, 0, 0, 0, 0);
            return;
        }
    done(c, STATUS_INVALID_PARAMETER);
}

/* NtQuerySection(section, class, info, length, retlen): SectionImageInformation */
void nt_query_section(struct call *c)
{
    struct handle *s = handle_get(c->q.pid, arg(c, 0), H_SECTION);
    if (!s) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if ((uint32_t)arg(c, 1) == 0) {               /* SectionBasicInformation: BaseAddress, Attributes, Size */
        uint64_t b[3] = { 0, s->x[0] ? SEC_IMAGE : 0x8000000 /* SEC_COMMIT */, s->x[1] };
        done(c, out(c, arg(c, 2), (uint32_t)arg(c, 3), b, sizeof b, arg(c, 4)));
        return;
    }
    if ((uint32_t)arg(c, 1) == 1 && s->x[0] == 2) {   /* (a DOS program's, 0218: a console program of the caller's
                                                           machine, as the runner it becomes) */
        uint8_t b[0x40] = { 0 };
        *(uint64_t *)(b + 0x00) = 0x1000;               /* TransferAddress (unused: the runner is exec'd) */
        *(uint64_t *)(b + 0x10) = 0x100000;             /* MaximumStackSize */
        *(uint64_t *)(b + 0x18) = 0x10000;              /* CommittedStackSize */
        *(uint32_t *)(b + 0x20) = 3;                    /* SubSystemType: IMAGE_SUBSYSTEM_WINDOWS_CUI */
        *(uint16_t *)(b + 0x26) = 4;                    /* SubSystemMajorVersion */
        *(uint16_t *)(b + 0x2C) = 0x22;                 /* ImageCharacteristics: executable, large addresses */
        *(uint16_t *)(b + 0x30) = wow_process(c) ? 0x14C : 0x8664;   /* Machine */
        b[0x32] = 1;                                    /* ImageContainsCode */
        *(uint32_t *)(b + 0x38) = (uint32_t)s->x[1];    /* ImageFileSize */
        done(c, out(c, arg(c, 2), (uint32_t)arg(c, 3), b, sizeof b, arg(c, 4)));
        return;
    }
    if ((uint32_t)arg(c, 1) == 1 && s->x[0]) {    /* SectionImageInformation */
        uint8_t hdr[4096], b[0x40] = { 0 }, page[4096];
        uint32_t prva;
        int fd = open(s->path, O_RDONLY | O_CLOEXEC);
        ssize_t n = fd < 0 ? -1 : pread(fd, hdr, sizeof hdr, 0);
        if (n >= 0x200 && !wow_process(c))
            pe_il64(hdr, (size_t)n, fd, page, &prva);
        if (fd >= 0)
            close(fd);
        if (n < 0x200) {
            done(c, STATUS_INVALID_IMAGE_FORMAT);
            return;
        }
        const uint8_t *fh = hdr + *(uint32_t *)(hdr + 0x3C) + 4, *oh = fh + 20;
        int pe32 = *(uint16_t *)oh == 0x10B;   /* (a PE32 image, WoW64's: its 32-bit fields, 0200) */
        *(uint64_t *)(b + 0x00) = (pe32 ? *(uint32_t *)(oh + 28) : *(uint64_t *)(oh + 24)) +
                                  *(uint32_t *)(oh + 16);                           /* TransferAddress */
        *(uint32_t *)(b + 0x08) = 0;                                                /* ZeroBits */
        *(uint64_t *)(b + 0x10) = pe32 ? *(uint32_t *)(oh + 72) : *(uint64_t *)(oh + 72);   /* MaximumStackSize */
        *(uint64_t *)(b + 0x18) = pe32 ? *(uint32_t *)(oh + 76) : *(uint64_t *)(oh + 80);   /* CommittedStackSize */
        *(uint32_t *)(b + 0x20) = *(uint16_t *)(oh + 68);                           /* SubSystemType */
        *(uint16_t *)(b + 0x24) = *(uint16_t *)(oh + 50);                           /* SubSystemMinorVersion */
        *(uint16_t *)(b + 0x26) = *(uint16_t *)(oh + 48);                           /* SubSystemMajorVersion */
        *(uint32_t *)(b + 0x28) = 0;                                                /* GpValue */
        *(uint16_t *)(b + 0x2C) = *(uint16_t *)(fh + 18);                           /* ImageCharacteristics */
        *(uint16_t *)(b + 0x2E) = *(uint16_t *)(oh + 70);                           /* DllCharacteristics */
        *(uint16_t *)(b + 0x30) = *(uint16_t *)fh;                                  /* Machine */
        b[0x32] = 1;                                                                /* ImageContainsCode */
        *(uint32_t *)(b + 0x34) = *(uint32_t *)(oh + (pe32 ? 88 : 104));            /* LoaderFlags */
        *(uint32_t *)(b + 0x38) = *(uint32_t *)(oh + 56);                           /* ImageFileSize (approx.) */
        *(uint32_t *)(b + 0x3C) = *(uint32_t *)(oh + 64);                           /* CheckSum */
        done(c, out(c, arg(c, 2), (uint32_t)arg(c, 3), b, sizeof b, arg(c, 4)));
        return;
    }
    done(c, STATUS_INVALID_INFO_CLASS);
}

/* ---- NtQueryDirectoryFile(handle, event, apc, apcctx, iosb, info, length, class, single, name*, restart) ----
   NOT lists the directory itself (it sees the same tree); the handle
   keeps the pattern (given on the first call) and how far it got
   (x[2]: matching entries returned). Synchronous: the event and APC unused. */

#define STATUS_NO_MORE_FILES 0x80000006u

/* NT's wildcards, without regard to case: * ? and the DOS ones < > " */
static int nt_match(const char *p, const char *s)
{
    for (;; p++, s++) {
        char pc = *p == '<' ? '*' : *p == '>' ? '?' : *p == '"' ? '.' : *p;
        if (pc == '*') {
            while (p[1] == '*')
                p++;
            if (!p[1])
                return 1;
            for (; *s; s++)
                if (nt_match(p + 1, s))
                    return 1;
            return nt_match(p + 1, s);
        }
        if (!pc)
            return !*s;
        if (!*s)
            return (*p == '>' || *p == '"') && nt_match(p + 1, s);
        if (pc != '?' && (pc | 0x20) != (*s | 0x20) && pc != *s)
            return 0;
    }
}

size_t to_utf16(const char *s, uint16_t *o, size_t max)
{
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p && n + 2 < max) {
        uint32_t ch = *p++;
        if (ch >= 0xC0) {
            int more = ch >= 0xF0 ? 3 : ch >= 0xE0 ? 2 : 1;
            ch &= 0x3F >> more;
            while (more-- && (*p & 0xC0) == 0x80)
                ch = ch << 6 | (*p++ & 0x3F);
        }
        if (ch >= 0x10000) {
            ch -= 0x10000;
            o[n++] = (uint16_t)(0xD800 | ch >> 10);
            o[n++] = (uint16_t)(0xDC00 | (ch & 0x3FF));
        } else {
            o[n++] = (uint16_t)ch;
        }
    }
    return n;
}

void nt_query_directory_file(struct call *c)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), H_FILE);
    if (!h || !h->path) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if (!h->x[0]) {
        done(c, STATUS_INVALID_PARAMETER);      /* (not a directory) */
        return;
    }
    uint64_t info = arg(c, 5), len = (uint32_t)arg(c, 6), cls = (uint32_t)arg(c, 7);
    int single = (uint8_t)arg(c, 8) != 0, restart = (uint8_t)arg(c, 10) != 0;
    uint32_t name_off;
    switch (cls) {
    case 1: name_off = 0x40; break;     /* FileDirectoryInformation */
    case 2: name_off = 0x44; break;     /* FileFullDirectoryInformation */
    case 3: name_off = 0x5E; break;     /* FileBothDirectoryInformation */
    case 12: name_off = 0x0C; break;    /* FileNamesInformation */
    case 37: name_off = 0x68; break;    /* FileIdBothDirectoryInformation */
    case 38: name_off = 0x50; break;    /* FileIdFullDirectoryInformation */
    default:
        fprintf(stderr, "not: NtQueryDirectoryFile: class %#llx not implemented\n", (unsigned long long)cls);
        done(c, STATUS_INVALID_INFO_CLASS);
        return;
    }
    int first = !h->x[3];
    if (first || restart) {
        h->x[2] = 0;
        h->x[3] = 1;
    }
    if (arg(c, 9) && (first || restart)) {
        char pat[512];
        if (read_ustr(c, arg(c, 9), pat, sizeof pat)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
        free(h->name);                  /* (the pattern lives in name; a directory's own name is not needed after its open) */
        h->name = strdup(pat);
        if (verbose)
            fprintf(stderr, "not:   pattern \"%s\"\n", pat);
    } else if (first) {
        free(h->name);
        h->name = strdup("*");
    }
    DIR *d = opendir(h->path);
    if (!d) {
        done(c, iosb(c, arg(c, 4), STATUS_NO_SUCH_FILE, 0));
        return;
    }
    uint8_t *buf = calloc(1, len ? len : 1);
    if (!buf) {
        closedir(d);
        done(c, STATUS_NO_MEMORY);
        return;
    }
    uint64_t seen = 0, at = 0, last = (uint64_t)-1;
    int count = 0, too_small = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!nt_match(h->name ? h->name : "*", e->d_name))
            continue;
        if (seen++ < h->x[2])
            continue;
        uint16_t w[NAME_MAX + 1];
        size_t wn = to_utf16(e->d_name, w, NAME_MAX + 1);
        uint64_t need = name_off + 2 * wn;
        if (at + need > len) {
            if (!count)
                too_small = 1;
            break;
        }
        uint8_t *r = buf + at;
        char full[PATH_MAX];
        struct stat st;
        snprintf(full, sizeof full, "%s/%s", h->path, e->d_name);
        if (stat(full, &st) < 0)
            memset(&st, 0, sizeof st);
        *(uint32_t *)(r + 4) = (uint32_t)seen;                  /* FileIndex */
        if (cls == 12) {
            *(uint32_t *)(r + 8) = (uint32_t)(2 * wn);
        } else {
            uint8_t bi[0x28];
            basic_info(&st, bi);
            memcpy(r + 8, bi, 32);                              /* the four times */
            *(uint64_t *)(r + 0x28) = S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_size;          /* EndOfFile */
            *(uint64_t *)(r + 0x30) = S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_blocks * 512;  /* AllocationSize */
            *(uint32_t *)(r + 0x38) = *(uint32_t *)(bi + 0x20); /* FileAttributes */
            *(uint32_t *)(r + 0x3C) = (uint32_t)(2 * wn);       /* FileNameLength */
            if (cls == 37 || cls == 38)
                *(uint64_t *)(r + (cls == 37 ? 0x60 : 0x48)) = (uint64_t)st.st_ino;  /* FileId */
        }
        memcpy(r + name_off, w, 2 * wn);
        if (last != (uint64_t)-1)
            *(uint32_t *)(buf + last) = (uint32_t)(at - last);  /* NextEntryOffset */
        last = at;
        at = (at + need + 7) & ~7ull;
        count++;
        h->x[2]++;
        if (single)
            break;
    }
    closedir(d);
    uint32_t st = STATUS_SUCCESS;
    uint64_t used = last == (uint64_t)-1 ? 0 : (at > len ? len : at);
    if (too_small)
        st = STATUS_BUFFER_OVERFLOW;
    else if (!count)
        st = first || restart ? STATUS_NO_SUCH_FILE : STATUS_NO_MORE_FILES;
    if (traced("open"))
        fprintf(stderr, "not:   list %s \"%s\" class %u: %d entries, %#x\n", h->path, h->name ? h->name : "*", (unsigned)cls,
                count, st);
    if (used && poke(c->q.pid, info, buf, used)) {
        free(buf);
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    free(buf);
    done(c, iosb(c, arg(c, 4), st, used));
}

/* NtOpenSection(handle*, access, oa): named sections are not kept yet, so
   none is found (callers then make their own: kernel32's code pages do) */
void nt_open_section(struct call *c)
{
    char name[512];
    uint64_t zero = 0;
    if (verbose && !read_oa_name(c, arg(c, 2), name, sizeof name))
        fprintf(stderr, "not:   section %s: none (named sections: not kept yet)\n", name);
    poke(c->q.pid, arg(c, 0), &zero, 8);
    done(c, STATUS_OBJECT_NAME_NOT_FOUND);
}

/* ---- NtSetInformationFile(handle, iosb, info, length, class) ---- */

static void set_done(struct call *c, int64_t r)
{
    done(c, iosb(c, arg(c, 1), r < 0 ? from_errno(r) : STATUS_SUCCESS, 0));
}

/* (renamed: the handle's names follow) v: 0.. the new NT name's, in p */
static void renamed(struct call *c, int64_t r)
{
    struct names2 { char nt[1024], lin[PATH_MAX]; } *nm = c->p;
    struct handle *h = handle_get(c->q.pid, arg(c, 0), H_FILE);
    struct stat st;
    if (r >= 0 && runnable_name(nm->lin) && !stat(nm->lin, &st) && S_ISREG(st.st_mode))
        chmod(nm->lin, st.st_mode | (st.st_mode & 0444) >> 2);     /* (a program now: runnable from Linux too) */
    if (r >= 0 && h) {
        free(h->name);
        free(h->path);
        h->name = strdup(nm->nt);
        h->path = strdup(nm->lin);
    }
    free(nm);
    set_done(c, r);
}

void nt_set_information_file(struct call *c)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), H_FILE), *p;
    uint64_t info = arg(c, 2), len = (uint32_t)arg(c, 3);
    uint32_t cls = (uint32_t)arg(c, 4);
    uint8_t b[0x30] = { 0 };
    if (!h && (p = handle_get(c->q.pid, arg(c, 0), H_AFD))) {
        if (!afd_set_info(c, p)) {
            fprintf(stderr, "not: NtSetInformationFile: class %#x of a socket: not implemented\n", cls);
            done(c, STATUS_INVALID_INFO_CLASS);
        }
        return;
    }
    if (!h && (p = handle_get(c->q.pid, arg(c, 0), H_PIPE))) {
        if (!pipe_set_info(c, p)) {
            fprintf(stderr, "not: NtSetInformationFile: class %#x of a pipe: not implemented\n", cls);
            done(c, STATUS_INVALID_INFO_CLASS);
        }
        return;
    }
    if (!h) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if (peek(c->q.pid, info, b, len < sizeof b ? len : sizeof b)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    switch (cls) {
    case 4: {                           /* FileBasicInformation: the times (0: unchanged); the attributes: not kept */
        if (len < 0x24) {
            done(c, STATUS_INFO_LENGTH_MISMATCH);
            return;
        }
        int64_t at = *(int64_t *)(b + 8), mt = *(int64_t *)(b + 16);
        if ((at <= 0 && mt <= 0) || (!h->path && h->fd < 0)) {
            set_done(c, 0);
            return;
        }
        struct { int64_t s, ns; } ts[2];
        int64_t t[2] = { at, mt };
        for (int i = 0; i < 2; i++) {
            if (t[i] <= 0) {
                ts[i].s = 0;
                ts[i].ns = (1l << 30) - 2;      /* UTIME_OMIT */
            } else {
                int64_t u = t[i] - 116444736000000000ll;    /* (from 1601, in 100 ns) */
                ts[i].s = u / 10000000;
                ts[i].ns = (u % 10000000) * 100;
            }
        }
        uint64_t tp = scratch(c, 1, ts, sizeof ts);
        if (h->fd >= 0)
            delegate(c, set_done, L_utimensat, (uint64_t)h->fd, 0, tp, 0, 0, 0);
        else
            delegate(c, set_done, L_utimensat, (uint64_t)-100, scratch(c, 0, h->path, strlen(h->path) + 1), tp, 0, 0, 0);
        return;
    }
    case 0xA: {                         /* FileRenameInformation: ReplaceIfExists, RootDirectory, FileNameLength, FileName */
        struct names2 { char nt[1024], lin[PATH_MAX]; } *nm = calloc(1, sizeof *nm);
        uint32_t nl = *(uint32_t *)(b + 16), st;
        if (!nm || !h->path) {
            free(nm);
            done(c, nm ? STATUS_INVALID_PARAMETER : STATUS_INSUFFICIENT_RESOURCES);
            return;
        }
        if (*(uint64_t *)(b + 8) || (st = read_wstr(c, info + 20, nl, nm->nt, sizeof nm->nt)) != 0 ||
            (st = nt_to_linux(nm->nt, nm->lin, sizeof nm->lin)) != 0) {
            free(nm);
            done(c, *(uint64_t *)(b + 8) ? STATUS_NOT_IMPLEMENTED : st);
            return;
        }
        struct stat sb;
        if (!b[0] && stat(nm->lin, &sb) == 0) {
            free(nm);
            done(c, STATUS_OBJECT_NAME_COLLISION);
            return;
        }
        c->p = nm;
        delegate(c, renamed, L_rename, scratch(c, 0, h->path, strlen(h->path) + 1),
                 scratch(c, 1, nm->lin, strlen(nm->lin) + 1), 0, 0, 0, 0);
        return;
    }
    case 0xD:                           /* FileDispositionInformation: DeleteFile */
        h->x[1] = b[0] != 0;
        set_done(c, 0);
        return;
    case 0x40:                          /* FileDispositionInformationEx: Flags (1: delete) */
        h->x[1] = (*(uint32_t *)b & 1) != 0;
        set_done(c, 0);
        return;
    case 0xE:                           /* FilePositionInformation */
        delegate(c, set_done, L_lseek, (uint64_t)h->fd, *(uint64_t *)b, 0 /* SEEK_SET */, 0, 0, 0);
        return;
    case 0x13:                          /* FileAllocationInformation: (space comes as it is written) */
        set_done(c, 0);
        return;
    case 0x1E: {                        /* FileCompletionInformation {port, key}: the handle bound (nt_dirwatch.c) */
        if (len < 16) {
            done(c, STATUS_INFO_LENGTH_MISMATCH);
            return;
        }
        uint32_t st = file_bind_port(c->q.pid, arg(c, 0), *(uint64_t *)b, *(uint64_t *)(b + 8));
        done(c, iosb(c, arg(c, 1), st, 0));
        return;
    }
    case 0x14:                          /* FileEndOfFileInformation */
        delegate(c, set_done, L_ftruncate, (uint64_t)h->fd, *(uint64_t *)b, 0, 0, 0, 0);
        return;
    }
    fprintf(stderr, "not: NtSetInformationFile: class %#x not implemented\n", cls);
    done(c, STATUS_INVALID_INFO_CLASS);
}

/* ---- byte-range locks (NtLockFile, NtUnlockFile): between handles, of any of NOT's processes, so kept here (by
   the file's device and inode); a closed handle's go with it, a gone process's are skipped ---- */

#define NLOCK 256
static struct flock_nt { int pid; uint64_t h; dev_t dev; ino_t ino; uint64_t off, len; int excl; } flocks[NLOCK];

static int lock_key(struct handle *f, dev_t *dev, ino_t *ino)
{
    struct stat st;
    if (!f->path || stat(f->path, &st) < 0)
        return -1;
    *dev = st.st_dev, *ino = st.st_ino;
    return 0;
}

/* locks asked for that wait for a range (no FailImmediately): a call kept, or (an event given: overlapped)
   STATUS_PENDING answered and its IOSB and event set when granted */
static struct lwait {
    struct lwait *next;
    struct call *c;                     /* (synchronous) */
    int pid;
    uint64_t h, iosb, off, len;
    dev_t dev;
    ino_t ino;
    int excl;
    struct obj *event;
    uint64_t iosb32;                    /* (a 32-bit program's own block, behind wow64's: its Pointer; 0200) */
} *lwaits;

/* the range free for it (0), held against it (1), the table full (-1); granted: recorded */
static int lock_take(int pid, uint64_t h, dev_t dev, ino_t ino, uint64_t off, uint64_t len, int excl)
{
    int fr = -1;
    for (int i = 0; i < NLOCK; i++) {
        struct flock_nt *l = &flocks[i];
        if (!l->pid || !process_alive(l->pid)) {
            l->pid = 0;
            if (fr < 0)
                fr = i;
            continue;
        }
        if (l->dev != dev || l->ino != ino || !len || !l->len || off >= l->off + l->len || l->off >= off + len)
            continue;
        if (l->excl || excl)
            return 1;
    }
    if (fr < 0)
        return -1;
    flocks[fr] = (struct flock_nt){ pid, h, dev, ino, off, len, excl };
    return 0;
}

/* a range let go: the waiting asked again, in their order */
static void locks_retry(void)
{
    for (struct lwait **p = &lwaits; *p;) {
        struct lwait *w = *p;
        int r = process_alive(w->pid) && handle_get(w->pid, w->h, H_FILE)
                ? lock_take(w->pid, w->h, w->dev, w->ino, w->off, w->len, w->excl) : 2;
        if (r == 1) {
            p = &w->next;
            continue;
        }
        *p = w->next;
        uint32_t st = r == 0 ? STATUS_SUCCESS : r < 0 ? STATUS_INSUFFICIENT_RESOURCES : 0xC0000120 /* CANCELLED */;
        if (w->c) {
            done(w->c, r == 2 && !process_alive(w->pid) ? st : iosb(w->c, w->iosb, st, 0));
        } else if (r != 2 || process_alive(w->pid)) {
            uint64_t b[2] = { st, 0 };
            uint32_t b32[2] = { st, 0 };
            if (w->iosb32)              /* (wow64 copies nothing back for a PENDING call: the program's block here) */
                poke(w->pid, w->iosb32, b32, sizeof b32);
            else if (w->iosb)
                poke(w->pid, w->iosb, b, sizeof b);
            if (w->event)
                event_obj_set(w->event, 1);
        }
        obj_put(w->event);
        free(w);
        waits_wake(0);
    }
}

/* (a handle closed: its locks dropped, its waiting ones cancelled) */
void file_locks_drop(int pid, uint64_t h)
{
    for (int i = 0; i < NLOCK; i++)
        if (flocks[i].pid == pid && flocks[i].h == h)
            flocks[i].pid = 0;
    for (struct lwait *w = lwaits; w; w = w->next)
        if (w->pid == pid && w->h == h)
            w->h = ~0ull;               /* (no such handle: cancelled below) */
    locks_retry();
}

/* (a process gone: its locks and waiting ones go) */
void file_locks_process_gone(int pid)
{
    for (int i = 0; i < NLOCK; i++)
        if (flocks[i].pid == pid)
            flocks[i].pid = 0;
    for (struct lwait **p = &lwaits; *p;) {
        struct lwait *w = *p;
        if (w->pid != pid) {
            p = &w->next;
            continue;
        }
        *p = w->next;
        if (w->c)
            unask(w->c), free(w->c);
        obj_put(w->event);
        free(w);
    }
    locks_retry();
}

/* NtLockFile(file, event, apc, apc context, IOSB, offset *, length *, key, fail immediately, exclusive) */
void nt_lock_file(struct call *c)
{
    struct handle *f = handle_get(c->q.pid, arg(c, 0), H_FILE);
    uint64_t off, len;
    dev_t dev;
    ino_t ino;
    if (!f) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if (peek(c->q.pid, arg(c, 5), &off, 8) || peek(c->q.pid, arg(c, 6), &len, 8)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (lock_key(f, &dev, &ino)) {
        done(c, STATUS_INVALID_PARAMETER);
        return;
    }
    int excl = (uint8_t)arg(c, 9) != 0;
    int r = lock_take(c->q.pid, arg(c, 0), dev, ino, off, len, excl);
    if (r < 0) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    if (!r) {
        done(c, iosb(c, arg(c, 4), STATUS_SUCCESS, 0));
        return;
    }
    struct lwait *w = (uint8_t)arg(c, 8) ? 0 : calloc(1, sizeof *w);
    if (!w) {                           /* (FailImmediately) */
        done(c, iosb(c, arg(c, 4), 0xC0000055 /* STATUS_LOCK_NOT_GRANTED */, 0));
        return;
    }
    *w = (struct lwait){ 0, 0, c->q.pid, arg(c, 0), arg(c, 4), off, len, dev, ino, excl, 0 };
    if (arg(c, 1))
        w->event = event_ref(c->q.pid, arg(c, 1));
    struct lwait **p = &lwaits;
    while (*p)
        p = &(*p)->next;
    *p = w;
    if (w->event) {                     /* (overlapped: answered now, done later) */
        event_obj_set(w->event, 0);
        uint64_t p32 = 0;               /* (a 32-bit program's: its block behind the 64-bit one's Pointer, which stays) */
        if (w->iosb && wow_process(c) && !peek(c->q.pid, w->iosb, &p32, 8) && p32 && p32 < 0x100000000ull) {
            w->iosb32 = p32;
            done(c, STATUS_PENDING);
            return;
        }
        done(c, iosb(c, arg(c, 4), STATUS_PENDING, 0));
    } else {
        w->c = c;
    }
}

/* NtUnlockFile(file, IOSB, offset *, length *, key): that very range */
void nt_unlock_file(struct call *c)
{
    uint64_t off, len;
    if (!handle_get(c->q.pid, arg(c, 0), H_FILE)) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if (peek(c->q.pid, arg(c, 2), &off, 8) || peek(c->q.pid, arg(c, 3), &len, 8)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    for (int i = 0; i < NLOCK; i++)
        if (flocks[i].pid == c->q.pid && flocks[i].h == arg(c, 0) && flocks[i].off == off && flocks[i].len == len) {
            flocks[i].pid = 0;
            done(c, iosb(c, arg(c, 1), STATUS_SUCCESS, 0));
            locks_retry();
            return;
        }
    done(c, iosb(c, arg(c, 1), 0xC000007E /* STATUS_RANGE_NOT_LOCKED */, 0));
}

/* ---- NtFlushBuffersFile(handle, iosb): a file's data to its disk (fsync); a pipe's: at once ---- */

static void flushed(struct call *c, int64_t r)
{
    uint32_t st = r < 0 ? from_errno(r) : STATUS_SUCCESS;
    done(c, iosb(c, arg(c, 1), st, 0));
}

void nt_flush_buffers_file(struct call *c)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), -1);
    if (!h || (h->kind != H_FILE && h->kind != H_PIPE && h->kind != H_DEVICE)) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if (h->kind == H_FILE && h->fd >= 0) {
        delegate(c, flushed, L_fsync, (uint64_t)h->fd, 0, 0, 0, 0, 0);
        return;
    }
    flushed(c, 0);
}

/* ---- NtCancelIoFile(handle, iosb), NtCancelIoFileEx(handle, the I/O's iosb, iosb): its pending operations
   (overlapped pipe reads and listens) answered STATUS_CANCELLED ---- */

static void cancel(struct call *c, uint64_t out)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), -1);
    if (!h) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    int n = h->kind == H_PIPE ? pipe_cancel(c->q.pid, h) : h->kind == H_AFD ? afd_cancel(c->q.pid, h) :
            h->kind == H_FILE ? dirwatch_cancel(c->q.pid, arg(c, 0)) : 0;
    uint32_t st = n || out == arg(c, 1) ? STATUS_SUCCESS : 0xC0000225u;    /* (Ex, nothing: STATUS_NOT_FOUND) */
    done(c, iosb(c, out, st, 0));
}

void nt_cancel_io_file(struct call *c) { cancel(c, arg(c, 1)); }
void nt_cancel_io_file_ex(struct call *c) { cancel(c, arg(c, 2)); }
