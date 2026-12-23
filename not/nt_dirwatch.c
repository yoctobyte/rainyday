/* NtNotifyChangeDirectoryFile (ReadDirectoryChangesW, FindFirstChangeNotification): a directory's changes, from
   the host's inotify.

   NtNotifyChangeDirectoryFile(dir, event, apc, apc context, IOSB, buffer, length, filter, subtree): the first call
   on a handle starts its watch; from then on its changes are kept for it between calls, as NT's are. A call with
   changes kept is answered at once with them (FILE_NOTIFY_INFORMATION records); one without waits for the next:
   a synchronous handle's call is held (FILE_SYNCHRONOUS_IO_*, no event or APC), any other answered STATUS_PENDING
   and its IOSB, event (none given: the handle's own, which waits then see) and APC done when they come. More than the caller's buffer holds: STATUS_NOTIFY_ENUM_DIR, nothing (the
   program reads the directory again), as NT's. Not done: the subtree (only the directory's own entries: inotify
   watches one directory), a completion port's packet. The handle closed or NtCancelIoFile: STATUS_CANCELLED. */

#include <errno.h>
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
    int pid, tid, wd, overflow;
    uint64_t h;
    uint32_t filter;
    uint8_t *kept;                      /* FILE_NOTIFY_INFORMATION records, each NextEntryOffset 0 for now */
    uint32_t nkept, last;               /* (bytes; the last record's offset) */
    struct call *c;                     /* a synchronous caller held */
    int waiting;                        /* (an overlapped call's: iosb, buf, len, event, apc) */
    uint64_t iosb, buf, apc, apcctx;
    uint32_t len;
    struct obj *event;
} *watches;

static int ifd = -1;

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
            iosb_poke(w->pid, w->iosb, st, info);
            if (w->event)
                event_obj_set(w->event, 1);
            if (w->apc)
                apc_queue(w->pid, w->tid, w->apc, w->apcctx, w->iosb, 0);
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
    int shared = 0;
    for (struct dwatch *o = watches; o; o = o->next)
        shared |= o->wd == w->wd;
    if (!shared && ifd >= 0)
        inotify_rm_watch(ifd, w->wd);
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
        int wd = inotify_add_watch(ifd, h->path, IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_MODIFY |
                                                 IN_ATTRIB | IN_CLOSE_WRITE | IN_DELETE_SELF | IN_ONLYDIR);
        if (wd < 0 || !(w = calloc(1, sizeof *w))) {
            if (verbose)
                fprintf(stderr, "not: NtNotifyChangeDirectoryFile %s: %s\n", h->path, strerror(errno));
            done(c, STATUS_INSUFFICIENT_RESOURCES);
            return;
        }
        w->pid = c->q.pid, w->h = arg(c, 0), w->wd = wd;
        w->next = watches, watches = w;
    }
    w->filter = filter;
    w->tid = c->q.tid, w->iosb = arg(c, 4), w->buf = arg(c, 5), w->len = len;
    if (w->nkept || w->overflow) {
        uint64_t info;
        uint32_t st = take(w, c->q.pid, w->buf, len, &info);
        iosb_poke(c->q.pid, w->iosb, st, info);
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
                if (w->wd != e->wd && !(e->mask & IN_Q_OVERFLOW))
                    continue;
                if (e->mask & (IN_Q_OVERFLOW | IN_DELETE_SELF)) {
                    w->overflow = 1;
                    continue;
                }
                if (!e->len)
                    continue;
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
                    keep(w, action, e->name);
            }
        }
    for (struct dwatch *w = watches; w; w = w->next)
        if (w->nkept || w->overflow)
            deliver(w);
}

/* a handle closed (h) or a process gone (h ~0): its watches end, a waiting call STATUS_CANCELLED */
void dirwatch_drop(int pid, uint64_t h)
{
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
