/* NOT: access tokens (ticket 0084). One identity for every process NOT serves: the Linux user it runs as,
   a member of Administrators (as Windows XP's own accounts were; NOT enforces no ACLs, so this changes what
   programs believe, not what they may do), holding every privilege (it is the services' identity too), its SID S-1-5-21-A-B-C-RID (A B C from the machine's id, RID 1000
   + uid, root's 500). Its profile and HKCU are the Default ones NOT already has (\Registry\User\<SID> a link
   to .DEFAULT; ProfileList\<SID> naming %SystemDrive%\Users\Default), so nothing moves.

   A process's primary token: its privileges' enabled state kept by pid (seen through any of its handles);
   a duplicate (NtDuplicateToken: CheckTokenMembership's impersonation copy) keeps its own in its handle.
   NtAccessCheck walks a security descriptor's DACL against the token's SIDs, as NT's SeAccessCheck does
   (generic rights mapped, a denying ACE first in order wins, MAXIMUM_ALLOWED the union allowed; no DACL:
   everything). */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "not.h"

#define STATUS_NOT_ALL_ASSIGNED         0x00000106u
#define STATUS_NO_IMPERSONATION_TOKEN   0xC000005Cu
#define STATUS_BAD_IMPERSONATION_LEVEL  0xC00000A5u
#define STATUS_INVALID_SECURITY_DESCR   0xC0000079u

/* a token handle: x[0] 1 primary / 2 impersonation, x[1] the impersonation level, x[2] its own privileges'
   enabled bits (duplicates), x[3] the pid whose primary it is (0: a duplicate) */

/* ---- the identity ---- */

static uint32_t mach[3];                /* S-1-5-21-mach[0]-mach[1]-mach[2] */
static uint32_t rid;

static void identity_init(void)
{
    if (rid)
        return;
    uint32_t u = (uint32_t)getuid();
    rid = u ? 1000 + u : 500;
    char id[64] = "";
    int fd = open("/etc/machine-id", O_RDONLY | O_CLOEXEC);
    ssize_t n = fd >= 0 ? read(fd, id, sizeof id - 1) : -1;
    if (fd >= 0)
        close(fd);
    if (n <= 0 && gethostname(id, sizeof id - 1))
        strcpy(id, "rainyday");
    uint64_t h = 1469598103934665603ull;        /* (FNV-1a: three stable numbers from it) */
    for (int i = 0; i < 3; i++) {
        for (const char *p = id; *p && *p != '\n'; p++)
            h = (h ^ (uint8_t)*p) * 1099511628211ull;
        h = (h ^ (uint64_t)i) * 1099511628211ull;
        mach[i] = (uint32_t)(h >> 16) | 0x10000000u;
    }
}

/* a SID: authority, then n subauthorities, into out; its length */
static size_t sid_make(uint8_t *out, uint8_t auth, int n, const uint32_t *sub)
{
    out[0] = 1, out[1] = (uint8_t)n;
    memset(out + 2, 0, 5);
    out[7] = auth;
    memcpy(out + 8, sub, 4 * (size_t)n);
    return 8 + 4 * (size_t)n;
}

enum { S_USER, S_EVERYONE, S_ADMINS, S_USERS, S_INTERACTIVE, S_AUTH, S_LOCAL, S_LOGON, S_NONE, S_SYSTEM,
       S_HIGH, S_COUNT };
static uint8_t sids[S_COUNT][28];
static size_t sidlen[S_COUNT];

static void sids_init(void)
{
    if (sidlen[S_USER])
        return;
    identity_init();
    uint32_t u[5] = { 21, mach[0], mach[1], mach[2], rid }, none[5] = { 21, mach[0], mach[1], mach[2], 513 };
    uint32_t admins[2] = { 32, 544 }, users[2] = { 32, 545 }, logon[3] = { 5, 0, 0x10000 + (uint32_t)getuid() };
    uint32_t zero = 0, four = 4, eleven = 11, sys = 18, high = 12288;
    sidlen[S_USER] = sid_make(sids[S_USER], 5, 5, u);
    sidlen[S_EVERYONE] = sid_make(sids[S_EVERYONE], 1, 1, &zero);
    sidlen[S_ADMINS] = sid_make(sids[S_ADMINS], 5, 2, admins);
    sidlen[S_USERS] = sid_make(sids[S_USERS], 5, 2, users);
    sidlen[S_INTERACTIVE] = sid_make(sids[S_INTERACTIVE], 5, 1, &four);
    sidlen[S_AUTH] = sid_make(sids[S_AUTH], 5, 1, &eleven);
    sidlen[S_LOCAL] = sid_make(sids[S_LOCAL], 2, 1, &zero);
    sidlen[S_LOGON] = sid_make(sids[S_LOGON], 5, 3, logon);
    sidlen[S_NONE] = sid_make(sids[S_NONE], 5, 5, none);
    sidlen[S_SYSTEM] = sid_make(sids[S_SYSTEM], 5, 1, &sys);
    sidlen[S_HIGH] = sid_make(sids[S_HIGH], 16, 1, &high);
}

/* the account domain's SID (S-1-5-21-a-b-c, 24 bytes) written at d */
void token_domain_sid(uint8_t *d)
{
    identity_init();
    uint32_t sub[4] = { 21, mach[0], mach[1], mach[2] };
    sid_make(d, 5, 4, sub);
}

/* the user's SID as text (S-1-5-21-...), for the registry and profiles */
const char *token_user_sid(void)
{
    static char s[96];
    if (!s[0]) {
        identity_init();
        snprintf(s, sizeof s, "S-1-5-21-%u-%u-%u-%u", mach[0], mach[1], mach[2], rid);
    }
    return s;
}

/* the token's groups, with their attributes (mandatory 1, enabled by default 2, enabled 4, owner 8,
   logon id 0xC0000000) */
static const struct { int sid; uint32_t attr; } groups[] = {
    { S_NONE, 7 }, { S_EVERYONE, 7 }, { S_ADMINS, 0xF }, { S_USERS, 7 }, { S_INTERACTIVE, 7 }, { S_AUTH, 7 },
    { S_LOCAL, 7 }, { S_LOGON, 0xC0000007u } };
#define NGROUPS (int)(sizeof groups / sizeof groups[0])

/* the privileges held (their LUIDs): all of them, as the one identity is also what runs the services (lsass
   enables SeCreateToken, SeTcb...), those ReactOS's lsass has names for (2..30: Vista's 31..35 not); enabled by
   default: Change Notify, Impersonate, Create Global */
static const uint8_t privs[] = { 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23,
                                 24, 25, 26, 27, 28, 29, 30 };
#define NPRIVS (int)(sizeof privs / sizeof privs[0])
#define PRIV_DEFAULT ((1ull << 23) | (1ull << 29) | (1ull << 30))

static int priv_held(uint32_t luid)
{
    for (int i = 0; i < NPRIVS; i++)
        if (privs[i] == luid)
            return 1;
    return 0;
}

/* ---- primary tokens' state, by process ---- */

static struct ptok { int pid; uint64_t enabled; } ptoks[256];

static uint64_t *enabled_of(struct handle *h)
{
    if (!h->x[3])
        return &h->x[2];
    struct ptok *f = 0;
    for (int i = 0; i < 256; i++) {
        if (ptoks[i].pid == (int)h->x[3])
            return &ptoks[i].enabled;
        if (!ptoks[i].pid && !f)
            f = &ptoks[i];
    }
    if (!f)
        return &h->x[2];
    f->pid = (int)h->x[3];
    f->enabled = PRIV_DEFAULT;
    return &f->enabled;
}

void token_process_gone(int pid)
{
    for (int i = 0; i < 256; i++)
        if (ptoks[i].pid == pid)
            ptoks[i].pid = 0;
}

static struct handle *token_of(struct call *c, uint64_t hv, uint32_t *st)
{
    struct handle *h = handle_get(c->q.pid, hv, H_TOKEN);
    *st = h ? STATUS_SUCCESS : handle_get(c->q.pid, hv, -1) ? STATUS_OBJECT_TYPE_MISMATCH : STATUS_INVALID_HANDLE;
    return h;
}

/* ---- the calls ---- */

/* NtOpenProcessToken(process, access, handle*), NtOpenProcessTokenEx(process, access, attributes, handle*) */
static void open_token(struct call *c, int ex)
{
    int pid = proc_handle_pid(c->q.pid, arg(c, 0));
    if (!pid) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_TOKEN, &h);
    if (!hv) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    h->x[0] = 1, h->x[1] = 0, h->x[2] = PRIV_DEFAULT, h->x[3] = (uint64_t)pid;
    h->access = (uint32_t)arg(c, 1);
    h->inherit = ex && (arg(c, 2) & 2);
    if (poke(c->q.pid, arg(c, ex ? 3 : 2), &hv, 8)) {
        handle_free(c->q.pid, hv);
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, STATUS_SUCCESS);
}

void nt_open_process_token(struct call *c)
{
    open_token(c, 0);
}

void nt_open_process_token_ex(struct call *c)
{
    open_token(c, 1);
}

/* NtDuplicateToken(token, access, oa, effective_only, type, handle*): the level from the attributes' quality
   of service (none: anonymous) */
void nt_duplicate_token(struct call *c)
{
    uint32_t st;
    struct handle *s = token_of(c, arg(c, 0), &st);
    if (!s) {
        done(c, st);
        return;
    }
    uint32_t type = (uint32_t)arg(c, 4), level = 0;
    uint64_t oa = arg(c, 2), qos = 0;
    if (oa && !peek(c->q.pid, oa + 0x28, &qos, 8) && qos)
        peek(c->q.pid, qos + 4, &level, 4);
    if ((type != 1 && type != 2) || level > 3) {
        done(c, STATUS_INVALID_PARAMETER);
        return;
    }
    if (s->x[0] == 2 && type == 2 && level > s->x[1]) {
        done(c, STATUS_BAD_IMPERSONATION_LEVEL);
        return;
    }
    uint64_t en = *enabled_of(s);
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_TOKEN, &h);
    if (!hv) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    h->x[0] = type, h->x[1] = level, h->x[2] = en, h->x[3] = 0;
    h->access = (uint32_t)arg(c, 1);
    if (poke(c->q.pid, arg(c, 5), &hv, 8)) {
        handle_free(c->q.pid, hv);
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, STATUS_SUCCESS);
}

/* NtFilterToken(token, flags, sids_to_disable, privileges_to_delete, restricted_sids, handle*): CreateRestrictedToken's,
   a sandbox's (Firefox's child processes, 0232): a primary token like NtDuplicateToken's, the privileges named (all
   but SeChangeNotify with DISABLE_MAX_PRIVILEGE, 1) no longer enabled; the SIDs disabled or restricted taken and not
   kept, as NOT enforces no ACLs (see the top) */
void nt_filter_token(struct call *c)
{
    uint32_t st;
    struct handle *s = token_of(c, arg(c, 0), &st);
    if (!s) {
        done(c, st);
        return;
    }
    uint64_t en = *enabled_of(s), tp = arg(c, 3);
    if ((uint32_t)arg(c, 1) & 1)
        en &= 1ull << 23;                /* (DISABLE_MAX_PRIVILEGE: SeChangeNotifyPrivilege kept) */
    uint32_t n = 0;
    if (tp && peek(c->q.pid, tp, &n, 4)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    for (uint32_t i = 0; i < n && i < 64; i++) {
        uint32_t luid = 0, hi = 0;
        if (peek(c->q.pid, tp + 4 + 12 * (uint64_t)i, &luid, 4) || peek(c->q.pid, tp + 8 + 12 * (uint64_t)i, &hi, 4)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
        if (!hi && luid < 64)
            en &= ~(1ull << luid);
    }
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_TOKEN, &h);
    if (!hv) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    h->x[0] = 1, h->x[1] = 0, h->x[2] = en, h->x[3] = 0;
    h->access = s->access;
    if (poke(c->q.pid, arg(c, 5), &hv, 8)) {
        handle_free(c->q.pid, hv);
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, STATUS_SUCCESS);
}

/* threads' impersonation tokens (SetThreadToken, ImpersonateSelf: NtSetInformationThread's ThreadImpersonationToken),
   by Linux thread id (global; a suspended child's main thread: its process's pid, as its handle's): the token's
   level and privileges, given back by NtOpenThreadToken (Firefox's sandbox sets its child's initial token and
   opens it again to check, 0232). As before, nothing is enforced: a thread that impersonates acts as the process */
#define NIMP 128
static struct { int tid; uint32_t level; uint64_t en; } imps[NIMP];

static int thread_tid(struct call *c, uint64_t th)
{
    if (th == (uint64_t)-2)
        return c->q.tid;
    struct handle *x = handle_get(c->q.pid, th, H_THREAD);
    return x ? (int)x->x[0] : 0;
}

static int imp_find(int tid)
{
    for (int i = 0; i < NIMP; i++)
        if (imps[i].tid == tid)
            return i;
    return -1;
}

/* NtSetInformationThread(thread, ThreadImpersonationToken, &token, 8): 0 reverts */
void thread_set_token(struct call *c)
{
    uint64_t tv = 0;
    int tid = thread_tid(c, arg(c, 0));
    if (!tid) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if ((uint32_t)arg(c, 3) < 4 || peek(c->q.pid, arg(c, 2), &tv, (uint32_t)arg(c, 3) >= 8 ? 8 : 4)) {
        done(c, (uint32_t)arg(c, 3) < 4 ? 0xC0000004u : STATUS_ACCESS_VIOLATION);
        return;
    }
    int at = imp_find(tid);
    if (!tv) {
        if (at >= 0)
            imps[at].tid = 0;
        done(c, STATUS_SUCCESS);
        return;
    }
    uint32_t st;
    struct handle *t = token_of(c, tv, &st);
    if (!t) {
        done(c, st);
        return;
    }
    if (t->x[0] != 2) {
        done(c, 0xC00000A8u);           /* STATUS_BAD_TOKEN_TYPE: a primary token */
        return;
    }
    for (int i = 0; at < 0 && i < NIMP; i++)
        if (!imps[i].tid)
            at = i;
    if (at < 0) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    imps[at].tid = tid, imps[at].level = (uint32_t)t->x[1], imps[at].en = *enabled_of(t);
    done(c, STATUS_SUCCESS);
}

/* NtOpenThreadToken(thread, access, as_self, handle*), NtOpenThreadTokenEx(thread, access, as_self, attributes,
   handle*): the thread's impersonation token, else STATUS_NO_TOKEN (its process's token is the one) */
static void open_thread_token(struct call *c, int ex)
{
    int tid = thread_tid(c, arg(c, 0)), at = tid ? imp_find(tid) : -1;
    if (!tid) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if (at < 0) {
        done(c, 0xC000007Cu);           /* STATUS_NO_TOKEN */
        return;
    }
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_TOKEN, &h);
    if (!hv) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    h->x[0] = 2, h->x[1] = imps[at].level, h->x[2] = imps[at].en, h->x[3] = 0;
    h->access = (uint32_t)arg(c, 1);
    if (poke(c->q.pid, arg(c, ex ? 4 : 3), &hv, 8)) {
        handle_free(c->q.pid, hv);
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, STATUS_SUCCESS);
}

void nt_open_thread_token(struct call *c) { open_thread_token(c, 0); }
void nt_open_thread_token_ex(struct call *c) { open_thread_token(c, 1); }

/* building an answer: out holds it, base the caller's address it goes to (its pointers point into it) */
struct ans { uint8_t b[2048]; size_t n; uint64_t base; };

static size_t put_sid(struct ans *a, int which)
{
    size_t at = (a->n + 3) & ~(size_t)3;
    memcpy(a->b + at, sids[which], sidlen[which]);
    a->n = at + sidlen[which];
    return at;
}

static void put_ptr(struct ans *a, size_t where, size_t at)
{
    uint64_t p = a->base + at;
    memcpy(a->b + where, &p, 8);
}

static void put32(struct ans *a, size_t where, uint32_t v)
{
    memcpy(a->b + where, &v, 4);
}

/* TOKEN_GROUPS of the given SIDs (count, then SID_AND_ATTRIBUTES each, the SIDs after) */
static void put_groups(struct ans *a, int n, const int *which, const uint32_t *attr)
{
    put32(a, 0, (uint32_t)n);
    a->n = 8 + 16 * (size_t)n;
    for (int i = 0; i < n; i++) {
        size_t at = put_sid(a, which[i]);
        put_ptr(a, 8 + 16 * (size_t)i, at);
        put32(a, 16 + 16 * (size_t)i, attr[i]);
    }
}

/* NtQueryInformationToken(token, class, buf, len, retlen*) */
void nt_query_information_token(struct call *c)
{
    uint32_t st;
    struct handle *h = token_of(c, arg(c, 0), &st);
    if (!h) {
        done(c, st);
        return;
    }
    sids_init();
    uint32_t cls = (uint32_t)arg(c, 1), len = (uint32_t)arg(c, 3);
    static struct ans a;
    memset(&a, 0, sizeof a);
    a.base = arg(c, 2);
    switch (cls) {
    case 1:                             /* TokenUser */
        a.n = 16;
        put_ptr(&a, 0, put_sid(&a, S_USER));
        break;
    case 2: {                           /* TokenGroups */
        int w[NGROUPS];
        uint32_t at[NGROUPS];
        for (int i = 0; i < NGROUPS; i++)
            w[i] = groups[i].sid, at[i] = groups[i].attr;
        put_groups(&a, NGROUPS, w, at);
        break;
    }
    case 3: {                           /* TokenPrivileges */
        uint64_t en = *enabled_of(h);
        put32(&a, 0, NPRIVS);
        for (int i = 0; i < NPRIVS; i++) {
            put32(&a, 4 + 12 * (size_t)i, privs[i]);
            put32(&a, 12 + 12 * (size_t)i, ((en >> privs[i]) & 1 ? 2 : 0) | ((PRIV_DEFAULT >> privs[i]) & 1));
        }
        a.n = 4 + 12 * (size_t)NPRIVS;
        break;
    }
    case 4:                             /* TokenOwner: Administrators (an administrator's default) */
    case 5:                             /* TokenPrimaryGroup: the machine's None */
        a.n = 8;
        put_ptr(&a, 0, put_sid(&a, cls == 4 ? S_ADMINS : S_NONE));
        break;
    case 6: {                           /* TokenDefaultDacl: the user and SYSTEM, all */
        a.n = 8;
        size_t acl = 8, at = acl + 8;
        int who[2] = { S_USER, S_SYSTEM };
        for (int i = 0; i < 2; i++) {
            size_t sz = 8 + sidlen[who[i]];
            a.b[at] = 0, a.b[at + 1] = 0;
            uint16_t s16 = (uint16_t)sz;
            memcpy(a.b + at + 2, &s16, 2);
            put32(&a, at + 4, 0x10000000u);             /* GENERIC_ALL */
            memcpy(a.b + at + 8, sids[who[i]], sidlen[who[i]]);
            at += sz;
        }
        a.b[acl] = 2;                                   /* ACL_REVISION */
        uint16_t size = (uint16_t)(at - acl), count = 2;
        memcpy(a.b + acl + 2, &size, 2);
        memcpy(a.b + acl + 4, &count, 2);
        put_ptr(&a, 0, acl);
        a.n = at;
        break;
    }
    case 7:                             /* TokenSource */
        memcpy(a.b, "User32  ", 8);
        put32(&a, 8, 0x3E7 + 1);
        a.n = 16;
        break;
    case 8:                             /* TokenType */
        put32(&a, 0, (uint32_t)h->x[0]);
        a.n = 4;
        break;
    case 9:                             /* TokenImpersonationLevel: impersonation tokens' */
        if (h->x[0] != 2) {
            done(c, STATUS_INVALID_INFO_CLASS);
            return;
        }
        put32(&a, 0, (uint32_t)h->x[1]);
        a.n = 4;
        break;
    case 10: {                          /* TokenStatistics */
        uint64_t id = (uint64_t)(uintptr_t)h + 0x10000, auth = 0x10000 + (uint64_t)getuid(), never = 0x7FFFFFFFFFFFFFFFull;
        memcpy(a.b, &id, 8);
        memcpy(a.b + 8, &auth, 8);
        memcpy(a.b + 16, &never, 8);
        put32(&a, 24, (uint32_t)h->x[0]);
        put32(&a, 28, (uint32_t)h->x[1]);
        put32(&a, 32, 4096);
        put32(&a, 36, 4096);
        put32(&a, 40, NGROUPS);
        put32(&a, 44, NPRIVS);
        memcpy(a.b + 48, &id, 8);
        a.n = 56;
        break;
    }
    case 11:                            /* TokenRestrictedSids: none */
    case 30:                            /* TokenCapabilities: none */
        a.n = 8;
        break;
    case 12:                            /* TokenSessionId */
    case 21:                            /* TokenHasRestrictions */
    case 23: case 24:                   /* TokenVirtualizationAllowed, Enabled */
    case 26:                            /* TokenUIAccess */
    case 29:                            /* TokenIsAppContainer */
    case 32:                            /* TokenAppContainerNumber */
        a.n = 4;
        break;
    case 17: {                          /* TokenOrigin: the logon session */
        uint64_t auth = 0x10000 + (uint64_t)getuid();
        memcpy(a.b, &auth, 8);
        a.n = 8;
        break;
    }
    case 18:                            /* TokenElevationType: default (no split token) */
    case 20:                            /* TokenElevation: elevated */
        put32(&a, 0, 1);
        a.n = 4;
        break;
    case 25:                            /* TokenIntegrityLevel: high */
        a.n = 16;
        put_ptr(&a, 0, put_sid(&a, S_HIGH));
        put32(&a, 8, 0x60);                             /* SE_GROUP_INTEGRITY | _ENABLED */
        break;
    case 27:                            /* TokenMandatoryPolicy: no write up, new process min */
        put32(&a, 0, 3);
        a.n = 4;
        break;
    case 28: {                          /* TokenLogonSid */
        int w = S_LOGON;
        uint32_t at = 0xC0000007u;
        put_groups(&a, 1, &w, &at);
        break;
    }
    case 31:                            /* TokenAppContainerSid: none */
        a.n = 8;
        break;
    default:
        if (verbose)
            fprintf(stderr, "not: NtQueryInformationToken class %u: not implemented\n", cls);
        done(c, STATUS_INVALID_INFO_CLASS);
        return;
    }
    uint32_t need = (uint32_t)a.n;
    if (arg(c, 4))
        poke(c->q.pid, arg(c, 4), &need, 4);
    if (len < need) {
        done(c, STATUS_BUFFER_TOO_SMALL);
        return;
    }
    done(c, poke(c->q.pid, a.base, a.b, a.n) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

/* NtSetInformationToken(token, class, buf, len): taken (owner, primary group, default DACL, session...) */
void nt_set_information_token(struct call *c)
{
    uint32_t st;
    done(c, token_of(c, arg(c, 0), &st) ? STATUS_SUCCESS : st);
}

/* NtAdjustPrivilegesToken(token, disable_all, new TOKEN_PRIVILEGES*, len, previous*, retlen*) */
void nt_adjust_privileges_token(struct call *c)
{
    uint32_t st;
    struct handle *h = token_of(c, arg(c, 0), &st);
    if (!h) {
        done(c, st);
        return;
    }
    uint64_t *en = enabled_of(h), was = *en, now = was;
    int all = arg(c, 1) != 0, missing = 0;
    uint32_t n = 0;
    uint8_t tp[4 + 12 * 64];
    if (!all) {
        if (!arg(c, 2) || peek(c->q.pid, arg(c, 2), &n, 4) || n > 64 ||
            peek(c->q.pid, arg(c, 2) + 4, tp + 4, 12 * (size_t)n)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
        for (uint32_t i = 0; i < n; i++) {
            uint32_t luid, hi, attr;
            memcpy(&luid, tp + 4 + 12 * i, 4);
            memcpy(&hi, tp + 8 + 12 * i, 4);
            memcpy(&attr, tp + 12 + 12 * i, 4);
            if (hi || luid >= 64 || !priv_held(luid)) {
                missing = 1;
                continue;
            }
            if (attr & 4)               /* SE_PRIVILEGE_REMOVED: as disabled (NOT keeps the set) */
                attr &= ~2u;
            now = (attr & 2) ? now | (1ull << luid) : now & ~(1ull << luid);
        }
    } else
        now = 0;
    /* the previous state: those that changed */
    uint8_t prev[4 + 12 * 64];
    uint32_t np = 0;
    for (int i = 0; i < NPRIVS; i++)
        if (((was ^ now) >> privs[i]) & 1) {
            uint32_t l = privs[i], z = 0, at = (was >> privs[i]) & 1 ? 2 : 0;
            memcpy(prev + 4 + 12 * np, &l, 4);
            memcpy(prev + 8 + 12 * np, &z, 4);
            memcpy(prev + 12 + 12 * np, &at, 4);
            np++;
        }
    memcpy(prev, &np, 4);
    uint32_t need = 4 + 12 * np;
    if (arg(c, 4)) {
        if (arg(c, 5))
            poke(c->q.pid, arg(c, 5), &need, 4);
        if ((uint32_t)arg(c, 3) < need) {
            done(c, STATUS_BUFFER_TOO_SMALL);
            return;
        }
        if (poke(c->q.pid, arg(c, 4), prev, need)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
    }
    *en = now;
    done(c, missing ? STATUS_NOT_ALL_ASSIGNED : STATUS_SUCCESS);
}

/* the token has that SID (its user, or an enabled group) */
static int has_sid(const uint8_t *sid, size_t n)
{
    if (n == sidlen[S_USER] && !memcmp(sid, sids[S_USER], n))
        return 1;
    for (int i = 0; i < NGROUPS; i++)
        if (n == sidlen[groups[i].sid] && !memcmp(sid, sids[groups[i].sid], n))
            return 1;
    return 0;
}

static uint32_t map_generic(uint32_t m, const uint32_t gm[4])
{
    if (m & 0x80000000u) m |= gm[0];    /* GENERIC_READ */
    if (m & 0x40000000u) m |= gm[1];    /* GENERIC_WRITE */
    if (m & 0x20000000u) m |= gm[2];    /* GENERIC_EXECUTE */
    if (m & 0x10000000u) m |= gm[3];    /* GENERIC_ALL */
    return m & 0x0FFFFFFFu;
}

/* NtPrivilegeCheck(token, PRIVILEGE_SET*, result*) */
void nt_privilege_check(struct call *c)
{
    uint32_t st;
    struct handle *h = token_of(c, arg(c, 0), &st);
    if (!h) {
        done(c, st);
        return;
    }
    uint32_t hd[2];                     /* count, control (1: all necessary) */
    uint8_t ps[12 * 64];
    if (peek(c->q.pid, arg(c, 1), hd, 8) || hd[0] > 64 || peek(c->q.pid, arg(c, 1) + 8, ps, 12 * (size_t)hd[0])) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    uint64_t en = *enabled_of(h);
    int any = 0, every = 1;
    for (uint32_t i = 0; i < hd[0]; i++) {
        uint32_t luid, hi, attr;
        memcpy(&luid, ps + 12 * i, 4);
        memcpy(&hi, ps + 4 + 12 * i, 4);
        memcpy(&attr, ps + 8 + 12 * i, 4);
        int on = !hi && luid < 64 && priv_held(luid) && ((en >> luid) & 1);
        if (on)
            attr |= 0x80000000u;        /* SE_PRIVILEGE_USED_FOR_ACCESS */
        memcpy(ps + 8 + 12 * i, &attr, 4);
        any |= on;
        every &= on;
    }
    uint8_t r = (hd[1] & 1) ? (uint8_t)every : (uint8_t)any;
    if (poke(c->q.pid, arg(c, 1) + 8, ps, 12 * (size_t)hd[0]) || poke(c->q.pid, arg(c, 2), &r, 1)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, STATUS_SUCCESS);
}

/* NtAccessCheck(sd, token, desired, GENERIC_MAPPING*, PRIVILEGE_SET*, its len*, granted*, access status*) */
void nt_access_check(struct call *c)
{
    uint32_t st;
    struct handle *h = token_of(c, arg(c, 1), &st);
    if (!h) {
        done(c, st);
        return;
    }
    if (h->x[0] != 2) {
        done(c, STATUS_NO_IMPERSONATION_TOKEN);
        return;
    }
    sids_init();
    int pid = c->q.pid;
    uint32_t gm[4], pslen;
    if (peek(pid, arg(c, 3), gm, 16) || peek(pid, arg(c, 5), &pslen, 4)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (pslen < 20) {                   /* (a PRIVILEGE_SET with room for one: none used) */
        pslen = 20;
        poke(pid, arg(c, 5), &pslen, 4);
        done(c, STATUS_BUFFER_TOO_SMALL);
        return;
    }
    /* the descriptor: self-relative (offsets) or absolute (pointers) */
    uint64_t sd = arg(c, 0);
    uint8_t hdr[40];
    if (!sd || peek(pid, sd, hdr, 8)) {
        done(c, STATUS_INVALID_SECURITY_DESCR);
        return;
    }
    uint16_t ctl;
    memcpy(&ctl, hdr + 2, 2);
    uint64_t owner = 0, dacl = 0;
    if (ctl & 0x8000) {                 /* SE_SELF_RELATIVE */
        uint32_t off[4];
        if (peek(pid, sd + 4, off, 16)) {
            done(c, STATUS_INVALID_SECURITY_DESCR);
            return;
        }
        owner = off[0] ? sd + off[0] : 0;
        dacl = off[3] ? sd + off[3] : 0;
    } else {
        uint64_t p[4];
        if (peek(pid, sd + 8, p, 32)) {
            done(c, STATUS_INVALID_SECURITY_DESCR);
            return;
        }
        owner = p[0];
        dacl = p[3];
    }
    if (!(ctl & 4))                     /* SE_DACL_PRESENT: none, a null DACL: everything */
        dacl = 0;
    uint32_t want = (uint32_t)arg(c, 2), maximum = want & 0x02000000u;
    want = map_generic(want & ~0x02000000u, gm);
    uint32_t granted = 0, denied = 0, all = map_generic(0x10000000u, gm) | 0x001F0000u | 0x01000000u;
    uint8_t osid[68];
    if (owner && !peek(pid, owner, osid, 8) && osid[1] <= 15 && !peek(pid, owner, osid, 8 + 4 * (size_t)osid[1]) &&
        has_sid(osid, 8 + 4 * (size_t)osid[1]))
        granted |= 0x00060000u;         /* (the owner: READ_CONTROL, WRITE_DAC) */
    granted |= want & 0x01000000u;      /* (ACCESS_SYSTEM_SECURITY: an administrator's SeSecurityPrivilege) */
    if (!dacl)
        granted = all;
    else {
        uint8_t acl[8];
        if (peek(pid, dacl, acl, 8)) {
            done(c, STATUS_INVALID_SECURITY_DESCR);
            return;
        }
        uint16_t count;
        memcpy(&count, acl + 4, 2);
        uint64_t at = dacl + 8;
        for (unsigned i = 0; i < count; i++) {
            uint8_t ace[8 + 68];
            uint16_t sz;
            if (peek(pid, at, ace, 8)) {
                done(c, STATUS_INVALID_SECURITY_DESCR);
                return;
            }
            memcpy(&sz, ace + 2, 2);
            if (sz < 8) {
                done(c, STATUS_INVALID_SECURITY_DESCR);
                return;
            }
            size_t sl = sz - 8 < 68 ? (size_t)sz - 8 : 68;
            if ((ace[0] == 0 || ace[0] == 1) && !(ace[1] & 8 /* INHERIT_ONLY */) && sl >= 8 &&
                !peek(pid, at + 8, ace + 8, sl) && sl >= 8 + 4 * (size_t)ace[9] &&
                has_sid(ace + 8, 8 + 4 * (size_t)ace[9])) {
                uint32_t m;
                memcpy(&m, ace + 4, 4);
                m = map_generic(m, gm);
                if (ace[0] == 0)
                    granted |= m & ~denied;
                else
                    denied |= m & ~granted;
            }
            at += sz;
        }
    }
    uint32_t give, status;
    if (maximum) {                      /* (all it may have; what was named besides must be in it) */
        give = granted;
        status = !granted || (want & ~granted) ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
    } else {
        give = want;
        status = (want & ~granted) || !want ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
    }
    if (status != STATUS_SUCCESS)
        give = 0;
    uint32_t ps[5] = { 0, 0, 0, 0, 0 };
    if (poke(pid, arg(c, 4), ps, 20) || poke(pid, arg(c, 6), &give, 4) || poke(pid, arg(c, 7), &status, 4)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, STATUS_SUCCESS);
}

/* NtSetSecurityObject(handle, SECURITY_INFORMATION, descriptor): NOT keeps no object security (its access checks
   are the handles' own), so a new descriptor is taken and kept nowhere (Firefox's sandbox sets its DACLs) */
void nt_set_security_object(struct call *c)
{
    done(c, arg(c, 2) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER);
}

/* NtQuerySecurityObject(handle, SECURITY_INFORMATION, SECURITY_DESCRIPTOR *, length, ULONG *needed): every object's
   the same, as NT's for what this user made: its owner the token's user, its group the machine's None, its DACL
   Everyone's full access (NOT keeps no per-object security; NtAccessCheck allows what this one allows). Self-
   relative, so the same for a 32-bit caller. (Git for Windows refuses a repository whose owner it cannot read as
   its own user: "dubious ownership") */
void nt_query_security_object(struct call *c)
{
    sids_init();
    uint32_t want = (uint32_t)arg(c, 1), room = (uint32_t)arg(c, 3);
    uint8_t b[256] = { 1, 0 };          /* (Revision 1) */
    uint16_t ctl = 0x8000;              /* SE_SELF_RELATIVE */
    size_t n = 20;
    uint32_t off;
    if (want & 1) {                     /* OWNER_SECURITY_INFORMATION */
        off = (uint32_t)n;
        memcpy(b + 4, &off, 4);
        memcpy(b + n, sids[S_USER], sidlen[S_USER]), n += sidlen[S_USER];
    }
    if (want & 2) {                     /* GROUP_SECURITY_INFORMATION */
        off = (uint32_t)n;
        memcpy(b + 8, &off, 4);
        memcpy(b + n, sids[S_NONE], sidlen[S_NONE]), n += sidlen[S_NONE];
    }
    if (want & 4) {                     /* DACL_SECURITY_INFORMATION: one ACCESS_ALLOWED_ACE, Everyone, GENERIC_ALL's */
        uint16_t acesz = (uint16_t)(8 + sidlen[S_EVERYONE]), aclsz = (uint16_t)(8 + acesz), one = 1;
        uint32_t mask = 0x1F01FF;       /* (FILE_ALL_ACCESS) */
        off = (uint32_t)n;
        memcpy(b + 16, &off, 4);
        ctl |= 0x4;                     /* SE_DACL_PRESENT */
        b[n] = 2, b[n + 1] = 0;         /* ACL: AclRevision 2 */
        memcpy(b + n + 2, &aclsz, 2), memcpy(b + n + 4, &one, 2), memset(b + n + 6, 0, 2);
        uint8_t *a = b + n + 8;
        a[0] = 0, a[1] = 0;             /* ACCESS_ALLOWED_ACE_TYPE, no flags */
        memcpy(a + 2, &acesz, 2), memcpy(a + 4, &mask, 4), memcpy(a + 8, sids[S_EVERYONE], sidlen[S_EVERYONE]);
        n += aclsz;
    }
    memcpy(b + 2, &ctl, 2);
    if (arg(c, 4)) {
        uint32_t l = (uint32_t)n;
        if (poke(c->q.pid, arg(c, 4), &l, 4)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
    }
    if (room < n) {
        done(c, 0xC0000023u);           /* STATUS_BUFFER_TOO_SMALL */
        return;
    }
    done(c, poke(c->q.pid, arg(c, 2), b, n) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}
