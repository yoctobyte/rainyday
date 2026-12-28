/* NtNotifyChangeDirectoryFile (ReadDirectoryChangesW, FindFirstChangeNotification): a directory's changes, from
   the host's inotify.

   NtNotifyChangeDirectoryFile(dir, event, apc, apc context, IOSB, buffer, length, filter, subtree): the first call
   on a handle starts its watch; from then on its changes are kept for it between calls, as NT's are. A call with
   changes kept is answered at once with them (FILE_NOTIFY_INFORMATION records); one without waits for the next:
   a synchronous handle's call is held (FILE_SYNCHRONOUS_IO_*, no event or APC), any other answered STATUS_PENDING
   and its IOSB, event (none given: the handle's own, which waits then see) and APC done when they come. More than the caller's buffer holds: STATUS_NOTIFY_ENUM_DIR, nothing (the
   program reads the directory again), as NT's. The subtree (WatchTree): every directory under it watched too (inotify
   watches one directory), new ones as they come, names relative ("sub\\name"); up to 256 directories a handle,
   past that its changes not seen. A completion port the handle is bound to (FileCompletionInformation, which NOT keeps
   for files here) gets the packet, its context the call's APC context (the OVERLAPPED), when no APC is given. The handle closed or NtCancelIoFile: STATUS_CANCELLED. */

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <sys/inotify.h>
#include <unistd.h>
#include "not.h"

#define STATUS_NOTIFY_ENUM_DIR 0x0000010Cu
#define STATUS_CANCELLED 0xC0000120u
#define KEEP_MAX 0x10000u               /* (a watch's changes kept between calls; past it: ENUM_DIR) */

static struct dwatch {
    struct dwatch *next;
    int pid, tid, overflow, tree, nwd;
    struct wdir { int wd; char *rel; } *wds;    /* (the directory's own first: rel ""; '/' between names) */
    char *root;
    uint64_t h;
    uint32_t filter;
    uint8_t *kept;                      /* FILE_NOTIFY_INFORMATION records, each NextEntryOffset 0 for now */
    uint32_t nkept, last;               /* (bytes; the last record's offset) */
    struct call *c;                     /* a synchronous caller held */
    int waiting;                        /* (an overlapped call's: iosb, buf, len, event, apc) */
    uint64_t iosb, buf, apc, apcctx;
    uint64_t iosb32;                    /* (a WoW64 caller's overlapped call: its own IO_STATUS_BLOCK32, by wow64's Pointer) */
    uint32_t len;
    struct obj *event;
} *watches;

static int ifd = -1;

/* files bound to a completion port (FileCompletionInformation): theirs, by process and handle */
static struct fport { struct fport *next; int pid; uint64_t h, key; struct iocp *q; uint32_t fl; } *fports;   /* (fl:
                                           SetFileCompletionNotificationModes' flags) */

static struct fport *fport_of(int pid, uint64_t h)
{
    for (struct fport *p = fports; p; p = p->next)
        if (p->pid == pid && p->h == h)
            return p;
    return 0;
}

/* NtSetInformationFile(FileCompletionInformation {port, key}) on a file: bound (once, as NT's) */
uint32_t file_bind_port(int pid, uint64_t h, uint64_t port, uint64_t key)
{
    if (fport_of(pid, h))
        return STATUS_INVALID_PARAMETER;
    struct iocp *q = iocp_ref(pid, port);
    if (!q)
        return STATUS_INVALID_HANDLE;
    struct fport *p = calloc(1, sizeof *p);
    if (!p) {
        iocp_unref(q);
        return STATUS_NO_MEMORY;
    }
    *p = (struct fport){ fports, pid, h, key, q };
    fports = p;
    return STATUS_SUCCESS;
}

/* an operation's end through the handle's port, if bound and no APC: 1 */
static int port_post(int pid, uint64_t h, uint64_t apc, uint64_t ctx, uint32_t st, uint64_t info)
{
    struct fport *p = apc ? 0 : fport_of(pid, h);
    return p && !iocp_post(p->q, p->key, ctx, st, info);
}

/* SetFileCompletionNotificationModes on a handle (FileIoCompletionNotificationInformation): kept with its port
   binding (libuv binds first, then sets them); with none bound, there are no packets to skip */
uint32_t file_port_modes(int pid, uint64_t h, uint32_t fl)
{
    struct fport *p = fport_of(pid, h);
    if (p)
        p->fl = fl;
    return STATUS_SUCCESS;
}

/* an operation's end at once (not pending): its packet, unless FILE_SKIP_COMPLETION_PORT_ON_SUCCESS (1) is set
   and it succeeded (NT's I/O manager: then the caller has its result already) */
int file_port_post_now(int pid, uint64_t h, uint64_t ctx, uint32_t st, uint64_t info)
{
    struct fport *p = fport_of(pid, h);
    if (p && p->fl & 1 && st >> 30 != 3 && st >> 30 != 2)
        return 0;
    return port_post(pid, h, 0, ctx, st, info);
}

/* the same for another kind of handle bound here (pipes, 0195): 1 if a packet went */
int file_port_post(int pid, uint64_t h, uint64_t ctx, uint32_t st, uint64_t info)
{
    return port_post(pid, h, 0, ctx, st, info);
}

#define WMASK (IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_MODIFY | IN_ATTRIB | IN_CLOSE_WRITE | \
               IN_DELETE_SELF | IN_ONLYDIR)

/* a directory under the watch's (rel "": its own) watched, and with the subtree those under it: 0, or -1 */
static int wd_add(struct dwatch *w, const char *rel)
{
    char p[PATH_MAX];
    if (w->nwd >= 256 || (size_t)snprintf(p, sizeof p, *rel ? "%s/%s" : "%s", w->root, rel) >= sizeof p)
        return -1;
    int wd = inotify_add_watch(ifd, p, WMASK);
    if (wd < 0)
        return -1;
    for (int i = 0; i < w->nwd; i++)
        if (w->wds[i].wd == wd)
            return 0;
    struct wdir *n = realloc(w->wds, (size_t)(w->nwd + 1) * sizeof *n);
    char *r = strdup(rel);
    if (!n || !r) {
        free(r);
        if (n)
            w->wds = n;
        return -1;
    }
    w->wds = n;
    w->wds[w->nwd++] = (struct wdir){ wd, r };
    if (!w->tree)
        return 0;
    DIR *d = opendir(p);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_type != DT_DIR || !strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        char sub[PATH_MAX];
        if ((size_t)snprintf(sub, sizeof sub, *rel ? "%s/%s" : "%s%s", rel, e->d_name) < sizeof sub)
            wd_add(w, sub);
    }
    if (d)
        closedir(d);
    return 0;
}

static void iosb_poke(int pid, uint64_t addr, uint32_t st, uint64_t info)
{
    uint64_t b[2] = { st, info };
    if (addr)
        poke(pid, addr, b, sizeof b);
}

/* its kept changes to the caller's buffer: the status and the bytes */
static uint32_t take(struct dwatch *w, int pid, uint64_t buf, uint32_t len, uint64_t *info)
{
    uint32_t st = STATUS_SUCCESS;
    *info = 0;
    if (w->overflow || w->nkept > len) {
        st = STATUS_NOTIFY_ENUM_DIR;
    } else if (w->nkept) {
        if (poke(pid, buf, w->kept, w->nkept))
            st = STATUS_ACCESS_VIOLATION;
        else
            *info = w->nkept;
    }
    w->nkept = 0, w->last = 0, w->overflow = 0;
    return st;
}

/* a waiting call's end */
static void finish(struct dwatch *w, uint32_t st, uint64_t info)
{
    if (w->c) {
        struct call *c = w->c;
        w->c = 0;
        if (process_alive(w->pid))
            iosb_poke(w->pid, w->iosb, st, info);
        done(c, st);
    } else if (w->waiting) {
        w->waiting = 0;
        if (process_alive(w->pid)) {
            if (w->iosb32) {            /* (wow64's 64-bit block was its call's, gone: Wine's put_iosb for async I/O) */
                uint32_t io32[2] = { st, (uint32_t)info };
                poke(w->pid, w->iosb32, io32, sizeof io32);
            } else
                iosb_poke(w->pid, w->iosb, st, info);
            if (w->event)
                event_obj_set(w->event, 1);
            if (w->apc)
                apc_queue(w->pid, w->tid, w->apc, w->apcctx, w->iosb32 ? w->iosb32 : w->iosb, 0);
            else
                port_post(w->pid, w->h, 0, w->apcctx, st, info);
        }
    }
    if (w->event) {
        obj_put(w->event);
        w->event = 0;
    }
    waits_wake(0);
}

static void deliver(struct dwatch *w)
{
    if (!w->c && !w->waiting)
        return;
    uint64_t info;
    uint32_t st = take(w, w->pid, w->buf, w->len, &info);
    finish(w, st, info);
}

/* one record kept (FILE_ACTION_*, the name in UTF-8) */
static void keep(struct dwatch *w, uint32_t action, const char *name)
{
    uint16_t u[256];
    size_t n = to_utf16(name, u, sizeof u / sizeof u[0]);
    uint32_t sz = (uint32_t)(12 + 2 * n + 3) & ~3u;
    if (w->overflow)
        return;
    if (w->nkept + sz > KEEP_MAX) {
        w->overflow = 1;
        return;
    }
    uint8_t *k = realloc(w->kept, w->nkept + sz);
    if (!k) {
        w->overflow = 1;
        return;
    }
    w->kept = k;
    if (w->nkept)
        *(uint32_t *)(k + w->last) = w->nkept - w->last;      /* NextEntryOffset of the one before */
    uint8_t *r = k + w->nkept;
    memset(r, 0, sz);
    *(uint32_t *)(r + 4) = action;
    *(uint32_t *)(r + 8) = (uint32_t)(2 * n);
    memcpy(r + 12, u, 2 * n);
    w->last = w->nkept;
    w->nkept += sz;
}

static void watch_free(struct dwatch **pp)
{
    struct dwatch *w = *pp;
    *pp = w->next;
    for (int i = 0; i < w->nwd; i++) {
        int shared = 0;
        for (struct dwatch *o = watches; o; o = o->next)
            for (int j = 0; j < o->nwd; j++)
                shared |= o->wds[j].wd == w->wds[i].wd;
        if (!shared && ifd >= 0)
            inotify_rm_watch(ifd, w->wds[i].wd);
        free(w->wds[i].rel);
    }
    free(w->wds);
    free(w->root);
    free(w->kept);
    free(w);
}

void nt_notify_change_directory_file(struct call *c)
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
    uint32_t filter = (uint32_t)arg(c, 7), len = (uint32_t)arg(c, 6);
    if (!filter || filter & ~0x17Fu) {
        done(c, STATUS_INVALID_PARAMETER);
        return;
    }
    struct dwatch *w = watches;
    while (w && !(w->pid == c->q.pid && w->h == arg(c, 0)))
        w = w->next;
    if (w && (w->c || w->waiting)) {
        done(c, STATUS_INVALID_PARAMETER);      /* (one call waits on a handle at a time here) */
        return;
    }
    if (!w) {
        if (ifd < 0 && (ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC)) < 0) {
            done(c, STATUS_INSUFFICIENT_RESOURCES);
            return;
        }
        if (!(w = calloc(1, sizeof *w)) || !(w->root = strdup(h->path))) {
            free(w);
            done(c, STATUS_INSUFFICIENT_RESOURCES);
            return;
        }
        w->pid = c->q.pid, w->h = arg(c, 0), w->tree = (uint8_t)arg(c, 8) != 0;
        if (wd_add(w, "")) {
            if (verbose)
                fprintf(stderr, "not: NtNotifyChangeDirectoryFile %s: %s\n", h->path, strerror(errno));
            for (int i = 0; i < w->nwd; i++)
                free(w->wds[i].rel);
            free(w->wds);
            free(w->root);
            free(w);
            done(c, STATUS_INSUFFICIENT_RESOURCES);
            return;
        }
        w->next = watches, watches = w;
    }
    w->filter = filter;
    w->tid = c->q.tid, w->iosb = arg(c, 4), w->buf = arg(c, 5), w->len = len;
    if (w->nkept || w->overflow) {
        uint64_t info;
        uint32_t st = take(w, c->q.pid, w->buf, len, &info);
        iosb_poke(c->q.pid, w->iosb, st, info);
        port_post(c->q.pid, w->h, arg(c, 2), arg(c, 3), st, info);   /* (NT's: a packet for an at-once end too) */
        done(c, st);
        return;
    }
    if (arg(c, 1) || arg(c, 2) || !h->x[4]) {  /* (overlapped: answered now, done later) */
        if (!arg(c, 1) && !h->o)        /* (no event: the file object's own, as NT's: FindFirstChangeNotification
                                           waits on the directory's handle) */
            h->o = event_obj_new(0, 1);
        w->event = arg(c, 1) ? event_ref(c->q.pid, arg(c, 1)) : obj_get(h->o);
        if (w->event)
            event_obj_set(w->event, 0);
        w->apc = arg(c, 2), w->apcctx = arg(c, 3);
        w->waiting = 1;
        uint64_t p32 = 0;               /* (read before the block's Status, which is where its Pointer is) */
        w->iosb32 = w->iosb && wow_process(c) && !peek(c->q.pid, w->iosb, &p32, 8) && p32 && p32 < 0x100000000ull ? p32 : 0;
        if (!w->iosb32)                 /* (a 32-bit program's: its 64-bit block left as wow64 made it: nt_afd.c's keep) */
            iosb_poke(c->q.pid, w->iosb, STATUS_PENDING, 0);
        done(c, STATUS_PENDING);
    } else {
        w->c = c;
    }
}

int dirwatch_pollfd(struct pollfd *pf)
{
    if (ifd < 0 || !watches)
        return 0;
    pf->fd = ifd, pf->events = POLLIN, pf->revents = 0;
    return 1;
}

/* the host's changes: each watch on that directory keeps those its filter asks for */
void dirwatch_polled(const struct pollfd *pf)
{
    if (!(pf->revents & POLLIN))
        return;
    _Alignas(struct inotify_event) char b[8192];
    ssize_t n;
    while ((n = read(ifd, b, sizeof b)) > 0)
        for (char *p = b; p < b + n;) {
            struct inotify_event *e = (struct inotify_event *)p;
            p += sizeof *e + e->len;
            for (struct dwatch *w = watches; w; w = w->next) {
                if (e->mask & IN_Q_OVERFLOW) {
                    w->overflow = 1;
                    continue;
                }
                int i = 0;
                while (i < w->nwd && w->wds[i].wd != e->wd)
                    i++;
                if (i == w->nwd || e->mask & IN_IGNORED)
                    continue;
                if (e->mask & IN_DELETE_SELF) {
                    if (!i) {
                        w->overflow = 1;        /* (the directory itself gone) */
                    } else {                    /* (one under it: its parent tells of it) */
                        free(w->wds[i].rel);
                        w->wds[i] = w->wds[--w->nwd];
                    }
                    continue;
                }
                if (!e->len)
                    continue;
                char name[PATH_MAX];
                const char *rel = w->wds[i].rel;
                if ((size_t)snprintf(name, sizeof name, *rel ? "%s/%s" : "%s%s", rel, e->name) >= sizeof name)
                    continue;
                if (w->tree && e->mask & IN_ISDIR && e->mask & (IN_CREATE | IN_MOVED_TO))
                    wd_add(w, name);            /* (a new directory under it: watched too) */
                for (char *q = name; *q; q++)
                    if (*q == '/')
                        *q = '\\';
                uint32_t names = e->mask & IN_ISDIR ? 2 : 1;    /* FILE_NOTIFY_CHANGE_DIR_NAME, _FILE_NAME */
                uint32_t action = 0;
                if (e->mask & IN_CREATE)
                    action = w->filter & names ? 1 : 0;         /* FILE_ACTION_ADDED */
                else if (e->mask & IN_DELETE)
                    action = w->filter & names ? 2 : 0;         /* FILE_ACTION_REMOVED */
                else if (e->mask & IN_MOVED_FROM)
                    action = w->filter & names ? 4 : 0;         /* FILE_ACTION_RENAMED_OLD_NAME */
                else if (e->mask & IN_MOVED_TO)
                    action = w->filter & names ? 5 : 0;         /* FILE_ACTION_RENAMED_NEW_NAME */
                else if (e->mask & (IN_MODIFY | IN_CLOSE_WRITE))
                    action = w->filter & 0x18 ? 3 : 0;          /* (SIZE, LAST_WRITE) FILE_ACTION_MODIFIED */
                else if (e->mask & IN_ATTRIB)
                    action = w->filter & 0x164 ? 3 : 0;         /* (ATTRIBUTES, LAST_ACCESS, CREATION, SECURITY) */
                if (action)
                    keep(w, action, name);
            }
        }
    for (struct dwatch *w = watches; w; w = w->next)
        if (w->nkept || w->overflow)
            deliver(w);
}

/* a handle closed (h) or a process gone (h ~0): its watches end, a waiting call STATUS_CANCELLED; its port let go */
void dirwatch_drop(int pid, uint64_t h)
{
    for (struct fport **pp = &fports; *pp;) {
        struct fport *p = *pp;
        if (p->pid == pid && (h == ~0ull || p->h == h)) {
            *pp = p->next;
            iocp_unref(p->q);
            free(p);
        } else {
            pp = &p->next;
        }
    }
    for (struct dwatch **pp = &watches; *pp;) {
        struct dwatch *w = *pp;
        if (w->pid != pid || (h != ~0ull && w->h != h)) {
            pp = &w->next;
            continue;
        }
        finish(w, STATUS_CANCELLED, 0);
        watch_free(pp);
    }
}

/* NtCancelIoFile: a handle's waiting call cancelled (the watch stays); how many */
int dirwatch_cancel(int pid, uint64_t h)
{
    int n = 0;
    for (struct dwatch *w = watches; w; w = w->next)
        if (w->pid == pid && w->h == h && (w->c || w->waiting)) {
            finish(w, STATUS_CANCELLED, 0);
            n++;
        }
    return n;
}
