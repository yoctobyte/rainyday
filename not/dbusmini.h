/* A minimal D-Bus client (ticket 0122): enough to call a method on the session bus and wait for a signal, without
   libdbus (NOT's helpers build static). Little-endian messages only out; both endiannesses are not handled in:
   a big-endian message is refused (the bus daemon passes on what the sender wrote; every desktop's portal is
   little-endian on x86 and arm).
   Writing: struct dbw, a growing buffer; dbw_* append with D-Bus's alignment (from the message's start: the
   body starts 8-aligned, so offsets in the body work the same). Arrays: dbw_array_begin returns where the
   length goes, dbw_array_end puts it there (padding before the first element not counted).
   Reading: struct dbr over one message's body, dbr_* with bounds checks (a short or bad body: ok cleared). */
#ifndef NOT_DBUSMINI_H
#define NOT_DBUSMINI_H
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

struct dbw { uint8_t *b; size_t n, room; int ok; };

static void dbw_need(struct dbw *w, size_t k)
{
    if (!w->ok || w->n + k <= w->room)
        return;
    size_t r = w->room ? w->room * 2 : 256;
    while (r < w->n + k)
        r *= 2;
    uint8_t *nb = realloc(w->b, r);
    if (!nb) {
        w->ok = 0;
        return;
    }
    w->b = nb, w->room = r;
}

static void dbw_align(struct dbw *w, size_t a)
{
    while (w->ok && w->n % a) {
        dbw_need(w, 1);
        if (w->ok)
            w->b[w->n++] = 0;
    }
}

static void dbw_bytes(struct dbw *w, const void *p, size_t k)
{
    dbw_need(w, k);
    if (w->ok)
        memcpy(w->b + w->n, p, k), w->n += k;
}

static void dbw_u8(struct dbw *w, uint8_t v) { dbw_bytes(w, &v, 1); }
static void dbw_u32(struct dbw *w, uint32_t v) { dbw_align(w, 4); dbw_bytes(w, &v, 4); }
static void dbw_bool(struct dbw *w, int v) { dbw_u32(w, v ? 1 : 0); }

static void dbw_str(struct dbw *w, const char *s)       /* s, o */
{
    uint32_t k = (uint32_t)strlen(s);
    dbw_u32(w, k);
    dbw_bytes(w, s, k + 1);
}

static void dbw_sig(struct dbw *w, const char *s)       /* g */
{
    dbw_u8(w, (uint8_t)strlen(s));
    dbw_bytes(w, s, strlen(s) + 1);
}

/* an array: where its length goes; elem_align the elements' (padding to it written now, not counted) */
static size_t dbw_array_begin(struct dbw *w, size_t elem_align)
{
    dbw_u32(w, 0);
    size_t at = w->n - 4;
    dbw_align(w, elem_align);
    return at;
}

static void dbw_array_end(struct dbw *w, size_t at, size_t elem_align)
{
    if (!w->ok)
        return;
    size_t start = at + 4;
    while (start % elem_align)
        start++;
    uint32_t k = (uint32_t)(w->n - start);
    memcpy(w->b + at, &k, 4);
}

static void dbw_ay(struct dbw *w, const char *s)        /* ay: a path, its 0 included (the portal's way) */
{
    size_t at = dbw_array_begin(w, 1);
    dbw_bytes(w, s, strlen(s) + 1);
    dbw_array_end(w, at, 1);
}

/* a{sv}'s entries: dbw_dict_key then the variant's signature and value */
static void dbw_dict_key(struct dbw *w, const char *key, const char *vsig)
{
    dbw_align(w, 8);
    dbw_str(w, key);
    dbw_sig(w, vsig);
}

struct dbr { const uint8_t *b; size_t n, at; int ok; };

static int dbr_align(struct dbr *r, size_t a)
{
    while (r->ok && r->at % a) {
        if (r->at >= r->n)
            r->ok = 0;
        else
            r->at++;
    }
    return r->ok;
}

static uint32_t dbr_u32(struct dbr *r)
{
    uint32_t v = 0;
    if (!dbr_align(r, 4) || r->at + 4 > r->n) {
        r->ok = 0;
        return 0;
    }
    memcpy(&v, r->b + r->at, 4);
    r->at += 4;
    return v;
}

static uint8_t dbr_u8(struct dbr *r)
{
    if (!r->ok || r->at >= r->n) {
        r->ok = 0;
        return 0;
    }
    return r->b[r->at++];
}

static const char *dbr_str(struct dbr *r)               /* s, o: in place (its 0 checked) */
{
    uint32_t k = dbr_u32(r);
    if (!r->ok || r->at + (size_t)k + 1 > r->n || r->b[r->at + k]) {
        r->ok = 0;
        return "";
    }
    const char *s = (const char *)r->b + r->at;
    r->at += k + 1;
    return s;
}

static const char *dbr_sig(struct dbr *r)               /* g */
{
    uint8_t k = dbr_u8(r);
    if (!r->ok || r->at + (size_t)k + 1 > r->n || r->b[r->at + k]) {
        r->ok = 0;
        return "";
    }
    const char *s = (const char *)r->b + r->at;
    r->at += k + 1;
    return s;
}

/* past one complete type in a signature; 0: a bad one */
static const char *dbsig_next(const char *s)
{
    if (!s || !*s)
        return 0;
    if (*s == 'a')
        return dbsig_next(s + 1);
    if (*s == '(' || *s == '{') {
        char close = *s == '(' ? ')' : '}';
        s++;
        while (s && *s && *s != close)
            s = dbsig_next(s);
        return s && *s == close ? s + 1 : 0;
    }
    return s + 1;
}

/* skip one value of the single complete type at *sig (it advanced past it); 0: not one we know */
static int dbr_skip(struct dbr *r, const char **sig)
{
    char c = *(*sig)++;
    switch (c) {
    case 'y': dbr_u8(r); return r->ok;
    case 'b': case 'u': case 'i': dbr_u32(r); return r->ok;
    case 'n': case 'q':
        if (!dbr_align(r, 2) || r->at + 2 > r->n)
            return r->ok = 0;
        r->at += 2;
        return 1;
    case 'x': case 't': case 'd':
        if (!dbr_align(r, 8) || r->at + 8 > r->n)
            return r->ok = 0;
        r->at += 8;
        return 1;
    case 's': case 'o': dbr_str(r); return r->ok;
    case 'g': dbr_sig(r); return r->ok;
    case 'v': {
        const char *vs = dbr_sig(r);
        return r->ok && dbr_skip(r, &vs) && !*vs;
    }
    case 'a': {
        uint32_t k = dbr_u32(r);
        char e = **sig;
        dbr_align(r, e == 'x' || e == 't' || e == 'd' || e == '(' || e == '{' ? 8 : e == 'n' || e == 'q' ? 2 :
                     e == 'y' || e == 'g' || e == 'v' ? 1 : 4);
        if (!r->ok || r->at + k > r->n)
            return r->ok = 0;
        r->at += k;                     /* (its contents skipped by its length) */
        *sig = dbsig_next(*sig);
        if (!*sig)
            return r->ok = 0;
        return 1;
    }
    case '(': case '{':
        dbr_align(r, 8);
        while (r->ok && **sig != ')' && **sig != '}')
            if (!dbr_skip(r, sig))
                return 0;
        if (!**sig)
            return r->ok = 0;
        (*sig)++;
        return r->ok;
    }
    return r->ok = 0;
}

/* ---- the connection ---- */

struct dbus { int fd; uint32_t serial; char name[128]; uint8_t *in; size_t inlen; };

/* the session bus (DBUS_SESSION_BUS_ADDRESS: unix:path= or unix:abstract=; else /run/user/UID/bus), authenticated
   (EXTERNAL, our uid); -1: none */
static int dbus_sock(void)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    socklen_t al = 0;
    const char *e = getenv("DBUS_SESSION_BUS_ADDRESS");
    char def[64];
    if (!e || !*e) {
        snprintf(def, sizeof def, "unix:path=/run/user/%u/bus", (unsigned)getuid());
        e = def;
    }
    for (const char *t = e; t && *t; t = strchr(t, ';') ? strchr(t, ';') + 1 : 0) {   /* (the first unix one) */
        if (strncmp(t, "unix:", 5))
            continue;
        const char *p = strstr(t, "path="), *ab = strstr(t, "abstract=");
        const char *end = strchr(t, ';');
        int abs = 0;
        if (ab && (!end || ab < end) && (!p || ab < p))
            p = ab + 9, abs = 1;
        else if (p && (!end || p < end))
            p += 5;
        else
            continue;
        size_t k = strcspn(p, ",;");
        if (k + 1 + abs >= sizeof a.sun_path)
            continue;
        memcpy(a.sun_path + abs, p, k);
        al = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + abs + k + !abs);
        break;
    }
    if (!al)
        return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    if (connect(fd, (struct sockaddr *)&a, al) < 0) {
        close(fd);
        return -1;
    }
    char m[64], hex[32] = "";
    char uid[16];
    snprintf(uid, sizeof uid, "%u", (unsigned)getuid());
    for (size_t i = 0; uid[i]; i++)
        snprintf(hex + 2 * i, 3, "%02x", (unsigned char)uid[i]);
    int k = snprintf(m, sizeof m, "%cAUTH EXTERNAL %s\r\n", 0, hex);
    char reply[256];
    size_t got = 0;
    if (write(fd, m, (size_t)k) != k)
        goto bad;
    while (got < sizeof reply - 1 && (got < 2 || memcmp(reply + got - 2, "\r\n", 2))) {
        ssize_t n = read(fd, reply + got, 1);
        if (n <= 0)
            goto bad;
        got++;
    }
    reply[got] = 0;
    if (strncmp(reply, "OK ", 3))
        goto bad;
    if (write(fd, "BEGIN\r\n", 7) != 7)
        goto bad;
    return fd;
bad:
    close(fd);
    return -1;
}

/* a method call's message: its header (fields path, interface, member, destination, signature), then body */
static int dbus_send(struct dbus *d, const char *dest, const char *path, const char *iface, const char *member,
                     const char *sig, const struct dbw *body, uint32_t *serial)
{
    struct dbw w = { 0, 0, 0, 1 };
    uint32_t s = ++d->serial;
    dbw_u8(&w, 'l'), dbw_u8(&w, 1 /* METHOD_CALL */), dbw_u8(&w, 0), dbw_u8(&w, 1);
    dbw_u32(&w, body ? (uint32_t)body->n : 0);
    dbw_u32(&w, s);
    size_t at = dbw_array_begin(&w, 8);
    struct { uint8_t code; const char *sig, *val; } f[] = {
        { 1, "o", path }, { 2, "s", iface }, { 3, "s", member }, { 6, "s", dest }, { 8, "g", sig },
    };
    for (size_t i = 0; i < sizeof f / sizeof f[0]; i++) {
        if (!f[i].val || (f[i].code == 8 && !*f[i].val))
            continue;
        dbw_align(&w, 8);
        dbw_u8(&w, f[i].code);
        dbw_sig(&w, f[i].sig);
        if (f[i].code == 8)
            dbw_sig(&w, f[i].val);
        else
            dbw_str(&w, f[i].val);
    }
    dbw_array_end(&w, at, 8);
    dbw_align(&w, 8);
    if (body)
        dbw_bytes(&w, body->b, body->n);
    int ok = w.ok;
    for (size_t off = 0; ok && off < w.n;) {
        ssize_t n = write(d->fd, w.b + off, w.n - off);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            ok = 0;
        else
            off += (size_t)n;
    }
    free(w.b);
    if (serial)
        *serial = s;
    return ok ? 0 : -1;
}

/* one message read: its type, reply serial, path, member, error name, signature; body (in d->in, valid until the
   next read). -1: the bus gone or a message we can't read */
struct dbmsg { int type; uint32_t reply_to; const char *path, *member, *error, *sig; struct dbr body; };

static int dbus_read_all(int fd, uint8_t *p, size_t k)
{
    while (k) {
        ssize_t n = read(fd, p, k);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        p += n, k -= (size_t)n;
    }
    return 0;
}

static int dbus_read(struct dbus *d, struct dbmsg *m)
{
    uint8_t h[16];
    if (dbus_read_all(d->fd, h, 16) || h[0] != 'l')
        return -1;
    uint32_t blen, flen;
    memcpy(&blen, h + 4, 4);
    memcpy(&flen, h + 12, 4);
    if (blen > (64u << 20) || flen > (1u << 20))
        return -1;
    size_t fpad = (16 + flen + 7) / 8 * 8 - 16, total = 16 + fpad + blen;
    uint8_t *b = realloc(d->in, total);
    if (!b)
        return -1;
    d->in = b, d->inlen = total;
    memcpy(b, h, 16);
    if (dbus_read_all(d->fd, b + 16, total - 16))
        return -1;
    memset(m, 0, sizeof *m);
    m->type = h[1];
    m->path = m->member = m->error = m->sig = "";
    struct dbr r = { b, 16 + flen, 16, 1 };
    while (r.ok && r.at < 16 + flen) {
        if (!dbr_align(&r, 8) || r.at >= 16 + flen)
            break;
        uint8_t code = dbr_u8(&r);
        const char *vs = dbr_sig(&r);
        if (code == 5 && !strcmp(vs, "u"))
            m->reply_to = dbr_u32(&r);
        else if ((code == 1 || code == 3 || code == 4) && (!strcmp(vs, "o") || !strcmp(vs, "s"))) {
            const char *s = dbr_str(&r);
            *(code == 1 ? &m->path : code == 3 ? &m->member : &m->error) = s;
        } else if (code == 8 && !strcmp(vs, "g"))
            m->sig = dbr_sig(&r);
        else if (!dbr_skip(&r, &vs) || *vs)
            return -1;
    }
    if (!r.ok)
        return -1;
    m->body = (struct dbr){ b + 16 + fpad, blen, 0, 1 };
    /* (the body's offsets from its own start: it starts 8-aligned in the message, so the alignment holds) */
    return 0;
}

/* a call and its reply (other messages before it dropped: call this before any signal is awaited); its type
   2 method return, 3 error; -1 the bus gone */
static int dbus_call(struct dbus *d, const char *dest, const char *path, const char *iface, const char *member,
                     const char *sig, const struct dbw *body, struct dbmsg *reply)
{
    uint32_t s;
    if (dbus_send(d, dest, path, iface, member, sig, body, &s))
        return -1;
    for (;;) {
        if (dbus_read(d, reply))
            return -1;
        if ((reply->type == 2 || reply->type == 3) && reply->reply_to == s)
            return reply->type;
    }
}

static int dbus_open(struct dbus *d)
{
    memset(d, 0, sizeof *d);
    d->fd = dbus_sock();
    if (d->fd < 0)
        return -1;
    struct dbmsg m;
    if (dbus_call(d, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "Hello", "", 0,
                  &m) != 2) {
        close(d->fd);
        return -1;
    }
    snprintf(d->name, sizeof d->name, "%s", dbr_str(&m.body));
    return 0;
}

static void dbus_close(struct dbus *d)
{
    if (d->fd >= 0)
        close(d->fd);
    free(d->in);
    d->fd = -1, d->in = 0;
}
#endif
