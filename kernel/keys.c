/* Rainyday: key retention, after Linux's keyrings (keyrings(7), keyctl(2),
   add_key(2), request_key(2)); the unit CONFIG_KEYS.

   A key: a serial number, a type ("keyring", "user", "logon"), a
   description, an owner (uid, gid), a permission word (possessor, user,
   group, other: a byte each of VIEW 1, READ 2, WRITE 4, SEARCH 8, LINK
   0x10, SETATTR 0x20), an optional expiry; a user or logon key holds up to
   32767 bytes (a logon key's are never read back), a keyring holds links
   to other keys. A process reaches keys through its keyrings: the thread
   keyring (its own, not inherited, dropped at exec), the process keyring
   (its process's: the first thread's here; not inherited by fork, dropped
   at exec), the session keyring (inherited by fork and clone, kept across
   exec), and its uid's user and user-session keyrings (made on first use,
   kept for the uid). What is reachable from its own keyrings through
   keyrings it may search is "possessed", and gets the possessor's rights
   besides the user's, group's or other's.

   Not here: request_key's upcall (/sbin/request-key: a key not found is
   ENOKEY; asked with callout info, a negative key is left for 60 s, as
   Linux's when that program fails), the instantiation calls, the asymmetric, encrypted, trusted
   and big_key types, persistent keyrings, the group keyring, /proc/keys,
   key watches, restrictions by a key type (reject-all is). Keyrings are never linked into a cycle
   (EDEADLK), so a key's last reference lets it go, and what it linked,
   without recursion (a list of the dead). Quotas as Linux's defaults:
   200 keys and 20000 bytes a uid but root's; 8192 keys in all.

   Everything runs under the big lock, without sleeping, but for the
   copies to and from user memory: those are done before a key is looked
   up, or with a reference held. */
#include <stdint.h>
#include "keys.h"
#include "proc.h"
#include "cred.h"
#include "errno.h"
#include "kprintf.h"
#include "mm.h"
#include "random.h"
#include "uaccess.h"
#include "lib/string.h"
#include "kmalloc.h"

#define KT_KEYRING 1
#define KT_USER    2
#define KT_LOGON   3

#define KF_REVOKED 1
#define KF_INVALID 2
#define KF_REJECT_ALL 8                /* KEYCTL_RESTRICT_KEYRING's reject-all: no more links into it */
#define KF_NEGATIVE 4                  /* request_key's for one not found: ENOKEY to its users till it expires */

#define KP_VIEW    0x01
#define KP_READ    0x02
#define KP_WRITE   0x04
#define KP_SEARCH  0x08
#define KP_LINK    0x10
#define KP_SETATTR 0x20
#define KP_ALL     0x3f
#define POS(x)     ((uint32_t)(x) << 24)
#define USR(x)     ((uint32_t)(x) << 16)

#define DESC_MAX     255                /* (Linux's is 4095; systemd's and PAM's are short) */
#define PAYLOAD_MAX  32767              /* a user key's, as Linux's */
#define RING_MAX     256                /* links in one keyring (more: ENFILE) */
#define SEARCH_DEPTH 6                  /* keyrings nested, as Linux's KEYRING_SEARCH_MAX_DEPTH */
#define KEYS_MAX     8192
/* the quotas: a uid's keys and bytes, root's (/proc/sys/kernel/keys:
   maxkeys, maxbytes, root_maxkeys, root_maxbytes; root sets them) */
static int key_lim[4] = { 200, 20000, 1000000, 25000000 };
#define LIM_KEYS(uid)  key_lim[(uid) ? 0 : 2]
#define LIM_BYTES(uid) key_lim[(uid) ? 1 : 3]

struct key {
    struct key *next;                   /* all keys */
    int32_t serial;
    uint8_t type, flags;
    int refs;                           /* links to it, processes' keyrings, users' */
    uint32_t uid, gid, perm;
    uint64_t expiry;                    /* the tick it expires at; 0: never */
    uint32_t len;                       /* payload bytes, or links */
    uint8_t *data;                      /* the payload; a keyring's: struct key *[RING_MAX] */
    char desc[DESC_MAX + 1];
};

/* a process's keyrings (struct proc's keys: made when first wanted) */
struct keyset {
    struct key *thread, *process, *session;
    int reqkey_def;
};

/* a uid's keyrings and what it holds */
struct kuser {
    struct kuser *next;
    uint32_t uid;
    int nkeys;
    uint32_t nbytes;
    struct key *user, *user_session;
    struct key *persistent;             /* _persistent.N (KEYCTL_GET_PERSISTENT), held here */
};

static struct key *keys;
static struct kuser *kusers;
static int nkeys_all;

static const char *type_name(int t)
{
    return t == KT_KEYRING ? "keyring" : t == KT_USER ? "user" : "logon";
}

static struct kuser *kuser_of(uint32_t uid, int make)
{
    for (struct kuser *u = kusers; u; u = u->next)
        if (u->uid == uid)
            return u;
    if (!make)
        return 0;
    struct kuser *u = kmalloc(sizeof *u);
    if (!u)
        return 0;
    memset(u, 0, sizeof *u);
    u->uid = uid;
    u->next = kusers;
    kusers = u;
    return u;
}

/* room for one more key of n bytes, charged to uid; 0 or -EDQUOT/-ENOMEM */
static int quota_take(uint32_t uid, uint32_t n)
{
    struct kuser *u = kuser_of(uid, 1);
    if (!u)
        return -ENOMEM;
    if (nkeys_all >= KEYS_MAX)
        return -EDQUOT;
    if (u->nkeys + 1 > LIM_KEYS(uid) || u->nbytes + n > (uint64_t)LIM_BYTES(uid))
        return -EDQUOT;
    u->nkeys++;
    u->nbytes += n;
    nkeys_all++;
    return 0;
}

static void quota_give(uint32_t uid, uint32_t n)
{
    struct kuser *u = kuser_of(uid, 0);
    if (u) {
        u->nkeys--;
        u->nbytes -= n;
    }
    nkeys_all--;
}

/* what a key costs its owner: its description and payload (Linux's) */
static uint32_t key_cost(const struct key *k)
{
    return (uint32_t)strlen(k->desc) + 1 + (k->type == KT_KEYRING ? 0 : k->len);
}

static struct key *key_find(int32_t serial)
{
    for (struct key *k = keys; k; k = k->next)
        if (k->serial == serial)
            return k;
    return 0;
}

static struct key *key_new(int type, const char *desc, uint32_t uid, uint32_t gid, uint32_t perm, int *err)
{
    size_t dl = strlen(desc);
    if ((*err = quota_take(uid, (uint32_t)dl + 1)) < 0)
        return 0;
    struct key *k = kmalloc(sizeof *k);
    uint8_t *ring = type == KT_KEYRING ? kmalloc(RING_MAX * sizeof(struct key *)) : 0;
    if (!k || (type == KT_KEYRING && !ring)) {
        kfree(k);
        kfree(ring);
        quota_give(uid, (uint32_t)dl + 1);
        *err = -ENOMEM;
        return 0;
    }
    memset(k, 0, sizeof *k);
    k->type = (uint8_t)type;
    k->refs = 1;
    k->uid = uid;
    k->gid = gid;
    k->perm = perm;
    k->data = ring;
    memcpy(k->desc, desc, dl + 1);
    do {                                /* (a positive serial no other has: Linux's are random too) */
        uint32_t r;
        random_bytes(&r, sizeof r);
        k->serial = (int32_t)(r & 0x7FFFFFFF);
    } while (k->serial < 3 || key_find(k->serial));
    k->next = keys;
    keys = k;
    return k;
}

static void key_get(struct key *k)
{
    if (k)
        k->refs++;
}

/* a reference let go; a key with none left goes, and its links with it
   (a list of the dead, not recursion: keyrings may nest) */
static void key_put(struct key *k)
{
    struct key *dead = 0;
    if (k && --k->refs == 0) {
        k->expiry = (uint64_t)(uintptr_t)dead;     /* (the dead list threads through expiry) */
        dead = k;
    }
    while (dead) {
        struct key *d = dead;
        dead = (struct key *)(uintptr_t)d->expiry;
        for (struct key **pp = &keys; *pp; pp = &(*pp)->next)
            if (*pp == d) {
                *pp = d->next;
                break;
            }
        quota_give(d->uid, key_cost(d));
        if (d->type == KT_KEYRING) {
            struct key **l = (struct key **)d->data;
            for (uint32_t i = 0; i < d->len; i++)
                if (--l[i]->refs == 0) {
                    l[i]->expiry = (uint64_t)(uintptr_t)dead;
                    dead = l[i];
                }
        } else if (d->data) {
            memset(d->data, 0, d->len);     /* (secrets do not linger in freed memory) */
        }
        kfree(d->data);
        memset(d, 0, sizeof *d);
        kfree(d);
    }
}

static int expired(const struct key *k)
{
    return k->expiry && ticks >= k->expiry;
}

static int is_member(uint32_t gid)
{
    struct proc *p = current;
    if (p->fsgid == gid)
        return 1;
    for (int i = 0; i < p->ngroups; i++)
        if (p->groups[i] == gid)
            return 1;
    return 0;
}

/* the rights the caller has on k, possessed or not */
static uint32_t rights(const struct key *k, int possessed)
{
    struct proc *p = current;
    uint32_t r = possessed ? (k->perm >> 24) & KP_ALL : 0;
    if (k->uid == p->fsuid)
        r |= (k->perm >> 16) & KP_ALL;
    else if (is_member(k->gid))
        r |= (k->perm >> 8) & KP_ALL;
    else
        r |= k->perm & KP_ALL;
    return r;
}

static struct keyset *keyset_of(struct proc *p, int make)
{
    if (!p->keys && make) {
        struct keyset *s = kmalloc(sizeof *s);
        if (s) {
            memset(s, 0, sizeof *s);
            p->keys = s;
        }
    }
    return p->keys;
}

/* is k reachable from ring through keyrings the caller may search (they
   possessed on the way)? */
static int reaches(struct key *ring, struct key *k, int depth)
{
    if (!ring)
        return 0;
    if (ring == k)
        return 1;
    if (ring->type != KT_KEYRING || depth > SEARCH_DEPTH || (ring->flags & (KF_REVOKED | KF_INVALID)) ||
        expired(ring) || !(rights(ring, 1) & KP_SEARCH))
        return 0;
    struct key **l = (struct key **)ring->data;
    for (uint32_t i = 0; i < ring->len; i++)
        if (reaches(l[i], k, depth + 1))
            return 1;
    return 0;
}

static struct kuser *my_kuser(void);

/* the caller's keyrings to search from: thread, process, then the session
   keyring or, without one, its user-session keyring */
static int my_rings(struct key **out)
{
    struct proc *p = current, *l = proc_leader(current);
    int n = 0;
    if (p->keys && p->keys->thread)
        out[n++] = p->keys->thread;
    if (l->keys && l->keys->process)
        out[n++] = l->keys->process;
    if (p->keys && p->keys->session)
        out[n++] = p->keys->session;
    else {
        struct kuser *u = my_kuser();
        if (u && u->user_session)
            out[n++] = u->user_session;
    }
    return n;
}

static int possessed(struct key *k)
{
    struct key *r[3];
    int n = my_rings(r);
    for (int i = 0; i < n; i++)
        if (reaches(r[i], k, 0))
            return 1;
    return 0;
}

/* may the caller do need to k? 0, or the error */
static int check(struct key *k, uint32_t need)
{
    if (k->flags & KF_INVALID)
        return -ENOKEY;
    if ((rights(k, possessed(k)) & need) != need)
        return -EACCES;
    return 0;
}

static int usable(struct key *k)
{
    if (k->flags & KF_REVOKED)
        return -EKEYREVOKED;
    if (expired(k))
        return -EKEYEXPIRED;
    return 0;
}

/* a link from ring to k, replacing one of the same type and description;
   a keyring linked so that it would contain itself: EDEADLK */
static int ring_link(struct key *ring, struct key *k)
{
    if (ring->type != KT_KEYRING)
        return -ENOTDIR;
    if (ring->flags & KF_REJECT_ALL)
        return -EPERM;
    if (k->type == KT_KEYRING) {
        /* (any path from k down to ring: a cycle; looked for without the
           permission test, through everything k holds) */
        struct key *stack[64];
        int n = 0;
        stack[n++] = k;
        int steps = 0;
        while (n) {
            struct key *x = stack[--n];
            if (x == ring)
                return -EDEADLK;
            if (x->type != KT_KEYRING)
                continue;
            if (++steps > 4096)
                return -ELOOP;
            struct key **l = (struct key **)x->data;
            for (uint32_t i = 0; i < x->len; i++)
                if (l[i]->type == KT_KEYRING) {
                    if (n == 64)
                        return -ELOOP;  /* (nested too deep to look through) */
                    stack[n++] = l[i];
                }
        }
    }
    struct key **l = (struct key **)ring->data;
    for (uint32_t i = 0; i < ring->len; i++)
        if (l[i] == k || (l[i]->type == k->type && strcmp(l[i]->desc, k->desc) == 0)) {
            if (l[i] != k) {
                struct key *old = l[i];
                key_get(k);
                l[i] = k;
                key_put(old);
            }
            return 0;
        }
    if (ring->len >= RING_MAX)
        return -ENFILE;
    key_get(k);
    l[ring->len++] = k;
    return 0;
}

static int ring_unlink(struct key *ring, struct key *k)
{
    if (ring->type != KT_KEYRING)
        return -ENOTDIR;
    struct key **l = (struct key **)ring->data;
    for (uint32_t i = 0; i < ring->len; i++)
        if (l[i] == k) {
            l[i] = l[--ring->len];
            key_put(k);
            return 0;
        }
    return -ENOENT;
}

static void ring_clear(struct key *ring)
{
    struct key **l = (struct key **)ring->data;
    while (ring->len) {
        struct key *k = l[--ring->len];
        key_put(k);
    }
}

static struct key *new_keyring(const char *desc, uint32_t uid, uint32_t gid, uint32_t perm, int *err)
{
    return key_new(KT_KEYRING, desc, uid, gid, perm, err);
}

/* the caller's uid's keyrings, made on first use: _uid.N, and _uid_ses.N
   linking it */
static struct kuser *my_kuser(void)
{
    struct proc *p = current;
    struct kuser *u = kuser_of(p->uid, 1);
    if (!u || (u->user && u->user_session))
        return u;
    char d[32];
    int err;
    if (!u->user) {
        ksnprintf(d, sizeof d, "_uid.%u", p->uid);
        u->user = new_keyring(d, p->uid, (uint32_t)-1, POS(KP_ALL) | USR(KP_ALL), &err);
    }
    if (u->user && !u->user_session) {
        ksnprintf(d, sizeof d, "_uid_ses.%u", p->uid);
        u->user_session = new_keyring(d, p->uid, (uint32_t)-1, POS(KP_ALL) | USR(KP_ALL), &err);
        if (u->user_session)
            ring_link(u->user_session, u->user);
    }
    return u;
}

/* the caller's session keyring set to k (a reference of its own) */
static void install_session(struct proc *p, struct key *k)
{
    struct keyset *s = keyset_of(p, 1);
    if (!s)
        return;
    key_get(k);
    key_put(s->session);
    s->session = k;
}

#define SESSION_PERM (POS(KP_ALL) | USR(KP_VIEW | KP_READ | KP_LINK))

/* a key named by serial number or one of the KEY_SPEC_ values, with a
   reference; create: the caller's own keyrings made if missing */
static struct key *lookup(int32_t id, int create, int *err)
{
    struct proc *p = current, *l = proc_leader(current);
    struct key *k = 0;
    *err = -ENOKEY;
    switch (id) {
    case -1:                            /* KEY_SPEC_THREAD_KEYRING */
        if (!(p->keys && p->keys->thread) && create) {
            struct keyset *s = keyset_of(p, 1);
            if (!s) {
                *err = -ENOMEM;
                return 0;
            }
            s->thread = new_keyring("_tid", p->fsuid, p->fsgid, POS(KP_ALL) | USR(KP_VIEW), err);
        }
        k = p->keys ? p->keys->thread : 0;
        break;
    case -2:                            /* KEY_SPEC_PROCESS_KEYRING */
        if (!(l->keys && l->keys->process) && create) {
            struct keyset *s = keyset_of(l, 1);
            if (!s) {
                *err = -ENOMEM;
                return 0;
            }
            s->process = new_keyring("_pid", p->fsuid, p->fsgid, POS(KP_ALL) | USR(KP_VIEW), err);
        }
        k = l->keys ? l->keys->process : 0;
        break;
    case -3:                            /* KEY_SPEC_SESSION_KEYRING */
        if (!(p->keys && p->keys->session)) {
            /* none: a new one if it is to be changed, else the user-session keyring joined */
            struct key *n = 0;
            if (create)
                n = new_keyring("_ses", p->fsuid, p->fsgid, SESSION_PERM, err);
            else {
                struct kuser *u = my_kuser();
                n = u ? u->user_session : 0;
                key_get(n);
            }
            if (!n)
                return 0;
            install_session(p, n);
            key_put(n);
        }
        k = p->keys ? p->keys->session : 0;
        break;
    case -4:                            /* KEY_SPEC_USER_KEYRING */
    case -5: {                          /* KEY_SPEC_USER_SESSION_KEYRING */
        struct kuser *u = my_kuser();
        k = u ? (id == -4 ? u->user : u->user_session) : 0;
        if (!k)
            *err = -ENOMEM;
        break;
    }
    case -6:                            /* KEY_SPEC_GROUP_KEYRING: not in Linux either */
        *err = -EINVAL;
        return 0;
    default:
        if (id <= 0) {
            *err = id < -8 ? -EINVAL : -ENOKEY;
            return 0;
        }
        k = key_find(id);
        if (k && (k->flags & KF_INVALID))
            k = 0;
        break;
    }
    if (!k)
        return 0;
    key_get(k);
    *err = 0;
    return k;
}

/* a name from user memory (type or description): its length, or -errno */
static long user_str(uint64_t u, char *buf, size_t size, int empty_ok)
{
    long n = strncpy_from_user(buf, u, size);
    if (n < 0)
        return n;
    if ((size_t)n >= size)
        return -EINVAL;                 /* (too long) */
    if (n == 0 && !empty_ok)
        return -EINVAL;
    buf[n] = 0;
    return n;
}

static int type_of(const char *t)
{
    if (t[0] == '.')
        return -EPERM;                  /* (the kernel's own types) */
    if (strcmp(t, "keyring") == 0)
        return KT_KEYRING;
    if (strcmp(t, "user") == 0)
        return KT_USER;
    if (strcmp(t, "logon") == 0)
        return KT_LOGON;
    return -ENODEV;
}

/* a user or logon key's payload replaced (data: the caller's copy, taken) */
static int set_payload(struct key *k, uint8_t *data, uint32_t len)
{
    uint32_t old = k->len;
    struct kuser *u = kuser_of(k->uid, 0);
    if (u && u->nbytes - old + len > (uint64_t)LIM_BYTES(k->uid))
        return -EDQUOT;
    if (u)
        u->nbytes = u->nbytes - old + len;
    if (k->data)
        memset(k->data, 0, k->len);
    kfree(k->data);
    k->data = data;
    k->len = len;
    return 0;
}

/* a payload from user memory: 0 bytes allowed; *out kmalloc'd (or 0) */
static long take_payload(uint64_t u, uint64_t n, uint8_t **out)
{
    *out = 0;
    if (n > PAYLOAD_MAX)
        return n > (1u << 20) ? -E2BIG : -EINVAL;
    if (!n)
        return 0;
    if (!u)
        return -EFAULT;
    uint8_t *b = kmalloc(n);
    if (!b)
        return -ENOMEM;
    if (copy_from_user(b, u, n)) {
        kfree(b);
        return -EFAULT;
    }
    *out = b;
    return 0;
}

long sys_add_key(uint64_t utype, uint64_t udesc, uint64_t upayload, uint64_t plen, int32_t ringid)
{
    char t[33], d[DESC_MAX + 1];
    long r;
    if ((r = user_str(utype, t, sizeof t, 0)) < 0)
        return r;
    int type = type_of(t);
    if (type < 0)
        return type;
    if (!udesc)
        return -EINVAL;
    if ((r = user_str(udesc, d, sizeof d, 0)) < 0)
        return r;
    if (type == KT_LOGON) {
        const char *c = d;
        while (*c && *c != ':')
            c++;
        if (!*c || c == d)
            return -EINVAL;             /* ("service:name", as Linux's logon keys) */
    }
    uint8_t *data = 0;
    if (type == KT_KEYRING) {
        if (plen)
            return -EINVAL;             /* (a pointer with plen 0 is fine: Linux's keyring_preparse looks at the length) */
    } else {
        if (plen == 0)
            return -EINVAL;             /* (Linux's user keys hold at least a byte) */
        if ((r = take_payload(upayload, plen, &data)) < 0)
            return r;
    }
    int err;
    struct key *ring = lookup(ringid, 1, &err);
    if (!ring) {
        kfree(data);
        return err;
    }
    if (ring->type != KT_KEYRING)
        err = -ENOTDIR;
    else if (!(err = usable(ring)))
        err = check(ring, KP_WRITE);
    if (err < 0)
        goto out;
    /* one of that type and description already there, writable: updated */
    struct key **l = (struct key **)ring->data;
    for (uint32_t i = 0; type != KT_KEYRING && i < ring->len; i++)
        if (l[i]->type == type && strcmp(l[i]->desc, d) == 0 && !usable(l[i]) && !(l[i]->flags & KF_NEGATIVE) &&
            check(l[i], KP_WRITE) == 0) {
            if ((err = set_payload(l[i], data, (uint32_t)plen)) == 0) {
                data = 0;
                err = l[i]->serial;
            }
            goto out;
        }
    struct proc *p = current;
    uint32_t perm = POS(KP_VIEW | KP_SEARCH | KP_LINK | KP_SETATTR | KP_WRITE) | USR(KP_VIEW);
    if (type != KT_LOGON)
        perm |= POS(KP_READ);
    struct key *k = key_new(type, d, p->fsuid, p->fsgid, perm, &err);
    if (!k)
        goto out;
    if (data && (err = set_payload(k, data, (uint32_t)plen)) < 0) {
        key_put(k);
        goto out;
    }
    data = 0;
    if ((err = ring_link(ring, k)) == 0)
        err = k->serial;
    key_put(k);                         /* (the keyring holds it now) */
out:
    kfree(data);
    key_put(ring);
    return err;
}

/* a key of that type and description below ring (possessed: searched as
   such), with SEARCH on it; a reference, or 0 */
static struct key *search_in(struct key *ring, int type, const char *d, int depth)
{
    if (ring->type != KT_KEYRING || depth > SEARCH_DEPTH || usable(ring) || (ring->flags & KF_INVALID))
        return 0;
    struct key **l = (struct key **)ring->data;
    for (uint32_t i = 0; i < ring->len; i++) {
        struct key *k = l[i];
        if (k->type == type && strcmp(k->desc, d) == 0 && !(k->flags & KF_INVALID) &&
            !usable(k) && (rights(k, 1) & KP_SEARCH)) {    /* (a negative one too: its finder is told ENOKEY) */
            key_get(k);
            return k;
        }
    }
    for (uint32_t i = 0; i < ring->len; i++)
        if (l[i]->type == KT_KEYRING && (rights(l[i], 1) & KP_SEARCH)) {
            struct key *k = search_in(l[i], type, d, depth + 1);
            if (k)
                return k;
        }
    return 0;
}

/* the found key linked into dest (0: none) */
static long link_found(struct key *k, int32_t destid)
{
    if (!destid)
        return k->serial;
    int err;
    struct key *dest = lookup(destid, 1, &err);
    if (!dest)
        return err;
    if (!(err = check(dest, KP_WRITE)) && !(err = check(k, KP_LINK)))
        err = ring_link(dest, k);
    key_put(dest);
    return err < 0 ? err : k->serial;
}

long sys_request_key(uint64_t utype, uint64_t udesc, uint64_t callout, int32_t destid)
{
    (void)callout;                      /* (no upcall: what is not there is ENOKEY) */
    char t[33], d[DESC_MAX + 1];
    long r;
    if ((r = user_str(utype, t, sizeof t, 0)) < 0)
        return r;
    int type = type_of(t);
    if (type < 0)
        return type;
    if ((r = user_str(udesc, d, sizeof d, 0)) < 0)
        return r;
    struct key *rings[3];
    int n = my_rings(rings);
    for (int i = 0; i < n; i++) {
        struct key *k = search_in(rings[i], type, d, 0);
        if (k) {
            long v = (k->flags & KF_NEGATIVE) ? -ENOKEY : link_found(k, destid);
            key_put(k);
            return v;
        }
    }
    if (!callout || type == KT_KEYRING)
        return -ENOKEY;                 /* (nothing to make one with: none made, as Linux) */
    /* Linux would run /sbin/request-key here; there is no upcall, so it
       fails as Linux's does when that program cannot make the key: a
       negative key, linked into the destination (or the default ring)
       for 60 s (key_negative_timeout), so asking again is ENOKEY at once
       and reading it ENOKEY */
    int err;
    struct key *dest = 0;
    if (destid)
        dest = lookup(destid, 1, &err);
    else {
        struct keyset *ks = keyset_of(current, 0);
        int def = ks ? ks->reqkey_def : 0;
        if (def >= 1 && def <= 5)
            dest = lookup(-def, 1, &err);       /* (KEY_REQKEY_DEFL_THREAD..USER_SESSION: KEY_SPEC_-n) */
        else if (n)
            key_get(dest = rings[0]);   /* (the thread's, else the process's, else the session's) */
        else
            dest = lookup(-5, 1, &err);
    }
    if (!dest)
        return err;
    if (dest->type != KT_KEYRING || (err = check(dest, KP_WRITE)) < 0 || (err = usable(dest)) < 0) {
        key_put(dest);
        return dest->type != KT_KEYRING ? -ENOTDIR : err;
    }
    struct proc *p = current;
    struct key *k = key_new(type, d, p->fsuid, p->fsgid,
                            POS(KP_VIEW | KP_SEARCH | KP_LINK | KP_SETATTR | KP_WRITE) | USR(KP_VIEW), &err);
    if (!k) {
        key_put(dest);
        return err;
    }
    k->flags |= KF_NEGATIVE;
    k->expiry = ticks + 60 * (uint64_t)HZ;
    err = ring_link(dest, k);
    key_put(k);
    key_put(dest);
    return err < 0 ? err : -ENOKEY;
}

/* out to user memory: the whole length, the copy cut to len */
static long give(uint64_t ubuf, uint64_t len, const void *src, uint64_t n)
{
    if (ubuf && len && copy_to_user(ubuf, src, n < len ? n : len))
        return -EFAULT;
    return (long)n;
}

/* the whole of it or nothing (DESCRIBE, GET_SECURITY: Linux copies only
   into a buffer with room for all of it, its length returned either way) */
static long give_whole(uint64_t ubuf, uint64_t len, const void *src, uint64_t n)
{
    if (ubuf && len >= n && copy_to_user(ubuf, src, n))
        return -EFAULT;
    return (long)n;
}

static long kc_join(uint64_t uname)
{
    struct proc *p = current;
    char d[DESC_MAX + 1];
    int err;
    struct key *k = 0;
    if (!uname) {
        k = new_keyring("_ses", p->fsuid, p->fsgid, SESSION_PERM, &err);
    } else {
        long r = user_str(uname, d, sizeof d, 0);
        if (r < 0)
            return r;
        if (d[0] == '.')
            return -EPERM;              /* (names from '.' are the kernel's own keyrings: CVE-2016-9604) */
        for (struct key *x = keys; x; x = x->next)
            if (x->type == KT_KEYRING && strcmp(x->desc, d) == 0 && !usable(x) && !(x->flags & KF_INVALID) &&
                (rights(x, 0) & KP_SEARCH)) {
                k = x;
                key_get(k);
                break;
            }
        if (!k)
            k = new_keyring(d, p->fsuid, p->fsgid, SESSION_PERM, &err);
    }
    if (!k)
        return err;
    install_session(p, k);
    long serial = k->serial;
    key_put(k);
    return serial;
}

static long kc_read(struct key *k, uint64_t ubuf, uint64_t len)
{
    long err;
    if ((err = usable(k)) < 0)
        return err;
    if (k->flags & KF_NEGATIVE)
        return -ENOKEY;                 /* (Linux: the key's reject error, ENOKEY unless told another) */
    int pos = possessed(k);
    uint32_t r = rights(k, pos);
    if (!(r & KP_READ) && !(pos && (r & KP_SEARCH)))    /* (possessed and searchable: as Linux) */
        return -EACCES;
    if (k->type == KT_LOGON)
        return -EOPNOTSUPP;
    if (k->type != KT_KEYRING)
        return give(ubuf, len, k->data, k->len);
    int32_t ids[RING_MAX];
    uint32_t n = 0;
    struct key **l = (struct key **)k->data;
    for (uint32_t i = 0; i < k->len; i++)
        if (!(l[i]->flags & KF_INVALID))
            ids[n++] = l[i]->serial;
    return give(ubuf, len, ids, (uint64_t)n * 4);
}

static long kc_session_to_parent(void)
{
    struct proc *p = current, *l = proc_leader(current), *q = l->parent;
    if (!q || q->tgid <= 1)
        return -EPERM;
    if (q->uid != p->uid || q->euid != p->euid || q->suid != p->suid || q->fsuid != p->fsuid ||
        q->gid != p->gid || q->egid != p->egid || q->sgid != p->sgid || q->fsgid != p->fsgid)
        return -EPERM;                  /* (the parent's identity must be ours, as Linux) */
    int err;
    struct key *k = lookup(-3, 0, &err);
    if (!k)
        return err;
    install_session(q, k);
    key_put(k);
    return 0;
}

long sys_keyctl(int op, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    int err;
    struct key *k = 0, *ring = 0;
    long r = 0;
    switch (op) {
    case 0:                             /* KEYCTL_GET_KEYRING_ID (id, create) */
        if (!(k = lookup((int32_t)a2, a3 != 0, &err)))
            return err;
        r = k->serial;
        break;
    case 1:                             /* KEYCTL_JOIN_SESSION_KEYRING (name) */
        return kc_join(a2);
    case 2: {                           /* KEYCTL_UPDATE (id, payload, plen) */
        uint8_t *data;
        if ((r = take_payload(a3, a4, &data)) < 0)
            return r;
        if (!(k = lookup((int32_t)a2, 0, &err))) {
            kfree(data);
            return err;
        }
        if ((r = usable(k)) == 0 && (r = check(k, KP_WRITE)) == 0) {
            if (k->type == KT_KEYRING)
                r = -EOPNOTSUPP;
            else if (!a4)
                r = -EINVAL;
            else if ((r = set_payload(k, data, (uint32_t)a4)) == 0) {
                data = 0;
                if (k->flags & KF_NEGATIVE) {
                    k->flags &= ~KF_NEGATIVE;   /* (instantiated by it, as Linux's key_update) */
                    k->expiry = 0;
                }
            }
        }
        kfree(data);
        break;
    }
    case 3:                             /* KEYCTL_REVOKE (id) */
        if (!(k = lookup((int32_t)a2, 0, &err)))
            return err;
        if ((r = check(k, KP_WRITE)) < 0 && check(k, KP_SETATTR) == 0)
            r = 0;                      /* (WRITE, or else SETATTR, as Linux) */
        if (r == 0) {
            k->flags |= KF_REVOKED;
            if (k->type == KT_KEYRING)
                ring_clear(k);
        }
        break;
    case 4: {                           /* KEYCTL_CHOWN (id, uid, gid) */
        uint32_t uid = (uint32_t)a3, gid = (uint32_t)a4;
        if (!(k = lookup((int32_t)a2, 0, &err)))
            return err;
        if ((r = check(k, KP_SETATTR)) < 0 || (r = usable(k)) < 0)
            break;
        int admin = capable(CAP_SYS_ADMIN);
        if ((uid != (uint32_t)-1 && uid != k->uid && !admin) ||
            (gid != (uint32_t)-1 && gid != k->gid && !admin && (k->uid != current->fsuid || !is_member(gid)))) {
            r = -EACCES;
            break;
        }
        if (uid != (uint32_t)-1 && uid != k->uid) {
            uint32_t cost = key_cost(k);
            if ((r = quota_take(uid, cost)) < 0)
                break;
            quota_give(k->uid, cost);
            k->uid = uid;
        }
        if (gid != (uint32_t)-1)
            k->gid = gid;
        break;
    }
    case 5:                             /* KEYCTL_SETPERM (id, perm) */
        if (a3 & ~0x3f3f3f3full)
            return -EINVAL;
        if (!(k = lookup((int32_t)a2, 0, &err)))
            return err;
        if ((r = check(k, KP_SETATTR)) == 0 && (r = usable(k)) == 0) {
            if (k->uid != current->fsuid && !capable(CAP_SYS_ADMIN))
                r = -EACCES;            /* (the owner's, as Linux) */
            else
                k->perm = (uint32_t)a3;
        }
        break;
    case 6: {                           /* KEYCTL_DESCRIBE (id, buf, len) */
        if (!(k = lookup((int32_t)a2, 0, &err)))
            return err;
        if ((r = check(k, KP_VIEW)) < 0)
            break;                      /* (EACCES: LTP's keyctl14; GET_SECURITY's is ENOKEY) */
        char b[DESC_MAX + 64];
        int n = ksnprintf(b, sizeof b, "%s;%d;%d;%08x;%s", type_name(k->type), (int)k->uid, (int)k->gid,
                          k->perm, k->desc);
        r = give_whole(a3, a4, b, (uint64_t)n + 1);
        break;
    }
    case 7:                             /* KEYCTL_CLEAR (ring) */
        if (!(k = lookup((int32_t)a2, 1, &err)))
            return err;
        if (k->type != KT_KEYRING)
            r = -ENOTDIR;
        else if ((r = usable(k)) == 0 && (r = check(k, KP_WRITE)) == 0)
            ring_clear(k);
        break;
    case 8:                             /* KEYCTL_LINK (id, ring) */
    case 9:                             /* KEYCTL_UNLINK (id, ring) */
        if (!(k = lookup((int32_t)a2, 0, &err)))
            return err;
        if (!(ring = lookup((int32_t)a3, op == 8, &err))) {
            r = err;
            break;
        }
        if ((r = check(ring, KP_WRITE)) < 0 || (r = usable(ring)) < 0)
            break;
        if (op == 8)
            r = (r = check(k, KP_LINK)) < 0 ? r : (r = usable(k)) < 0 ? r : ring_link(ring, k);
        else
            r = ring_unlink(ring, k);
        break;
    case 10: {                          /* KEYCTL_SEARCH (ring, type, desc, dest) */
        char t[33], d[DESC_MAX + 1];
        if ((r = user_str(a3, t, sizeof t, 0)) < 0 || (r = user_str(a4, d, sizeof d, 0)) < 0)
            return r;
        int type = type_of(t);
        if (type < 0)
            return type;
        if (!(ring = lookup((int32_t)a2, 0, &err)))
            return err;
        if ((r = check(ring, KP_SEARCH)) < 0 || (r = usable(ring)) < 0)
            break;
        if (ring->type != KT_KEYRING) {
            r = -ENOTDIR;
            break;
        }
        if (!(k = search_in(ring, type, d, 0))) {
            r = -ENOKEY;
            break;
        }
        r = (k->flags & KF_NEGATIVE) ? -ENOKEY : link_found(k, (int32_t)a5);
        break;
    }
    case 11:                            /* KEYCTL_READ (id, buf, len) */
        if (!(k = lookup((int32_t)a2, 0, &err)))
            return err;
        r = kc_read(k, a3, a4);
        break;
    case 14: {                          /* KEYCTL_SET_REQKEY_KEYRING (which) */
        struct keyset *s = keyset_of(current, 1);
        int old = s ? s->reqkey_def : 0;
        int v = (int)a2;
        if (v == -1)
            return old;
        if (v < 0 || v > 7 || v == 6)
            return -EINVAL;
        if (!s)
            return -ENOMEM;
        s->reqkey_def = v;
        return old;
    }
    case 15:                            /* KEYCTL_SET_TIMEOUT (id, seconds) */
        if (!(k = lookup((int32_t)a2, 0, &err)))
            return err;
        if ((r = check(k, KP_SETATTR)) == 0 && (r = usable(k)) == 0)
            k->expiry = a3 ? ticks + (a3 < (1ull << 32) ? a3 : (1ull << 32)) * HZ : 0;
        break;
    case 17:                            /* KEYCTL_GET_SECURITY (id, buf, len): no labels */
        if (!(k = lookup((int32_t)a2, 0, &err)))
            return err;
        if ((r = check(k, KP_VIEW)) == 0)
            r = give_whole(a3, a4, "", 1);
        else if (r == -EACCES)
            r = -ENOKEY;                /* (Linux: no view, no authorisation key to view it by; LTP's keyctl17) */
        break;
    case 18:                            /* KEYCTL_SESSION_TO_PARENT */
        return kc_session_to_parent();
    case 21:                            /* KEYCTL_INVALIDATE (id) */
        if (!(k = lookup((int32_t)a2, 0, &err)))
            return err;
        if ((r = check(k, KP_SEARCH)) == 0) {
            /* gone at once: out of every keyring that links it */
            k->flags |= KF_INVALID;
            for (struct key *x = keys; x; x = x->next)
                if (x->type == KT_KEYRING && x != k)
                    while (ring_unlink(x, k) == 0)
                        ;
        }
        break;
    case 22: {                          /* KEYCTL_GET_PERSISTENT (uid, dest) */
        struct proc *p = current;
        uint32_t uid = (uint32_t)a2 == (uint32_t)-1 ? p->uid : (uint32_t)a2;
        if (uid != p->uid && uid != p->euid && !capable(CAP_SETUID))
            return -EPERM;
        if (!(ring = lookup((int32_t)a3, 1, &err)))
            return err;
        if ((r = check(ring, KP_WRITE)) < 0 || (r = usable(ring)) < 0)
            break;
        struct kuser *u = kuser_of(uid, 1);
        if (!u) {
            r = -ENOMEM;
            break;
        }
        if (u->persistent && (expired(u->persistent) || (u->persistent->flags & (KF_REVOKED | KF_INVALID)))) {
            key_put(u->persistent);     /* (lapsed: a new one) */
            u->persistent = 0;
        }
        if (!u->persistent) {
            char d[32];
            ksnprintf(d, sizeof d, "_persistent.%u", uid);
            /* as Linux's: the possessor everything, its uid view and read */
            u->persistent = new_keyring(d, uid, (uint32_t)-1, POS(KP_ALL) | USR(KP_VIEW | KP_READ), &err);
            if (!u->persistent) {
                r = err;
                break;
            }
        }
        /* kept three days past its last get (Linux's persistent_keyring_expiry) */
        u->persistent->expiry = ticks + 3ull * 86400 * HZ;
        if ((r = ring_link(ring, u->persistent)) == 0 || r == -EEXIST)
            r = u->persistent->serial;
        break;
    }
    case 30: {                          /* KEYCTL_MOVE (id, from, to, flags): as Linux's keyctl_keyring_move */
        if (a5 & ~1ull)
            return -EINVAL;             /* (KEYCTL_MOVE_EXCL the only flag) */
        if (!(k = lookup((int32_t)a2, 0, &err)))
            return err;
        struct key *from = 0;
        if ((r = check(k, KP_LINK)) < 0 || (r = usable(k)) < 0)
            break;
        if (!(from = lookup((int32_t)a3, 0, &err))) {
            r = err;
            break;
        }
        if ((r = check(from, KP_WRITE)) < 0 || (r = usable(from)) < 0 ||
            !(ring = lookup((int32_t)a4, 1, &err))) {
            r = r < 0 ? r : err;
            key_put(from);
            break;
        }
        if ((r = check(ring, KP_WRITE)) == 0 && (r = usable(ring)) == 0) {
            if (from->type != KT_KEYRING || ring->type != KT_KEYRING)
                r = -ENOTDIR;
            else if (from != ring) {
                struct key **l = (struct key **)from->data;
                uint32_t i = 0;
                while (i < from->len && l[i] != k)
                    i++;
                struct key **t = (struct key **)ring->data;
                uint32_t j = 0;
                while (j < ring->len && !(t[j]->type == k->type && strcmp(t[j]->desc, k->desc) == 0))
                    j++;
                if (i == from->len)
                    r = -ENOENT;        /* (not in from) */
                else if ((a5 & 1) && j < ring->len)
                    r = -EEXIST;        /* (KEYCTL_MOVE_EXCL: one of its type and name there) */
                else if ((r = ring_link(ring, k)) == 0)
                    ring_unlink(from, k);
            }
        }
        key_put(from);
        break;
    }
    case 29: {                          /* KEYCTL_RESTRICT_KEYRING (id, type, restriction) */
        if (!(ring = lookup((int32_t)a2, 0, &err)))
            return err;
        if (ring->type != KT_KEYRING)
            r = -ENOTDIR;
        else if ((r = check(ring, KP_SETATTR)) < 0 || (r = usable(ring)) < 0)
            ;
        else if (a3 || a4)
            r = a3 ? -EOPNOTSUPP : -EINVAL;     /* (a restriction by a key type: the asymmetric
                                                   type is not here; a restriction without one: EINVAL) */
        else if (ring->flags & KF_REJECT_ALL)
            r = -EEXIST;
        else {
            ring->flags |= KF_REJECT_ALL;       /* (no type, no restriction: reject every link, as Linux) */
            r = 0;
        }
        break;
    }
    case 31: {                          /* KEYCTL_CAPABILITIES (buf, len) */
        uint8_t caps[2] = { 0x01 | 0x02 | 0x20 | 0x40 | 0x80, 0 };     /* KEYCTL_CAPS0_CAPABILITIES,
                                                   _PERSISTENT_KEYRINGS, _INVALIDATE, _RESTRICT_KEYRING, _MOVE */
        return give(a2, a3, caps, sizeof caps);
    }
    default:                            /* (instantiation, DH, public keys, persistent, watches...) */
        return -EOPNOTSUPP;
    }
    key_put(ring);
    key_put(k);
    return r;
}

/* ---- /proc/keys and /proc/key-users, in Linux's formats ---- */

#define PUT(...) do { \
        if (len < (long)n) \
            len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__); \
    } while (0)

/* each key the reader may view (possessed or not, as Linux), by serial:
   serial, flags (Instantiated Revoked Dead Quota U N invalidated), usage,
   timeout, permissions, uid, gid, type, and the description with the
   payload's length (a keyring: its links, or "empty") */
long keys_proc_keys(char *buf, size_t n)
{
    long len = 0;
    int32_t last = 0;
    for (;;) {                          /* (ascending serials; the list is unordered) */
        struct key *k = 0;
        for (struct key *x = keys; x; x = x->next)
            if (x->serial > last && (!k || x->serial < k->serial))
                k = x;
        if (!k)
            break;
        last = k->serial;
        if (!(rights(k, possessed(k)) & KP_VIEW))
            continue;
        char tmo[16];
        if (!k->expiry) {
            memcpy(tmo, "perm", 5);
        } else if (expired(k)) {
            memcpy(tmo, "expd", 5);
        } else {
            uint64_t s = (k->expiry - ticks + HZ - 1) / HZ;
            if (s < 60)
                ksnprintf(tmo, sizeof tmo, "%llus", (unsigned long long)s);
            else if (s < 3600)
                ksnprintf(tmo, sizeof tmo, "%llum", (unsigned long long)(s / 60));
            else if (s < 86400)
                ksnprintf(tmo, sizeof tmo, "%lluh", (unsigned long long)(s / 3600));
            else if (s < 86400 * 7)
                ksnprintf(tmo, sizeof tmo, "%llud", (unsigned long long)(s / 86400));
            else
                ksnprintf(tmo, sizeof tmo, "%lluw", (unsigned long long)(s / (86400 * 7)));
        }
        char pad[5] = "    ";
        size_t tl = strlen(tmo);
        pad[tl < 4 ? 4 - tl : 0] = 0;
        const char *t = type_name(k->type);
        char tpad[10] = "         ";
        tpad[9 - strlen(t)] = 0;
        PUT("%08x %c%c%c%c%c%c%c %5d %s%s %08x %5d %5d %s%s %s",
            (unsigned)k->serial, 'I', k->flags & KF_REVOKED ? 'R' : '-', '-', 'Q', '-', k->flags & KF_NEGATIVE ? 'N' : '-',
            k->flags & KF_INVALID ? 'i' : '-', k->refs, pad, tmo, (unsigned)k->perm,
            (int)k->uid, (int)k->gid, t, tpad, k->desc);
        if (k->type == KT_KEYRING) {
            if (k->len)
                PUT(": %u\n", (unsigned)k->len);
            else
                PUT(": empty\n");
        } else {
            PUT(": %u\n", (unsigned)k->len);
        }
    }
    return len < (long)n ? len : (long)n;
}

/* each uid holding keys: uid, usage, keys/instantiated, keys/quota, bytes/quota */
long keys_limit(int which)
{
    return which >= 0 && which < 4 ? key_lim[which] : 0;
}

int *keys_limit_ptr(int which)
{
    return which >= 0 && which < 4 ? &key_lim[which] : 0;
}

long keys_proc_users(char *buf, size_t n)
{
    long len = 0;
    for (struct kuser *u = kusers; u; u = u->next) {
        uint32_t maxk = (uint32_t)LIM_KEYS(u->uid), maxb = (uint32_t)LIM_BYTES(u->uid);
        PUT("%5u: %5d %d/%d %d/%u %u/%u\n", (unsigned)u->uid, 1, u->nkeys, u->nkeys,
            u->nkeys, (unsigned)maxk, (unsigned)u->nbytes, (unsigned)maxb);
    }
    return len < (long)n ? len : (long)n;
}

void keys_fork(struct proc *c, struct proc *p, int thread)
{
    c->keys = 0;
    struct keyset *ps = p->keys;
    if (!ps || (!ps->session && !ps->reqkey_def))
        return;
    struct keyset *s = keyset_of(c, 1);
    if (!s)
        return;                         /* (no memory: the child starts without a session keyring) */
    s->reqkey_def = ps->reqkey_def;
    key_get(ps->session);
    s->session = ps->session;
    (void)thread;                       /* (threads share the process keyring through their leader) */
}

void keys_exec(struct proc *p)
{
    struct keyset *s = p->keys;
    if (!s)
        return;
    key_put(s->thread);
    s->thread = 0;
    key_put(s->process);                /* (exec leaves one thread, the leader: its process keyring) */
    s->process = 0;
}

void keys_exit(struct proc *p)
{
    struct keyset *s = p->keys;
    if (!s)
        return;
    p->keys = 0;
    key_put(s->thread);
    key_put(s->process);
    key_put(s->session);
    kfree(s);
}
