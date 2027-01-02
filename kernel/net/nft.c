/* Rainyday: nftables, an IPv4 packet filter (the unit CONFIG_NFTABLES;
   ticket 0076). nft(8) speaks it over NETLINK_NETFILTER: tables (families
   ip and inet), chains (base chains of type filter on the five IPv4 hooks,
   with a priority and a policy; regular ones to jump to; nat base chains
   of ip tables, run for a connection's first packet), and rules made of
   expressions.

   The rule throughout: what is taken is enforced. A batch is applied
   whole or not at all, on a copy of the ruleset swapped in at its end;
   anything the filter does not do -- an expression, an attribute, a
   chain type, a set (not yet) -- refuses the whole batch (EOPNOTSUPP).

   Expressions: immediate (verdicts: accept, drop, continue, jump, goto,
   return; data), cmp, range, payload (network and transport header),
   meta (len, protocol, nfproto, l4proto, iif, oif, iifname, oifname,
   iiftype, oiftype, mark), bitwise (mask and xor), byteorder, counter,
   ct state, lookup, reject, masq, nat (snat, dnat), redir.
   Registers as Linux's: four 128-bit ones (NFT_REG_1..4) over sixteen of
   32 bits (NFT_REG32_00..15).

   Hooks (net.c): prerouting and input on every IPv4 packet received
   (lo's too), output and postrouting on every one sent, once its
   interface is known; forward and postrouting on one routed through
   (ip_forward 1). Base chains of a hook run by priority; a drop in any
   ends it. NAT: below, at its section.

   A rule is kept twice: compiled (its expressions, evaluated) and as nft
   sent it (dumped back, the counters' values put in). The first network
   namespace's alone: in another, netlink.c's empty, refusing one answers.

   Everything runs under the big lock: a batch, a dump, a packet. */
#include <stdint.h>
#include "../ownabi.h"
#include "net.h"
#include "nft.h"
#include "socket.h"
#include "../ns.h"
#include "../proc.h"
#include "../cred.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include <asm/clock.h>

/* ---- the ABI's numbers (Linux's, facts of its ABI) ---- */

#define NLMSG_NOOP  1
#define NLMSG_ERROR 2
#define NLMSG_DONE  3
#define NLM_F_REQUEST 0x01
#define NLM_F_MULTI   0x02
#define NLM_F_ACK     0x04
#define NLM_F_ECHO    0x08
#define NLM_F_DUMP    0x300
#define NLM_F_REPLACE 0x100
#define NLM_F_EXCL    0x200
#define NLM_F_CREATE  0x400
#define NLM_F_APPEND  0x800
#define NLA_F_NESTED  0x8000

#define SUBSYS 10                       /* NFNL_SUBSYS_NFTABLES */
#define BATCH_BEGIN 16
#define BATCH_END   17
#define BATCH_GENID 1                   /* NFNL_BATCH_GENID */

enum {
    M_NEWTABLE, M_GETTABLE, M_DELTABLE, M_NEWCHAIN, M_GETCHAIN, M_DELCHAIN,
    M_NEWRULE, M_GETRULE, M_DELRULE, M_NEWSET, M_GETSET, M_DELSET,
    M_NEWSETELEM, M_GETSETELEM, M_DELSETELEM, M_NEWGEN, M_GETGEN, M_TRACE,
    M_NEWOBJ, M_GETOBJ, M_DELOBJ, M_GETOBJ_RESET, M_NEWFLOWTABLE,
    M_GETFLOWTABLE, M_DELFLOWTABLE, M_GETRULE_RESET, M_DESTROYTABLE,
    M_DESTROYCHAIN, M_DESTROYRULE, M_DESTROYSET, M_DESTROYSETELEM,
    M_DESTROYOBJ, M_DESTROYFLOWTABLE,
};

#define FAM_INET 1                      /* NFPROTO_INET */
#define FAM_IPV4 2                      /* NFPROTO_IPV4 */
#define FAM_IPV6 10                     /* NFPROTO_IPV6: run on IPv6 packets (ipv6.c's nft_hook6) */

/* table */
#define TA_NAME 1
#define TA_FLAGS 2
#define TA_USE 3
#define TA_HANDLE 4
#define TA_PAD 5
#define TA_USERDATA 6
#define TA_OWNER 7
#define TA_MAX 7
#define TABLE_DORMANT 1
/* chain */
#define CA_TABLE 1
#define CA_HANDLE 2
#define CA_NAME 3
#define CA_HOOK 4
#define CA_POLICY 5
#define CA_USE 6
#define CA_TYPE 7
#define CA_COUNTERS 8
#define CA_PAD 9
#define CA_FLAGS 10
#define CA_ID 11
#define CA_USERDATA 12
#define CA_MAX 12
#define HA_HOOKNUM 1
#define HA_PRIORITY 2
#define HA_DEV 3
#define HA_MAX 4
#define CHAIN_BASE 1
/* rule */
#define RA_TABLE 1
#define RA_CHAIN 2
#define RA_HANDLE 3
#define RA_EXPRESSIONS 4
#define RA_COMPAT 5
#define RA_POSITION 6
#define RA_USERDATA 7
#define RA_PAD 8
#define RA_ID 9
#define RA_POSITION_ID 10
#define RA_CHAIN_ID 11
#define RA_MAX 11
/* generation */
#define GA_ID 1
#define GA_PROC_PID 2
#define GA_PROC_NAME 3
/* expressions */
#define LIST_ELEM 1
#define EA_NAME 1
#define EA_DATA 2
#define DATA_VALUE 1
#define DATA_VERDICT 2
#define VA_CODE 1
#define VA_CHAIN 2
#define VA_CHAIN_ID 3

/* verdicts */
#define V_DROP 0
#define V_ACCEPT 1
#define V_CONTINUE (-1)
#define V_BREAK (-2)
#define V_JUMP (-3)
#define V_GOTO (-4)
#define V_RETURN (-5)

/* meta keys */
#define MK_LEN 0
#define MK_PROTOCOL 1
#define MK_MARK 3
#define MK_IIF 4
#define MK_OIF 5
#define MK_IIFNAME 6
#define MK_OIFNAME 7
#define MK_IIFTYPE 8
#define MK_OIFTYPE 9
#define MK_NFPROTO 15
#define MK_L4PROTO 16

/* ---- limits ---- */

#define NAME_MAX_ 256                   /* NFT_NAME_MAXLEN, with its NUL */
#define UDATA_MAX 256                   /* NFT_USERDATA_MAXLEN */
#define TABLES_MAX 64
#define CHAINS_MAX 1024                 /* in a table */
#define RULES_MAX 16384                 /* in all */
#define EXPRS_MAX 64                    /* in a rule */
#define RAW_MAX 2048                    /* a rule's expressions, as sent */
#define STACK_MAX 16                    /* jumps deep, as Linux's NFT_JUMP_STACK_SIZE */

/* ---- the ruleset ---- */

struct expr {
    uint8_t kind;
    uint8_t op;                         /* cmp's, range's, byteorder's */
    uint8_t sreg, dreg;                 /* 32-bit word indexes into the registers */
    uint8_t len, size;
    uint32_t a, b;                      /* payload: base, offset; meta: key; immediate: verdict */
    uint64_t jump;                      /* a verdict's chain, a lookup's set, by handle */
    struct chain *to;                   /* ... resolved */
    struct set *set;
    uint64_t packets, bytes;            /* counter */
    uint8_t d1[16], d2[16];             /* cmp, range, immediate data; bitwise mask, xor */
};

enum { E_IMM = 1, E_CMP, E_RANGE, E_PAYLOAD, E_META, E_BITWISE, E_BYTEORDER, E_COUNTER, E_CT, E_LOOKUP, E_REJECT,
       E_XT, E_NAT };                   /* E_NAT: masq, nat, redir and xtables' MASQUERADE, SNAT, DNAT, REDIRECT */                          /* E_XT: an xtables match or target (iptables-nft's "match", "target") */
/* E_XT's kinds (in op) */
enum { XT_TCP = 1, XT_UDP, XT_ICMP, XT_COMMENT, XT_STATE, XT_MULTIPORT, XT_ADDRTYPE, XT_LIMIT, XT_REJECT, XT_LOG,
       XT_NLIMIT, XT_HL, XT_RT, XT_MARK, XT_SETMARK };                     /* (and nftables' own limit and log: XT_NLIMIT, XT_LOG) */

struct rule {
    struct rule *next;
    uint64_t handle;
    uint32_t id;                        /* NFTA_RULE_ID, in its batch */
    uint16_t nexpr, rawlen, udlen;
    uint8_t *raw, *udata;
    struct expr e[];
};

struct chain {
    struct chain *next;
    struct table *table;
    uint64_t handle;
    uint32_t id;                        /* NFTA_CHAIN_ID, in its batch */
    int base;
    int nat;                            /* a base chain of type nat (an ip table's: run for new connections) */
    uint32_t hook, policy;
    int32_t prio;
    uint16_t udlen;
    uint8_t *udata;
    struct rule *rules;
    int vmark, vdepth;                  /* (the loop and depth check's) */
    char name[NAME_MAX_];
};

/* a set's element: its key (zero-padded), flags (NFT_SET_ELEM_INTERVAL_END) */
struct elem {
    uint8_t key[16];
    uint32_t flags;
    uint16_t udlen;
    uint8_t *udata;
};

#define SET_ANONYMOUS 1
#define SET_CONSTANT  2
#define SET_INTERVAL  4
#define SET_CONCAT    0x80
#define ELEM_INTERVAL_END 1
#define ELEMS_MAX 16384

struct set {
    struct set *next;
    struct table *table;
    uint64_t handle;
    uint32_t id;                        /* NFTA_SET_ID, in its batch */
    uint32_t flags, ktype, klen;
    int fresh;                          /* made in this batch (a constant set's elements come with it) */
    uint16_t udlen;
    uint8_t *udata;
    int n, cap;
    struct elem *e;                     /* by key, ascending */
    char name[NAME_MAX_];
};

struct table {
    struct table *next;
    int family;
    uint32_t flags;
    uint64_t handle;
    uint16_t udlen;
    uint8_t *udata;
    struct chain *chains;
    struct set *sets;
    char name[NAME_MAX_];
};


/* each hook's base chains, by priority (rebuilt at each commit) */
#define HOOKS 5
#define HOOK_CHAINS 64
/* a network namespace's filter: its ruleset, and what the hooks run of it */
struct nft_net {
    struct table *tables;               /* the live ruleset */
    uint32_t genid;
    uint64_t next_handle;
    struct chain *hooked[HOOKS][HOOK_CHAINS];   /* IPv4's: ip and inet tables */
    int nhooked[HOOKS];
    struct chain *natc[HOOKS][HOOK_CHAINS];     /* nat chains (ip tables'), run for new connections */
    int nnat[HOOKS];
    struct chain *hooked6[HOOKS][HOOK_CHAINS];  /* IPv6's: ip6 and inet tables */
    int nhooked6[HOOKS];
    int ct_used;                        /* a rule of the live ruleset asks for ct */
    int nat_rules;                      /* the live ruleset has a nat expression (NAT, below) */
};
static struct nft_net first_net = { .genid = 1, .next_handle = 1 };
static struct nft_net none = { .genid = 1, .next_handle = 1 };      /* (a namespace that never had a rule: never written) */

/* the filter of the namespace at hand */
static struct nft_net *nn(void)
{
    struct nft_net *x = net_nif()->nft;
    return x ? x : net_in_first() ? &first_net : &none;
}


/* ---- attributes ---- */

struct nla {
    uint16_t len, type;
};

#define NLA_ALIGN(n) (((n) + 3u) & ~3u)

static const void *nla_data(const struct nla *a) { return a + 1; }
static uint32_t nla_len(const struct nla *a) { return a->len - (uint32_t)sizeof *a; }

/* the attributes of a region by type, 1..max; one beyond max: EOPNOTSUPP
   (not understood, so not taken) */
static int parse(const void *p, uint32_t n, const struct nla **tb, int max)
{
    for (int i = 0; i <= max; i++)
        tb[i] = 0;
    const uint8_t *c = p;
    while (n >= sizeof(struct nla)) {
        const struct nla *a = (const struct nla *)c;
        if (a->len < sizeof *a || a->len > n)
            return -EINVAL;
        int t = a->type & 0x3fff;
        if (t == 0 || t > max)
            return -EOPNOTSUPP;
        tb[t] = a;
        uint32_t step = NLA_ALIGN(a->len);
        if (step >= n)
            break;
        c += step;
        n -= step;
    }
    return 0;
}

static int nested(const struct nla *a, const struct nla **tb, int max)
{
    return parse(nla_data(a), nla_len(a), tb, max);
}

static int be32(const struct nla *a, uint32_t *v)
{
    if (!a || nla_len(a) != 4)
        return -EINVAL;
    uint32_t x;
    memcpy(&x, nla_data(a), 4);
    *v = ntohl(x);
    return 0;
}

static int be64(const struct nla *a, uint64_t *v)
{
    if (!a || nla_len(a) != 8)
        return -EINVAL;
    const uint8_t *b = nla_data(a);
    uint64_t x = 0;
    for (int i = 0; i < 8; i++)
        x = x << 8 | b[i];
    *v = x;
    return 0;
}

/* a name: NUL-ended (or not) within its attribute, at most 255 bytes */
static int str(const struct nla *a, char *out)
{
    if (!a)
        return -EINVAL;
    uint32_t n = nla_len(a);
    const char *s = nla_data(a);
    uint32_t k = 0;
    while (k < n && s[k])
        k++;
    if (k == 0 || k >= NAME_MAX_)
        return -EINVAL;
    memcpy(out, s, k);
    out[k] = 0;
    return 0;
}

static int str_is(const struct nla *a, const char *want)
{
    char s[NAME_MAX_];
    return str(a, s) == 0 && strcmp(s, want) == 0;
}

static int udata(const struct nla *a, uint8_t **out, uint16_t *len)
{
    *out = 0;
    *len = 0;
    if (!a)
        return 0;
    uint32_t n = nla_len(a);
    if (n > UDATA_MAX)
        return -EINVAL;
    if (!n)
        return 0;
    if (!(*out = kmalloc(n)))
        return -ENOMEM;
    memcpy(*out, nla_data(a), n);
    *len = (uint16_t)n;
    return 0;
}

/* ---- the ruleset's objects ---- */

static void rule_free(struct rule *r)
{
    kfree(r->raw);
    kfree(r->udata);
    kfree(r);
}

static void chain_free(struct chain *c)
{
    while (c->rules) {
        struct rule *r = c->rules;
        c->rules = r->next;
        rule_free(r);
    }
    kfree(c->udata);
    kfree(c);
}

static void set_free(struct set *s)
{
    for (int i = 0; i < s->n; i++)
        kfree(s->e[i].udata);
    kfree(s->e);
    kfree(s->udata);
    kfree(s);
}

static void table_free(struct table *t)
{
    while (t->sets) {
        struct set *s = t->sets;
        t->sets = s->next;
        set_free(s);
    }
    while (t->chains) {
        struct chain *c = t->chains;
        t->chains = c->next;
        chain_free(c);
    }
    kfree(t->udata);
    kfree(t);
}

static void all_free(struct table *t)
{
    while (t) {
        struct table *n = t->next;
        table_free(t);
        t = n;
    }
}

static uint8_t *dup(const uint8_t *p, uint32_t n, int *ok)
{
    if (!p || !n)
        return 0;
    uint8_t *c = kmalloc(n);
    if (!c)
        *ok = 0;
    else
        memcpy(c, p, n);
    return c;
}

static struct chain *chain_by_handle(struct table *t, uint64_t h)
{
    for (struct chain *c = t->chains; c; c = c->next)
        if (c->handle == h)
            return c;
    return 0;
}

static struct set *set_by_handle(struct table *t, uint64_t h)
{
    for (struct set *s = t->sets; s; s = s->next)
        if (s->handle == h)
            return s;
    return 0;
}

/* a jump's chain pointers, a lookup's set, from their handles (after a copy) */
static void resolve(struct table *all)
{
    for (struct table *t = all; t; t = t->next)
        for (struct chain *c = t->chains; c; c = c->next)
            for (struct rule *r = c->rules; r; r = r->next)
                for (int i = 0; i < r->nexpr; i++)
                    if (r->e[i].kind == E_IMM && (r->e[i].a == (uint32_t)V_JUMP || r->e[i].a == (uint32_t)V_GOTO))
                        r->e[i].to = chain_by_handle(t, r->e[i].jump);
                    else if (r->e[i].kind == E_LOOKUP)
                        r->e[i].set = set_by_handle(t, r->e[i].jump);
}

/* a deep copy of the ruleset (0 and *err: out of memory) */
static struct table *copy_all(struct table *src, int *err)
{
    struct table *head = 0, **tp = &head;
    int ok = 1;
    for (struct table *t = src; t && ok; t = t->next) {
        struct table *nt = kmalloc(sizeof *nt);
        if (!nt) {
            ok = 0;
            break;
        }
        *nt = *t;
        nt->next = 0;
        nt->chains = 0;
        nt->udata = dup(t->udata, t->udlen, &ok);
        nt->sets = 0;
        *tp = nt;
        tp = &nt->next;
        struct set **sp = &nt->sets;
        for (struct set *s = t->sets; s && ok; s = s->next) {
            struct set *ns = kmalloc(sizeof *ns);
            if (!ns) {
                ok = 0;
                break;
            }
            *ns = *s;
            ns->next = 0;
            ns->table = nt;
            ns->id = 0;
            ns->fresh = 0;
            ns->udata = dup(s->udata, s->udlen, &ok);
            ns->e = s->cap ? kmalloc((size_t)s->cap * sizeof *s->e) : 0;
            if (s->cap && !ns->e) {
                ns->n = 0;
                ok = 0;
            } else {
                for (int i = 0; i < s->n; i++) {
                    ns->e[i] = s->e[i];
                    ns->e[i].udata = dup(s->e[i].udata, s->e[i].udlen, &ok);
                }
            }
            *sp = ns;
            sp = &ns->next;
        }
        struct chain **cp = &nt->chains;
        for (struct chain *c = t->chains; c && ok; c = c->next) {
            struct chain *nc = kmalloc(sizeof *nc);
            if (!nc) {
                ok = 0;
                break;
            }
            *nc = *c;
            nc->next = 0;
            nc->rules = 0;
            nc->table = nt;
            nc->id = 0;
            nc->udata = dup(c->udata, c->udlen, &ok);
            *cp = nc;
            cp = &nc->next;
            struct rule **rp = &nc->rules;
            for (struct rule *r = c->rules; r && ok; r = r->next) {
                size_t sz = sizeof *r + (size_t)r->nexpr * sizeof r->e[0];
                struct rule *nr = kmalloc(sz);
                if (!nr) {
                    ok = 0;
                    break;
                }
                memcpy(nr, r, sz);
                nr->next = 0;
                nr->id = 0;
                nr->raw = dup(r->raw, r->rawlen, &ok);
                nr->udata = dup(r->udata, r->udlen, &ok);
                *rp = nr;
                rp = &nr->next;
            }
        }
    }
    if (!ok) {
        all_free(head);
        *err = -ENOMEM;
        return 0;
    }
    resolve(head);
    return head;
}

/* connection tracking's flows (below, at the evaluation) */
#define CT_INVALID     1
#define CT_ESTABLISHED 2
#define CT_RELATED     4
#define CT_NEW         8
#define CT_MAX     8192                 /* connections known at once, all namespaces' together */
#define CT_BUCKETS 2048

struct flow {
    uint8_t used, proto, replied, closing;
    uint8_t src[16], dst[16];           /* the first packet's way (IPv4 as ::ffff:a.b.c.d) */
    uint16_t sport, dport;              /* (an echo: its identifier in both) */
    uint64_t expires;
    struct ns *net;                     /* the network namespace that saw it */
    int next;                           /* the next in its hash chain (index + 1) */
};

static struct flow flows[CT_MAX];
static int ct_head[CT_BUCKETS];         /* the chains' heads (index + 1; 0: none) */
static int ct_hand;                     /* where a free place is looked for next */
static void ct_unlink(struct flow *f);
static void nat_flush(struct ns *net);

static void flows_forget(struct ns *net)
{
    for (int i = 0; i < CT_MAX; i++)
        if (flows[i].used && flows[i].net == net)
            ct_unlink(&flows[i]);
}

/* the hooks' chains, by priority (base chains of tables not dormant) */
static void rehook(void)
{
    int had = nn()->ct_used;
    nn()->ct_used = nn()->nat_rules = 0;
    for (struct table *t = nn()->tables; t; t = t->next)
        for (struct chain *c = t->chains; c; c = c->next)
            for (struct rule *r = c->rules; r; r = r->next)
                for (int i = 0; i < r->nexpr; i++) {
                    nn()->ct_used |= r->e[i].kind == E_CT || (r->e[i].kind == E_XT && r->e[i].op == XT_STATE);
                    nn()->nat_rules |= r->e[i].kind == E_NAT;
                }
    nn()->ct_used |= nn()->nat_rules; /* (NAT's bindings come with conntrack's flows) */
    if (had && !nn()->ct_used) {
        flows_forget(net_now());        /* (tracking stops; what it knew goes) */
        nat_flush(net_now());
    }
    for (int h = 0; h < HOOKS; h++)
        nn()->nhooked[h] = nn()->nhooked6[h] = nn()->nnat[h] = 0;
    for (struct table *t = nn()->tables; t; t = t->next) {
        if ((t->flags & TABLE_DORMANT) || t->family != FAM_IPV4)
            continue;
        for (struct chain *c = t->chains; c; c = c->next) {
            if (!c->base || !c->nat || c->hook >= HOOKS || nn()->nnat[c->hook] >= HOOK_CHAINS)
                continue;
            int i = nn()->nnat[c->hook]++;
            while (i > 0 && nn()->natc[c->hook][i - 1]->prio > c->prio) {
                nn()->natc[c->hook][i] = nn()->natc[c->hook][i - 1];
                i--;
            }
            nn()->natc[c->hook][i] = c;
        }
    }
    for (struct table *t = nn()->tables; t; t = t->next) {
        if (t->flags & TABLE_DORMANT)
            continue;
        for (int six = 0; six < 2; six++) {
            if (t->family == (six ? FAM_IPV4 : FAM_IPV6))
                continue;               /* (ip: IPv4's alone; ip6: IPv6's; inet: both) */
            for (struct chain *c = t->chains; c; c = c->next) {
                int *nh = six ? nn()->nhooked6 : nn()->nhooked;
                if (!c->base || c->nat || c->hook >= HOOKS || nh[c->hook] >= HOOK_CHAINS)
                    continue;
                struct chain **v = six ? nn()->hooked6[c->hook] : nn()->hooked[c->hook];
                int i = nh[c->hook]++;
                while (i > 0 && v[i - 1]->prio > c->prio) {
                    v[i] = v[i - 1];
                    i--;
                }
                v[i] = c;
            }
        }
    }
}

/* ---- evaluation ---- */

struct pkt {
    const uint8_t *ip;
    size_t len;
    int iif, oif;                       /* interface indexes; 0: none */
    uint32_t ct;                        /* its ct state's bit (CT_*) */
    uint8_t v6, l4proto;                /* IPv6; the upper layer's protocol (past IPv6's extension headers) */
    size_t l4off, total;                /* where it starts (0: none, a later fragment); the packet's length */
};

/* the upper layer of an IPv4 or IPv6 packet: its protocol, where it
   starts (0: none: a later fragment, a header past the end) and the
   packet's length by its header (no more than len) */
static void l4_find(const uint8_t *ip, size_t len, int v6, uint8_t *proto, size_t *off, size_t *total)
{
    *off = 0;
    if (!v6) {
        size_t hl = (size_t)(ip[0] & 15) * 4, t = (size_t)ip[2] << 8 | ip[3];
        *total = t < len ? t : len;
        *proto = ip[9];
        if ((((size_t)ip[6] << 8 | ip[7]) & 0x1FFF) == 0 && hl >= 20 && hl <= *total)
            *off = hl;
        return;
    }
    size_t t = 40 + ((size_t)ip[4] << 8 | ip[5]);
    *total = t < len ? t : len;
    uint8_t nh = ip[6];
    size_t at = 40;
    for (int k = 0; k < 8 && (nh == 0 || nh == 43 || nh == 60 || nh == 44); k++) {
        if (at + 8 > *total)
            break;
        if (nh == 44) {                 /* a fragment: the first one's upper layer, else none */
            if ((((size_t)ip[at + 2] << 8 | ip[at + 3]) & 0xFFF8) != 0) {
                *proto = ip[at];
                return;
            }
            nh = ip[at];
            at += 8;
            continue;
        }
        size_t el = ((size_t)ip[at + 1] + 1) * 8;
        nh = ip[at];
        at += el;
    }
    *proto = nh;
    if (at <= *total && nh != 0 && nh != 43 && nh != 60 && nh != 44)
        *off = at;
}

static void pkt_init(struct pkt *p, const uint8_t *ip, size_t len, int iif, int oif, int v6)
{
    p->ip = ip, p->len = len, p->iif = iif, p->oif = oif, p->v6 = (uint8_t)v6;
    l4_find(ip, len, v6, &p->l4proto, &p->l4off, &p->total);
}

/* ---- connection tracking (for ct state), while a rule asks for it ----

   A flow, either way: TCP and UDP by addresses and ports, an ICMP echo by
   its identifier, anything else by addresses and protocol. Looked up at
   prerouting and output; a new one kept only once its packet has passed
   input or postrouting (as Linux's confirmation: a dropped packet leaves
   nothing). An ICMP error quoting a tracked flow is related. Timeouts:
   Linux's defaults. */


/* the packet being looked at, between its two hooks */
static struct {
    int pending;                        /* a new flow, to keep if the packet passes */
    struct flow f;
    uint32_t state;
    uint32_t mark;                      /* its mark, from prerouting or output (SO_MARK's) to postrouting */
} cur;

/* a packet's flow key: addresses (IPv4 as ::ffff:a.b.c.d), protocol,
   ports or an echo's identifier; an ICMP error: its quoted packet in
   inner. -1: not trackable (invalid); 1: not tracked (IPv6's neighbour
   discovery and the like: new, no flow kept) */
static int ct_key(const uint8_t *ip, size_t len, int v6, uint8_t *proto, uint8_t *src, uint8_t *dst,
                  uint16_t *sport, uint16_t *dport, uint8_t *tflags, int *icmp_err, const uint8_t **inner)
{
    size_t off, total;
    l4_find(ip, len, v6, proto, &off, &total);
    memset(src, 0, 16);
    memset(dst, 0, 16);
    if (v6) {
        memcpy(src, ip + 8, 16);
        memcpy(dst, ip + 24, 16);
    } else {
        src[10] = src[11] = dst[10] = dst[11] = 0xFF;
        memcpy(src + 12, ip + 12, 4);
        memcpy(dst + 12, ip + 16, 4);
    }
    *sport = *dport = 0;
    *tflags = 0;
    *icmp_err = 0;
    if (!off)
        return -1;                      /* a later fragment */
    const uint8_t *l4 = ip + off;
    size_t l4len = total - off;
    if (*proto == 6 || *proto == 17) {
        if (l4len < 4 || (*proto == 6 && l4len < 14))
            return -1;
        *sport = (uint16_t)(l4[0] << 8 | l4[1]);
        *dport = (uint16_t)(l4[2] << 8 | l4[3]);
        if (*proto == 6)
            *tflags = l4[13];
    } else if (*proto == 1 && !v6) {
        if (l4len < 8)
            return -1;
        uint8_t type = l4[0];
        if (type == 8 || type == 0) {   /* echo request, reply: by identifier */
            *sport = *dport = (uint16_t)(l4[4] << 8 | l4[5]);
        } else if (type == 3 || type == 11 || type == 12) {
            *icmp_err = 1;              /* an error, quoting the packet it is about */
            *inner = l4 + 8;
            if (l4len < 8 + 20 + 8)
                return -1;
        } else {
            return -1;
        }
    } else if (*proto == 58 && v6) {
        if (l4len < 8)
            return -1;
        uint8_t type = l4[0];
        if (type == 128 || type == 129) {
            *sport = *dport = (uint16_t)(l4[4] << 8 | l4[5]);
        } else if (type >= 1 && type <= 4) {
            *icmp_err = 1;
            *inner = l4 + 8;
            if (l4len < 8 + 40 + 8)
                return -1;
        } else if (type >= 130) {
            return 1;                   /* (neighbour and router discovery, MLD: untracked, as Linux) */
        } else {
            return -1;
        }
    }
    return 0;
}

static unsigned ct_bucket(uint8_t proto, const uint8_t *a, const uint8_t *b, uint16_t pa, uint16_t pb)
{
    uint32_t ha = 0, hb = 0;
    for (int i = 0; i < 16; i += 4) {
        uint32_t x, y;
        memcpy(&x, a + i, 4);
        memcpy(&y, b + i, 4);
        ha = ha * 2654435761u ^ x;
        hb = hb * 2654435761u ^ y;
    }
    if (ha > hb || (ha == hb && pa > pb)) {     /* the same bucket either way */
        uint32_t t = ha; ha = hb; hb = t;
        uint16_t u = pa; pa = pb; pb = u;
    }
    uint32_t h = ha * 2654435761u ^ (hb + 0x9e3779b9u) * 40503u ^ ((uint32_t)pa << 16 | pb) * 2246822519u ^ proto;
    return (h ^ h >> 15) % CT_BUCKETS;
}

static unsigned ct_bucket_of(const struct flow *f)
{
    return ct_bucket(f->proto, f->src, f->dst, f->sport, f->dport);
}

static void ct_unlink(struct flow *f)
{
    int i = (int)(f - flows) + 1, *p = &ct_head[ct_bucket_of(f)];
    while (*p && *p != i)
        p = &flows[*p - 1].next;
    if (*p)
        *p = f->next;
    f->used = 0;
}

/* the flow of a key, and which way (1: the reply's) */
static struct flow *ct_find(uint8_t proto, const uint8_t *src, const uint8_t *dst, uint16_t sport, uint16_t dport,
                            int *reply)
{
    for (int i = ct_head[ct_bucket(proto, src, dst, sport, dport)]; i;) {
        struct flow *f = &flows[i - 1];
        i = f->next;
        if (ticks >= f->expires) {
            ct_unlink(f);
            continue;
        }
        if (f->proto != proto || f->net != net_now())
            continue;
        if (!memcmp(f->src, src, 16) && !memcmp(f->dst, dst, 16) && f->sport == sport && f->dport == dport) {
            *reply = 0;
            return f;
        }
        if (!memcmp(f->src, dst, 16) && !memcmp(f->dst, src, 16) && f->sport == dport && f->dport == sport) {
            *reply = 1;
            return f;
        }
    }
    return 0;
}

static uint64_t ct_timeout(const struct flow *f)
{
    uint64_t s;
    if (f->proto == 6)
        s = f->closing ? 10 : f->replied ? 432000 : 120;     /* (close, established, syn sent) */
    else if (f->proto == 17)
        s = f->replied ? 120 : 30;
    else
        s = 30;
    return ticks + s * HZ;
}

static void nat_canon(uint8_t proto, uint8_t *s16, uint8_t *d16, uint16_t *sp, uint16_t *dp);

/* the state of a packet at prerouting or output */
static void ct_look(const uint8_t *ip, size_t len, int v6)
{
    cur.pending = 0;
    uint8_t proto, tf, src[16], dst[16];
    uint16_t sp, dp;
    int err, reply;
    const uint8_t *in = 0;
    int k = ct_key(ip, len, v6, &proto, src, dst, &sp, &dp, &tf, &err, &in);
    if (k == 0 && !v6 && !err)
        nat_canon(proto, src, dst, &sp, &dp);
    if (k != 0) {
        cur.state = k > 0 ? CT_NEW : CT_INVALID;
        return;
    }
    if (err) {                          /* related, if what it quotes is tracked */
        uint8_t ip2, tf2, s2[16], d2[16];
        uint16_t sp2, dp2;
        int e2;
        const uint8_t *x;
        size_t inlen = len - (size_t)(in - ip);
        cur.state = CT_INVALID;
        if ((in[0] >> 4) == (v6 ? 6 : 4) && ct_key(in, inlen, v6, &ip2, s2, d2, &sp2, &dp2, &tf2, &e2, &x) == 0 &&
            !e2) {
            if (!v6)
                nat_canon(ip2, s2, d2, &sp2, &dp2);
            if (ct_find(ip2, s2, d2, sp2, dp2, &reply))
                cur.state = CT_RELATED;
        }
        return;
    }
    struct flow *f = ct_find(proto, src, dst, sp, dp, &reply);
    if (f && f->closing && proto == 6 && (tf & 0x12) == 0x02) {
        ct_unlink(f);                   /* (the ports used again: a new connection, as Linux's) */
        f = 0;
    }
    if (f) {
        if (reply)
            f->replied = 1;
        if (proto == 6 && (tf & 0x05))  /* FIN or RST: closing */
            f->closing = 1;
        f->expires = ct_timeout(f);
        cur.state = f->replied ? CT_ESTABLISHED : CT_NEW;
        return;
    }
    if (proto == 6 && (tf & 0x04)) {    /* a RST of nothing tracked */
        cur.state = CT_INVALID;
        return;
    }
    memset(&cur.f, 0, sizeof cur.f);
    cur.f.used = 1;
    cur.f.net = net_now();
    cur.f.proto = proto;
    memcpy(cur.f.src, src, 16);
    memcpy(cur.f.dst, dst, 16);
    cur.f.sport = sp;
    cur.f.dport = dp;
    cur.f.expires = ct_timeout(&cur.f);
    cur.pending = 1;
    cur.state = CT_NEW;
}

/* the packet passed: a new flow kept. All places taken: over a closing or
   an unanswered one (as Linux's early drop). It must not go unkept
   lightly: over lo the same packet is looked at again on its way in, and
   a flow not known there is new to the nat chains (Docker's published
   ports: such a SYN went to the container, its answer nowhere). */
static void ct_confirm(void)
{
    if (!cur.pending)
        return;
    cur.pending = 0;
    int reply;
    if (ct_find(cur.f.proto, cur.f.src, cur.f.dst, cur.f.sport, cur.f.dport, &reply))
        return;                         /* (over lo: kept on its way out already) */
    int at = -1, spare = -1;
    for (int k = 0, more = 64; k < CT_MAX && more; k++) {
        int j = (ct_hand + k) % CT_MAX;
        if (!flows[j].used || ticks >= flows[j].expires) {
            at = j;
            break;
        }
        if (spare < 0 && (flows[j].closing || !flows[j].replied))
            spare = j;
        if (spare >= 0)
            more--;                     /* (a free one a little further is better) */
    }
    if (at < 0)
        at = spare;
    if (at < 0)
        return;
    if (flows[at].used)
        ct_unlink(&flows[at]);
    flows[at] = cur.f;
    int *head = &ct_head[ct_bucket_of(&flows[at])];
    flows[at].next = *head;
    *head = at + 1;
    ct_hand = (at + 1) % CT_MAX;
}

static uint32_t get32b(const uint8_t *b);

/* ---- NAT (IPv4): masquerade, snat, dnat, redirect ----

   A binding per connection, made when its first packet meets a nat
   rule (nat chains run for a connection's first packet alone, as
   Linux's), kept as long as conntrack would keep its flow. It holds the
   connection's two tuples: the original (as its first packet came) and
   the reply (as answers come back, NAT's changes in it). Packets change
   at the hooks Linux changes them: the destination at prerouting and
   output (dnat, redirect; an answer's, back to the original source), the
   source at postrouting and input (snat, masquerade; an answer's, back to
   the original destination). An ICMP error about a connection changes
   with it, its quoted packet too. A forwarded packet's fragments are put
   together first (net.c). IPv4 alone: an ip6 or inet table's nat chain
   takes no rules. Conntrack's flows stay as the connection's first
   packet saw them; an answer is looked up as it would be without NAT. */

#define NAT_MAX  4096
#define NAT_HASH 1024
#define NAT_SNAT 0                      /* (NFT_NAT_SNAT, NFT_NAT_DNAT: nftables' numbers) */
#define NAT_DNAT 1
#define NAT_MASQ 2
#define NAT_REDIR 3
#define NATF_MAP_IPS 1                  /* NF_NAT_RANGE_*: addresses given, ports given, */
#define NATF_PROTO 2                    /* ports chosen at random, persistent (one address a */
#define NATF_RANDOM 4                   /* source: what the pick here does anyway), fully random */
#define NATF_PERSISTENT 8
#define NATF_RANDOM_FULLY 16
#define NATF_TAKEN (NATF_MAP_IPS | NATF_PROTO | NATF_RANDOM | NATF_PERSISTENT | NATF_RANDOM_FULLY)

struct nat {
    uint8_t used, proto, replied, closing;
    uint32_t os, od, rs, rd;            /* the original's source and destination; the reply's */
    uint16_t osp, odp, rsp, rdp;        /* ports (an echo: its identifier, in both) */
    uint64_t expires;
    int no, nr;                         /* the next in its original's, its reply's hash chain (index + 1) */
    struct ns *net;
};

static struct nat nats[NAT_MAX];
static int nat_ho[NAT_HASH], nat_hr[NAT_HASH];  /* the chains' heads (index + 1; 0: none) */
static int nat_count;                   /* places in use (expired ones until taken again) */
static int nat_hand;                    /* where a free place is looked for next */

/* the packet at hand's mark (a forwarded one is routed by it: ip rule fwmark) */
uint32_t nft_mark(void)
{
    return cur.mark;
}

int nft_nat_on(void)
{
    return nn()->nat_rules || nat_count;
}

/* a packet's tuple: ports 1: TCP's or UDP's (at l4 + 0 and 2), 2: an
   ICMP echo's identifier (at l4 + 4, as both), 0: none */
struct tup {
    uint8_t proto;
    int ports, icmp_err;
    uint32_t s, d;
    uint16_t sp, dp;
    size_t l4, total;
};

static void put32b(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)(v >> 24), b[1] = (uint8_t)(v >> 16), b[2] = (uint8_t)(v >> 8), b[3] = (uint8_t)v;
}

/* 0, or -1: not one NAT can change (a later fragment, a short header, an ICMP neither echo nor error) */
static int tup_of(const uint8_t *ip, size_t len, struct tup *t)
{
    l4_find(ip, len, 0, &t->proto, &t->l4, &t->total);
    t->s = get32b(ip + 12);
    t->d = get32b(ip + 16);
    t->sp = t->dp = 0;
    t->ports = t->icmp_err = 0;
    if (!t->l4)
        return -1;
    const uint8_t *l4 = ip + t->l4;
    size_t n = t->total - t->l4;
    if (t->proto == 6 || t->proto == 17) {
        if (n < (t->proto == 6 ? 20u : 8u))
            return -1;
        t->sp = (uint16_t)(l4[0] << 8 | l4[1]);
        t->dp = (uint16_t)(l4[2] << 8 | l4[3]);
        t->ports = 1;
    } else if (t->proto == 1) {
        if (n < 8)
            return -1;
        if (l4[0] == 8 || l4[0] == 0) {
            t->sp = t->dp = (uint16_t)(l4[4] << 8 | l4[5]);
            t->ports = 2;
        } else if (l4[0] == 3 || l4[0] == 11 || l4[0] == 12) {
            if (n < 8 + 20 + 8)
                return -1;
            t->icmp_err = 1;
        } else {
            return -1;
        }
    }
    return 0;
}

/* the tuple of the packet an ICMP error quotes */
static int inner_tup(const uint8_t *ip, const struct tup *o, struct tup *t)
{
    const uint8_t *q = ip + o->l4 + 8;
    size_t qn = o->total - o->l4 - 8, qh = (size_t)(q[0] & 15) * 4;
    if ((q[0] >> 4) != 4 || qh < 20 || qh + 4 > qn)
        return -1;
    memset(t, 0, sizeof *t);
    t->proto = q[9];
    t->s = get32b(q + 12);
    t->d = get32b(q + 16);
    t->total = qn;
    if (((q[6] & 0x1F) | q[7]) != 0)
        return -1;
    t->l4 = qh;
    if (t->proto == 6 || t->proto == 17) {
        t->sp = (uint16_t)(q[qh] << 8 | q[qh + 1]);
        t->dp = (uint16_t)(q[qh + 2] << 8 | q[qh + 3]);
        t->ports = 1;
    } else if (t->proto == 1 && qh + 8 <= qn && (q[qh] == 8 || q[qh] == 0)) {
        t->sp = t->dp = (uint16_t)(q[qh + 4] << 8 | q[qh + 5]);
        t->ports = 2;
    } else if (t->proto == 1) {
        return -1;                      /* (an error about an error: none are sent) */
    }
    return 0;
}

static unsigned nat_hash(uint8_t proto, uint32_t s, uint32_t d, uint16_t sp, uint16_t dp)
{
    uint32_t h = s * 2654435761u ^ (d + 0x9e3779b9u) * 40503u ^ ((uint32_t)sp << 16 | dp) * 2246822519u ^ proto;
    return (h ^ h >> 15) % NAT_HASH;
}

/* the binding whose original (r 0) or reply (r 1) tuple this is: index + 1, 0: none */
static int nat_lookup(int r, uint8_t proto, uint32_t s, uint32_t d, uint16_t sp, uint16_t dp)
{
    for (int i = (r ? nat_hr : nat_ho)[nat_hash(proto, s, d, sp, dp)]; i;) {
        const struct nat *n = &nats[i - 1];
        if (n->used && ticks < n->expires && n->proto == proto && n->net == net_now() &&
            (r ? n->rs == s && n->rd == d && n->rsp == sp && n->rdp == dp
               : n->os == s && n->od == d && n->osp == sp && n->odp == dp))
            return i;
        i = r ? n->nr : n->no;
    }
    return 0;
}

/* a tuple's binding, changed by NAT or not yet: *dir 0 the original's way, 1 the reply's */
static int nat_which(uint8_t proto, uint32_t s, uint32_t d, uint16_t sp, uint16_t dp, int *dir)
{
    int i;
    if (!nat_count)
        return 0;
    if ((i = nat_lookup(0, proto, s, d, sp, dp)) || (i = nat_lookup(1, proto, d, s, dp, sp))) {
        *dir = 0;
        return i;
    }
    if ((i = nat_lookup(1, proto, s, d, sp, dp)) || (i = nat_lookup(0, proto, d, s, dp, sp))) {
        *dir = 1;
        return i;
    }
    return 0;
}

static void nat_unlink(int i)
{
    struct nat *n = &nats[i - 1];
    int *p = &nat_ho[nat_hash(n->proto, n->os, n->od, n->osp, n->odp)];
    while (*p && *p != i)
        p = &nats[*p - 1].no;
    if (*p)
        *p = n->no;
    p = &nat_hr[nat_hash(n->proto, n->rs, n->rd, n->rsp, n->rdp)];
    while (*p && *p != i)
        p = &nats[*p - 1].nr;
    if (*p)
        *p = n->nr;
    n->used = 0;
    nat_count--;
}

static void nat_flush(struct ns *net)
{
    for (int i = 0; i < NAT_MAX; i++)
        if (nats[i].used && nats[i].net == net)
            nat_unlink(i + 1);
}

/* a namespace gone: its ruleset, flows and bindings */
void nft_ns_gone(struct netif *f, struct ns *n)
{
    flows_forget(n);
    nat_flush(n);
    if (f->nft)
        all_free(f->nft->tables);
    kfree(f->nft);
}

/* a new binding, in a free place, over an expired one or, all live, over a
   closing or an unanswered one (none: the connection is unchanged after its first packet) */
static int nat_insert(const struct nat *x)
{
    int at = -1, spare = -1;
    for (int k = 0, more = 64; k < NAT_MAX && more; k++) {
        int j = (nat_hand + k) % NAT_MAX;
        if (!nats[j].used || ticks >= nats[j].expires) {
            at = j;
            break;
        }
        if (spare < 0 && (nats[j].closing || !nats[j].replied))
            spare = j;
        if (spare >= 0)
            more--;
    }
    if (at < 0)
        at = spare;
    if (at < 0)
        return 0;
    struct nat *n = &nats[at];
    if (n->used)
        nat_unlink(at + 1);
    *n = *x;
    n->used = 1;
    n->net = net_now();
    unsigned ho = nat_hash(n->proto, n->os, n->od, n->osp, n->odp);
    unsigned hr = nat_hash(n->proto, n->rs, n->rd, n->rsp, n->rdp);
    n->no = nat_ho[ho];
    nat_ho[ho] = at + 1;
    n->nr = nat_hr[hr];
    nat_hr[hr] = at + 1;
    nat_count++;
    nat_hand = (at + 1) % NAT_MAX;
    return at + 1;
}

static uint64_t nat_timeout(const struct nat *n)
{
    uint64_t s;
    if (n->proto == 6)
        s = n->closing ? 10 : n->replied ? 432000 : 120;
    else if (n->proto == 17)
        s = n->replied ? 180 : 30;      /* (a little past conntrack's: the flow goes first) */
    else
        s = 30;
    return ticks + s * HZ;
}

/* conntrack's key of a packet under NAT: as it would be without (an
   answer: the reverse of the original; the original, changed already: as it came) */
static void nat_canon(uint8_t proto, uint8_t *s16, uint8_t *d16, uint16_t *sp, uint16_t *dp)
{
    int dir, i = nat_which(proto, get32b(s16 + 12), get32b(d16 + 12), *sp, *dp, &dir);
    if (!i)
        return;
    const struct nat *n = &nats[i - 1];
    put32b(s16 + 12, dir ? n->od : n->os);
    put32b(d16 + 12, dir ? n->os : n->od);
    *sp = dir ? n->odp : n->osp;
    *dp = dir ? n->osp : n->odp;
}

/* a checksum after len bytes (even) at o became those at n (RFC 1624); UDP's 0: none */
static void csum_adj(uint8_t *sum, const uint8_t *o, const uint8_t *n, size_t len, int udp)
{
    if (udp && !sum[0] && !sum[1])
        return;
    uint32_t c = (uint16_t)~(sum[0] << 8 | sum[1]);
    for (size_t i = 0; i < len; i += 2) {
        c += (uint16_t)~(o[i] << 8 | o[i + 1]);
        c += (uint16_t)(n[i] << 8 | n[i + 1]);
    }
    while (c >> 16)
        c = (c & 0xFFFF) + (c >> 16);
    uint16_t r = (uint16_t)~c;
    if (udp && r == 0)
        r = 0xFFFF;
    sum[0] = (uint8_t)(r >> 8);
    sum[1] = (uint8_t)r;
}

/* an IPv4 packet's source (src) or destination changed: its address, and
   its port (ports 1) or echo identifier (2), past l4 (0: address alone);
   the checksums with them */
static void nat_set(uint8_t *ip, size_t total, size_t l4, uint8_t proto, int ports, int src, uint32_t a, uint16_t port)
{
    uint8_t na[4], np[2] = { (uint8_t)(port >> 8), (uint8_t)port };
    put32b(na, a);
    uint8_t *at = ip + (src ? 12 : 16), *ck = 0;
    int udp = 0;
    if (l4 && proto == 6 && total >= l4 + 18)
        ck = ip + l4 + 16;
    else if (l4 && proto == 17 && total >= l4 + 8)
        ck = ip + l4 + 6, udp = 1;
    if (memcmp(at, na, 4)) {
        if (ck)
            csum_adj(ck, at, na, 4, udp);
        memcpy(at, na, 4);
    }
    if (l4 && ports == 1) {
        uint8_t *pp = ip + l4 + (src ? 0 : 2);
        if (memcmp(pp, np, 2)) {
            if (ck)
                csum_adj(ck, pp, np, 2, udp);
            memcpy(pp, np, 2);
        }
    } else if (l4 && ports == 2 && total >= l4 + 8) {
        uint8_t *pp = ip + l4 + 4;
        if (memcmp(pp, np, 2)) {
            csum_adj(ip + l4 + 2, pp, np, 2, 0);
            memcpy(pp, np, 2);
        }
    }
    size_t hl = (size_t)(ip[0] & 15) * 4;
    ip[10] = ip[11] = 0;
    uint16_t s = inet_checksum(ip, hl, 0);
    memcpy(ip + 10, &s, 2);
}

/* an ICMP error's quoted packet made src:sp -> d:dp; the ICMP checksum again */
static void nat_set_inner(uint8_t *ip, const struct tup *o, const struct tup *q, uint32_t s, uint16_t sp, uint32_t d,
                          uint16_t dp)
{
    uint8_t *qp = ip + o->l4 + 8;
    nat_set(qp, q->total, q->l4, q->proto, q->ports, 1, s, sp);
    nat_set(qp, q->total, q->l4, q->proto, q->ports, 0, d, dp);
    ip[o->l4 + 2] = ip[o->l4 + 3] = 0;
    uint16_t c = inet_checksum(ip + o->l4, o->total - o->l4, 0);
    memcpy(ip + o->l4 + 2, &c, 2);
}

/* the packet between its hooks: its binding and way, or a new
   connection's binding being made (fresh) */
static struct {
    int idx, dir, err;                  /* the binding (index + 1; 0: none), the reply's way, an ICMP error */
    int fresh, bound;                   /* a new connection (nf); a nat rule took it at this hook */
    struct nat nf;
    struct tup t;
    uint8_t *ip;
    int hook, iif, oif;
} nc;

/* prerouting and output, after conntrack looked: a known connection's
   packet changed (its destination); a new one's made ready for the nat chains */
static void nat_dst_stage(uint8_t *ip, size_t len)
{
    nc.idx = nc.err = nc.fresh = 0;
    struct tup t;
    if (tup_of(ip, len, &t) < 0)
        return;
    if (t.icmp_err) {
        struct tup q;
        int dir, i;
        if (inner_tup(ip, &t, &q) < 0 || !(i = nat_which(q.proto, q.s, q.d, q.sp, q.dp, &dir)))
            return;
        const struct nat *n = &nats[i - 1];
        nc.idx = i;
        nc.dir = !dir;                  /* (about a packet the other way) */
        nc.err = 1;
        nc.t = t;
        if (nc.dir) {                   /* back to the original source, quoting its packet as it sent it */
            nat_set_inner(ip, &t, &q, n->os, n->osp, n->od, n->odp);
            nat_set(ip, t.total, 0, 1, 0, 0, n->os, 0);
        } else {                        /* from it about an answer: the answer as it came */
            nat_set_inner(ip, &t, &q, n->rs, n->rsp, n->rd, n->rdp);
            nat_set(ip, t.total, 0, 1, 0, 0, n->rs, 0);
        }
        return;
    }
    int dir, i = nat_which(t.proto, t.s, t.d, t.sp, t.dp, &dir);
    if (i) {
        struct nat *n = &nats[i - 1];
        nc.idx = i;
        nc.dir = dir;
        nc.t = t;
        if (dir)
            n->replied = 1;
        if (t.proto == 6 && (ip[t.l4 + 13] & 0x05))
            n->closing = 1;
        else if (t.proto == 6 && (ip[t.l4 + 13] & 0x12) == 0x02)
            n->closing = 0;             /* (the ports used again: kept as long as any connection's) */
        n->expires = nat_timeout(n);
        if (dir)
            nat_set(ip, t.total, t.l4, t.proto, t.ports, 0, n->os, n->osp);
        else
            nat_set(ip, t.total, t.l4, t.proto, t.ports, 0, n->rs, n->rsp);
        return;
    }
    if (!cur.pending || cur.state != CT_NEW)
        return;                         /* (not a connection's first packet: never NATed later) */
    memset(&nc.nf, 0, sizeof nc.nf);
    nc.nf.proto = t.proto;
    nc.nf.os = nc.nf.rd = t.s;
    nc.nf.od = nc.nf.rs = t.d;
    nc.nf.osp = nc.nf.rdp = t.sp;
    nc.nf.odp = nc.nf.rsp = t.dp;
    nc.t = t;
    nc.fresh = 1;
}

/* postrouting and input, after the filter: a known connection's packet's source changed */
static void nat_src_stage(uint8_t *ip)
{
    if (!nc.idx)
        return;
    const struct nat *n = &nats[nc.idx - 1];
    const struct tup *t = &nc.t;
    uint32_t s = get32b(ip + 12);
    if (nc.err) {                       /* (an error's own source: the address it passes for) */
        if (!nc.dir && s == n->os)
            nat_set(ip, t->total, 0, 1, 0, 1, n->rd, 0);
        else if (nc.dir && s == n->rs)
            nat_set(ip, t->total, 0, 1, 0, 1, n->od, 0);
        return;
    }
    if (nc.dir)
        nat_set(ip, t->total, t->l4, t->proto, t->ports, 1, n->od, n->odp);
    else
        nat_set(ip, t->total, t->l4, t->proto, t->ports, 1, n->rd, n->rdp);
}

/* a port for the source: the reply tuple (rs, a, rsp, port) unused by
   another binding and by a connection of ours. The original first
   (unless random asked), then from a point by the connection's hash */
static int nat_port_free(uint32_t a, uint16_t port)
{
    const struct nat *f = &nc.nf;
    if (nat_lookup(1, f->proto, f->rs, a, f->rsp, port))
        return 0;
    uint8_t s16[16] = { [10] = 0xFF, [11] = 0xFF }, d16[16] = { [10] = 0xFF, [11] = 0xFF };
    put32b(s16 + 12, f->rs);
    put32b(d16 + 12, a);
    int reply;
    uint16_t sp = f->rsp, dp = port;
    if (f->proto == 1)
        sp = dp = port;
    return !ct_find(f->proto, s16, d16, sp, dp, &reply);
}

static int nat_src_port(uint32_t a, int given, uint16_t lo, uint16_t hi, int random, uint16_t *out)
{
    const struct nat *f = &nc.nf;
    uint16_t orig = f->osp;
    if (nc.t.ports == 0) {
        *out = 0;
        return 1;
    }
    if (!given) {
        if (nc.t.ports == 2)
            lo = 0, hi = 65535;
        else if (orig < 1024)
            lo = orig < 512 ? 1 : 600, hi = orig < 512 ? 511 : 1023;
        else
            lo = 1024, hi = 65535;
    }
    if (lo > hi) {
        uint16_t x = lo;
        lo = hi, hi = x;
    }
    if (!random && orig >= lo && orig <= hi && nat_port_free(a, orig)) {
        *out = orig;
        return 1;
    }
    uint32_t span = (uint32_t)hi - lo + 1;
    uint32_t at = (uint32_t)net_hash(f->os ^ ((uint64_t)f->osp << 32), f->od ^ ((uint64_t)f->odp << 32),
                                     a ^ (random ? ticks : 0)) % span;
    uint32_t tries = span < 4096 ? span : 4096;
    for (uint32_t k = 0; k < tries; k++) {
        uint16_t p = (uint16_t)(lo + (at + k) % span);
        if (nat_port_free(a, p)) {
            *out = p;
            return 1;
        }
    }
    return 0;
}

/* a nat expression's verdict for the packet at its hook: accept (the
   binding made, the packet changed) or drop (no address, no port free) */
static int nat_expr(const struct expr *e, const uint32_t *regs)
{
    const uint8_t *R = (const uint8_t *)regs;
    if (!nc.fresh)
        return V_ACCEPT;                /* (bound at an earlier hook already, or not a new connection) */
    uint32_t amin = 0, amax = 0;
    uint16_t pmin = 0, pmax = 0;
    int ha = 0, hp = 0;
    if (e->size) {                      /* (an xtables target's: given in it) */
        ha = (e->a & NATF_MAP_IPS) != 0;
        hp = (e->a & NATF_PROTO) != 0;
        amin = get32b(e->d1), amax = get32b(e->d1 + 4);
        pmin = (uint16_t)(e->d1[8] << 8 | e->d1[9]), pmax = (uint16_t)(e->d1[10] << 8 | e->d1[11]);
    } else {                            /* (nftables': in registers) */
        if (e->d2[0] != 0xFF) {
            ha = 1;
            amin = get32b(R + e->d2[0] * 4);
            amax = e->d2[1] != 0xFF ? get32b(R + e->d2[1] * 4) : amin;
        }
        if (e->d2[2] != 0xFF) {
            hp = 1;
            pmin = (uint16_t)(R[e->d2[2] * 4] << 8 | R[e->d2[2] * 4 + 1]);
            pmax = e->d2[3] != 0xFF ? (uint16_t)(R[e->d2[3] * 4] << 8 | R[e->d2[3] * 4 + 1]) : pmin;
        }
    }
    if (amin > amax) {
        uint32_t x = amin;
        amin = amax, amax = x;
    }
    struct nat *f = &nc.nf;
    const struct tup *t = &nc.t;
    int random = (e->a & (NATF_RANDOM | NATF_RANDOM_FULLY)) != 0;
    uint32_t a;
    if (e->op == NAT_SNAT || e->op == NAT_MASQ) {
        if (e->op == NAT_MASQ) {
            struct netdev *d = nc.oif > 1 ? netdev_by_index(nc.oif) : 0;
            a = nc.oif == 1 ? 0x7F000001 : 0;
            if (d) {                    /* (as Linux: by the next hop, not the route's own source) */
                uint32_t hop = t->d;
                struct netdev *rd = net_route(t->d, &hop);
                a = ip4_src(d, rd == d ? hop : t->d);
            }
        } else {
            a = ha ? amin + (amax > amin ? (uint32_t)(net_hash(f->os, 0, 0) % ((uint64_t)amax - amin + 1)) : 0) : f->os;
        }
        uint16_t port;
        if (!a || !nat_src_port(a, hp, pmin, pmax, random, &port))
            return V_DROP;
        f->rd = a;
        f->rdp = port;
        if (t->ports == 2)
            f->rsp = port;
        nat_set(nc.ip, t->total, t->l4, t->proto, t->ports, 1, a, port);
    } else {
        if (e->op == NAT_REDIR) {
            struct netdev *d = nc.iif > 1 ? netdev_by_index(nc.iif) : 0;
            a = nc.hook == NFT_OUTPUT || nc.iif == 1 ? 0x7F000001 : d ? d->ip : 0;
        } else {
            a = ha ? amin + (amax > amin ? (uint32_t)(net_hash(f->os, f->osp, 0) % ((uint64_t)amax - amin + 1)) : 0)
                   : f->od;
        }
        if (!a)
            return V_DROP;
        uint16_t port = f->odp;
        if (hp && t->ports == 1)
            port = pmax > pmin ? (uint16_t)(pmin + net_hash(f->os, f->osp, 1) % ((uint32_t)pmax - pmin + 1)) : pmin;
        f->rs = a;
        if (t->ports == 1)
            f->rsp = port;
        nat_set(nc.ip, t->total, t->l4, t->proto, t->ports, 0, a, t->ports == 1 ? port : f->odp);
    }
    nc.bound = 1;
    return V_ACCEPT;
}

/* the packet passed its last hook: a new connection's binding kept, if NAT changed anything */
static void nat_confirm(void)
{
    if (!nc.fresh)
        return;
    nc.fresh = 0;
    struct nat *f = &nc.nf;
    if (f->rs == f->od && f->rd == f->os && f->rsp == f->odp && f->rdp == f->osp)
        return;
    f->expires = nat_timeout(f);
    nat_insert(f);
}

static int if_name(int index, char out[16])
{
    memset(out, 0, 16);
    if (index == 1) {
        memcpy(out, "lo", 2);
        return 1;
    }
    struct netdev *d = index ? netdev_by_index(index) : 0;
    if (!d)
        return 0;
    memcpy(out, d->name, 15);
    return 1;
}

static int if_type(int index)
{
    if (index == 1)
        return 772;                     /* ARPHRD_LOOPBACK */
    struct netdev *d = netdev_by_index(index);
    return d && d->l3 ? 65534 : 1;      /* ARPHRD_NONE (a TUN), ARPHRD_ETHER */
}

/* the greatest element whose key is at most k: its index, or -1 */
static int floor_of(const struct set *s, const uint8_t *k)
{
    int lo = 0, hi = s->n - 1, best = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (memcmp(s->e[mid].key, k, s->klen) <= 0) {
            best = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return best;
}

/* k in the set: an element of that key; in an interval set, the
   greatest element at most k a range's start (not its end) */
static int set_has(const struct set *s, const uint8_t *k)
{
    int i = floor_of(s, k);
    if (i < 0)
        return 0;
    if (s->flags & SET_INTERVAL)
        return !(s->e[i].flags & ELEM_INTERVAL_END);
    return memcmp(s->e[i].key, k, s->klen) == 0;
}

/* reject: an ICMP destination unreachable (type 0: its code; 2, nft's
   icmpx: no route, port, host, administratively prohibited) or a TCP
   reset back to the sender. Never for an ICMP error, a reset, a
   broadcast or multicast, a later fragment; at most 1000 a second, as
   Linux's ICMP. The packet itself is dropped. */
static struct net_rate reject_rate;

static uint32_t get32b(const uint8_t *b)
{
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

static const uint8_t *l4_of(const struct pkt *p, size_t need);

/* IPv6's: a TCP reset over IPv6, else ICMPv6 destination unreachable (icmpx's codes mapped) */
static void reject6(const struct pkt *p, uint32_t type, uint32_t code)
{
    const uint8_t *ip = p->ip, *src = ip + 8, *dst = ip + 24;
    if (in6_is_mc(dst) || in6_is_mc(src) || in6_is_any(src) || !net_rate_ok(&reject_rate, 1000, 50))
        return;
    if (type == 1) {
        const uint8_t *th = l4_of(p, 20);
        if (!th || p->l4proto != 6 || (th[13] & 0x04))
            return;
        uint8_t seg[20];
        memset(seg, 0, sizeof seg);
        seg[0] = th[2], seg[1] = th[3], seg[2] = th[0], seg[3] = th[1];
        if (th[13] & 0x10) {
            memcpy(seg + 4, th + 8, 4);
            seg[13] = 0x04;
        } else {
            size_t thl = (size_t)(th[12] >> 4) * 4, dl = p->total - p->l4off;
            uint32_t ack = get32b(th + 4) + (uint32_t)(dl - (thl < dl ? thl : dl)) + ((th[13] & 0x02) != 0) +
                           ((th[13] & 0x01) != 0);
            seg[8] = (uint8_t)(ack >> 24), seg[9] = (uint8_t)(ack >> 16), seg[10] = (uint8_t)(ack >> 8);
            seg[11] = (uint8_t)ack;
            seg[13] = 0x14;
        }
        seg[12] = 5 << 4;
        uint16_t sum = inet_checksum(seg, sizeof seg, pseudo6_sum(dst, src, 6, sizeof seg));
        memcpy(seg + 16, &sum, 2);
        ip6_send(dst, src, in6_is_ll(src) ? p->iif : 0, 6, 0, seg, sizeof seg);
        return;
    }
    static const uint8_t icmpx6[4] = { 0, 4, 3, 1 };    /* no route, port, address, admin prohibited */
    icmp6_error(ip, p->total, p->iif, 1, (uint8_t)(type == 2 ? icmpx6[code & 3] : code), 0);
}

static void reject_send(const struct pkt *p, uint32_t type, uint32_t code)
{
    if (p->v6) {
        reject6(p, type, code);
        return;
    }
    const uint8_t *ip = p->ip;
    size_t hl = (size_t)(ip[0] & 15) * 4;
    size_t total = (size_t)ip[2] << 8 | ip[3];
    if (total > p->len)
        total = p->len;
    uint32_t src = get32b(ip + 12), dst = get32b(ip + 16);
    if ((((size_t)ip[6] << 8 | ip[7]) & 0x1FFF) != 0 || total < hl)
        return;
    if (dst == 0xFFFFFFFF || (dst >> 28) == 14 || src == 0 || src == 0xFFFFFFFF || (src >> 28) == 14)
        return;
    if (type == 1) {                    /* a TCP reset */
        if (ip[9] != 6 || total < hl + 20)
            return;
        const uint8_t *th = ip + hl;
        if (th[13] & 0x04)
            return;                     /* (not to a reset) */
        uint8_t seg[20];
        memset(seg, 0, sizeof seg);
        seg[0] = th[2];
        seg[1] = th[3];
        seg[2] = th[0];
        seg[3] = th[1];
        if (th[13] & 0x10) {            /* it acked: our sequence is its ack */
            memcpy(seg + 4, th + 8, 4);
            seg[13] = 0x04;
        } else {                        /* else: ack all it sent */
            size_t thl = (size_t)(th[12] >> 4) * 4;
            uint32_t ack = get32b(th + 4) + (uint32_t)(total - hl - (thl < total - hl ? thl : total - hl)) +
                           ((th[13] & 0x02) != 0) + ((th[13] & 0x01) != 0);
            seg[8] = (uint8_t)(ack >> 24);
            seg[9] = (uint8_t)(ack >> 16);
            seg[10] = (uint8_t)(ack >> 8);
            seg[11] = (uint8_t)ack;
            seg[13] = 0x14;             /* RST, ACK */
        }
        seg[12] = 5 << 4;
        if (!net_rate_ok(&reject_rate, 1000, 50))
            return;
        uint16_t sum = inet_checksum(seg, sizeof seg, pseudo_sum(dst, src, 6, sizeof seg));
        memcpy(seg + 16, &sum, 2);
        ip_send(dst, src, 6, seg, sizeof seg);
        return;
    }
    if (ip[9] == 1 && total >= hl + 1 && ip[hl] != 0 && ip[hl] != 8 && ip[hl] != 13 && ip[hl] != 14)
        return;                         /* (not to an ICMP error) */
    static const uint8_t icmpx[4] = { 0, 3, 1, 13 };
    uint8_t c = (uint8_t)(type == 2 ? icmpx[code & 3] : code);
    uint8_t msg[8 + 60 + 8];
    size_t quote = hl + 8 < total ? hl + 8 : total;
    memset(msg, 0, 8);
    msg[0] = 3;                         /* destination unreachable */
    msg[1] = c;
    memcpy(msg + 8, ip, quote);
    if (!net_rate_ok(&reject_rate, 1000, 50))
        return;
    uint16_t sum = inet_checksum(msg, 8 + quote, 0);
    memcpy(msg + 2, &sum, 2);
    ip_send(dst, src, 1, msg, 8 + quote);
}

/* one expression: V_CONTINUE, or what it decides (V_BREAK: the rule fails) */
/* ---- xtables matches and targets (iptables-nft's compat expressions) ----

   iptables-nft says most rules in nftables' own expressions; the rest go
   as "match" and "target" with an xtables extension's binary info. These
   are the ones ufw's and an ordinary iptables ruleset use. Any other, or an
   option of these not done here (a TCP option, conntrack's addresses or
   status, addrtype by interface), refuses the rule; the revision probe
   (NFNL_SUBSYS_NFT_COMPAT) says the same, so iptables reports it. */

static uint16_t he16(const uint8_t *b) { uint16_t v; memcpy(&v, b, 2); return v; }     /* (the CPU's own order) */
static uint32_t he32(const uint8_t *b) { uint32_t v; memcpy(&v, b, 4); return v; }

/* the transport header (not in a fragment), or 0 */
static const uint8_t *l4_of(const struct pkt *p, size_t need)
{
    if (!p->l4off || p->l4off + need > p->total)
        return 0;
    return p->ip + p->l4off;
}

static uint32_t addr_type(uint32_t a)       /* XT_ADDRTYPE_*: Linux's route types as bits */
{
    if (a == 0)
        return 1;                       /* UNSPEC */
    if (a == 0xFFFFFFFF || net_is_broadcast(a))
        return 8;                       /* BROADCAST */
    if ((a >> 28) == 14)
        return 32;                      /* MULTICAST */
    if ((a >> 24) == 127 || net_is_ours(a))
        return 4;                       /* LOCAL */
    return 2;                           /* UNICAST */
}

static int xt_eval(struct expr *e, const struct pkt *p, int *verdict, struct chain **to)
{
    const uint8_t *ip = p->ip;
    switch (e->op) {
    case XT_TCP: case XT_UDP: {
        const uint8_t *l4 = l4_of(p, e->op == XT_TCP ? 14 : 4);
        if (!l4 || p->l4proto != (e->op == XT_TCP ? 6 : 17))
            return V_BREAK;
        uint16_t sp = (uint16_t)(l4[0] << 8 | l4[1]), dp = (uint16_t)(l4[2] << 8 | l4[3]);
        const uint8_t *d = e->d1;       /* spts[2], dpts[2] (host order), flg_mask, flg_cmp, invflags */
        int ok = (sp >= he16(d) && sp <= he16(d + 2)) != ((e->b & 1) != 0);
        ok = ok && (dp >= he16(d + 4) && dp <= he16(d + 6)) != ((e->b & 2) != 0);
        if (ok && e->op == XT_TCP)
            ok = ((l4[13] & d[8]) == d[9]) != ((e->b & 4) != 0);
        return ok ? V_CONTINUE : V_BREAK;
    }
    case XT_ICMP: {
        const uint8_t *l4 = l4_of(p, 2);
        if (!l4 || p->l4proto != (p->v6 ? 58 : 1))     /* (icmp: IPv4's; icmp6: IPv6's) */
            return V_BREAK;
        int ok = e->d1[0] == 0xFF || (l4[0] == e->d1[0] && l4[1] >= e->d1[1] && l4[1] <= e->d1[2]);
        return ok != ((e->b & 1) != 0) ? V_CONTINUE : V_BREAK;
    }
    case XT_COMMENT:
        return V_CONTINUE;
    case XT_MARK:                       /* -m mark --mark a/b */
        return ((cur.mark & e->b) == e->a) != (e->len != 0) ? V_CONTINUE : V_BREAK;
    case XT_SETMARK:                    /* -j MARK --set-xmark a/b */
        cur.mark = (cur.mark & ~e->b) ^ e->a;
        return V_CONTINUE;
    case XT_STATE: {
        uint32_t bit = p->ct ? p->ct : 64;      /* (none: untracked) */
        return ((e->a & bit) != 0) != (e->b != 0) ? V_CONTINUE : V_BREAK;
    }
    case XT_MULTIPORT: {
        const uint8_t *l4 = l4_of(p, 4);
        if (!l4 || (p->l4proto != 6 && p->l4proto != 17))
            return V_BREAK;
        uint16_t sp = (uint16_t)(l4[0] << 8 | l4[1]), dp = (uint16_t)(l4[2] << 8 | l4[3]);
        unsigned flags = e->b & 0xFF, count = (e->b >> 8) & 0xFF, inv = (e->b >> 16) & 1;
        int hit = 0;
        for (unsigned i = 0; i < count && !hit; i++) {
            uint16_t lo = he16(e->d1 + 2 * i), hi = lo;
            if ((e->a >> i) & 1 && i + 1 < count)
                hi = he16(e->d1 + 2 * ++i);
            int s = sp >= lo && sp <= hi, d = dp >= lo && dp <= hi;
            hit = flags == 0 ? s : flags == 1 ? d : (s || d);
        }
        return hit != (int)inv ? V_CONTINUE : V_BREAK;
    }
    case XT_HL: {                       /* hop limit: eq, ne, lt, gt */
        if (!p->v6)
            return V_BREAK;
        uint8_t h = ip[7], v = (uint8_t)e->b;
        int ok = e->a == 0 ? h == v : e->a == 1 ? h != v : e->a == 2 ? h < v : h > v;
        return ok ? V_CONTINUE : V_BREAK;
    }
    case XT_RT: {                       /* a routing header of a type */
        if (!p->v6)
            return V_BREAK;
        size_t at = 40;
        uint8_t nh = ip[6];
        int hit = 0;
        for (int k = 0; k < 8 && (nh == 0 || nh == 43 || nh == 60) && at + 8 <= p->total; k++) {
            if (nh == 43 && (!(e->b & 1) || ip[at + 2] == e->a))
                hit = 1;
            nh = ip[at];
            at += ((size_t)ip[at + 1] + 1) * 8;
        }
        return hit != ((e->size & 1) != 0) ? V_CONTINUE : V_BREAK;
    }
    case XT_ADDRTYPE: {
        if (p->v6)
            return V_BREAK;             /* (IPv4's here) */
        uint32_t src = get32b(ip + 12), dst = get32b(ip + 16);
        unsigned want_s = e->a & 0xFFFF, want_d = e->a >> 16;
        int ok = !want_s || ((addr_type(src) & want_s) != 0) != ((e->b & 1) != 0);
        ok = ok && (!want_d || ((addr_type(dst) & want_d) != 0) != ((e->b & 2) != 0));
        return ok ? V_CONTINUE : V_BREAK;
    }
    case XT_LIMIT: {
        /* a token bucket, as xt_limit: avg (1/10000 s per packet), burst;
           credit in 1/10000 s, refilled by the time since */
        uint64_t now = clock_ns() / 100000;     /* in 1/10000 s */
        uint64_t cap = (uint64_t)e->a * e->b;
        uint64_t credit = e->packets + (now - e->bytes);
        e->bytes = now;
        if (credit > cap)
            credit = cap;
        if (credit >= e->a) {
            e->packets = credit - e->a;
            return V_CONTINUE;
        }
        e->packets = credit;
        return V_BREAK;
    }
    case XT_NLIMIT: {                   /* a token bucket in microseconds */
        uint64_t cost, cap, now = clock_ns() / 1000;
        memcpy(&cost, e->d1, 8);
        memcpy(&cap, e->d1 + 8, 8);
        uint64_t credit = e->packets + (now - e->bytes);
        e->bytes = now;
        if (credit > cap)
            credit = cap;
        int over = credit < cost;
        e->packets = over ? credit : credit - cost;
        return over != (e->b != 0) ? V_BREAK : V_CONTINUE;      /* (inverted: matches when over) */
    }
    case XT_REJECT:
        reject_send(p, e->a, e->b);
        *verdict = V_DROP;
        *to = 0;
        return V_DROP;
    case XT_LOG: {
        char in[16] = "", out[16] = "", pre[30];
        memcpy(pre, e->d1, 16);
        memcpy(pre + 16, e->d2, 14);
        if (p->iif)
            if_name(p->iif, in);
        if (p->oif)
            if_name(p->oif, out);
        const uint8_t *l4 = (p->l4proto == 6 || p->l4proto == 17) ? l4_of(p, 4) : 0;
        if (p->v6) {
            kprintf("%s IN=%s OUT=%s SRC=", pre, in, out);
            for (int k = 0; k < 16; k += 2)
                kprintf("%x%s", (unsigned)(ip[8 + k] << 8 | ip[9 + k]), k < 14 ? ":" : "");
            kprintf(" DST=");
            for (int k = 0; k < 16; k += 2)
                kprintf("%x%s", (unsigned)(ip[24 + k] << 8 | ip[25 + k]), k < 14 ? ":" : "");
            kprintf(" LEN=%u PROTO=%u", (unsigned)p->len, p->l4proto);
        } else {
            uint32_t s = get32b(ip + 12), d = get32b(ip + 16);
            kprintf("%s IN=%s OUT=%s SRC=%u.%u.%u.%u DST=%u.%u.%u.%u LEN=%u PROTO=%u",
                    pre, in, out, s >> 24, (s >> 16) & 255, (s >> 8) & 255, s & 255,
                    d >> 24, (d >> 16) & 255, (d >> 8) & 255, d & 255, (unsigned)p->len, ip[9]);
        }
        if (l4)
            kprintf(" SPT=%u DPT=%u", (unsigned)(l4[0] << 8 | l4[1]), (unsigned)(l4[2] << 8 | l4[3]));
        kprintf("\n");
        return V_CONTINUE;
    }
    }
    return V_BREAK;
}

static int eval(struct expr *e, uint32_t *regs, const struct pkt *p, int *verdict, struct chain **to)
{
    uint8_t *R = (uint8_t *)regs;
    switch (e->kind) {
    case E_IMM:
        if (e->dreg == 0) {
            *verdict = (int)e->a;
            *to = e->to;
            return (int)e->a;
        }
        memcpy(R + e->dreg * 4, e->d1, e->len);
        return V_CONTINUE;
    case E_CMP: {
        int c = memcmp(R + e->sreg * 4, e->d1, e->len);
        int ok = e->op == 0 ? c == 0 : e->op == 1 ? c != 0 : e->op == 2 ? c < 0 :
                 e->op == 3 ? c <= 0 : e->op == 4 ? c > 0 : c >= 0;
        return ok ? V_CONTINUE : V_BREAK;
    }
    case E_RANGE: {
        const uint8_t *v = R + e->sreg * 4;
        int in = memcmp(e->d1, v, e->len) <= 0 && memcmp(v, e->d2, e->len) <= 0;
        return (e->op == 0 ? in : !in) ? V_CONTINUE : V_BREAK;
    }
    case E_PAYLOAD: {
        size_t at = e->b;
        if (e->a == 2) {                /* the transport header: past the IP header (IPv6: its extension headers), not in a fragment */
            if (!p->l4off)
                return V_BREAK;
            at += p->l4off;
        }
        size_t total = p->total;
        if (at + e->len > total)
            return V_BREAK;
        if (e->len % 4)
            regs[e->dreg + e->len / 4] = 0;
        memcpy(R + e->dreg * 4, p->ip + at, e->len);
        return V_CONTINUE;
    }
    case E_META: {
        if (e->op) {                    /* meta mark set */
            cur.mark = regs[e->sreg];
            return V_CONTINUE;
        }
        uint32_t *d = regs + e->dreg;
        *d = 0;
        switch (e->a) {
        case MK_LEN: *d = (uint32_t)p->len; break;
        case MK_PROTOCOL:               /* ETH_P_IP or ETH_P_IPV6, as on the wire */
            R[e->dreg * 4] = p->v6 ? 0x86 : 0x08;
            R[e->dreg * 4 + 1] = p->v6 ? 0xDD : 0x00;
            break;
        case MK_NFPROTO: R[e->dreg * 4] = p->v6 ? FAM_IPV6 : FAM_IPV4; break;
        case MK_L4PROTO: R[e->dreg * 4] = p->l4proto; break;
        case MK_MARK: *d = cur.mark; break;
        case MK_IIF: case MK_IIFTYPE:
            if (!p->iif)
                return V_BREAK;
            *d = e->a == MK_IIF ? (uint32_t)p->iif : (uint32_t)if_type(p->iif);
            break;
        case MK_OIF: case MK_OIFTYPE:
            if (!p->oif)
                return V_BREAK;
            *d = e->a == MK_OIF ? (uint32_t)p->oif : (uint32_t)if_type(p->oif);
            break;
        case MK_IIFNAME: case MK_OIFNAME: {
            int idx = e->a == MK_IIFNAME ? p->iif : p->oif;
            char n[16];
            if (!idx || !if_name(idx, n))
                return V_BREAK;
            memcpy(d, n, 16);
            break;
        }
        }
        return V_CONTINUE;
    }
    case E_BITWISE: {
        uint32_t *s = regs + e->sreg, *d = regs + e->dreg, m[4], x[4];
        memcpy(m, e->d1, 16);
        memcpy(x, e->d2, 16);
        for (int i = 0; i < (e->len + 3) / 4; i++)
            d[i] = (s[i] & m[i]) ^ x[i];
        return V_CONTINUE;
    }
    case E_BYTEORDER: {
        uint8_t t[16];
        const uint8_t *s = R + e->sreg * 4;
        for (int i = 0; i + e->size <= e->len; i += e->size)
            for (int k = 0; k < e->size; k++)
                t[i + k] = s[i + e->size - 1 - k];     /* (a little-endian machine: either way a swap) */
        memcpy(R + e->dreg * 4, t, e->len);
        return V_CONTINUE;
    }
    case E_COUNTER:
        e->packets++;
        e->bytes += p->len;
        return V_CONTINUE;
    case E_CT:
        regs[e->dreg] = p->ct;
        return V_CONTINUE;
    case E_LOOKUP: {
        int in = e->set && set_has(e->set, R + e->sreg * 4);
        return (e->op ? !in : in) ? V_CONTINUE : V_BREAK;
    }
    case E_REJECT:
        reject_send(p, e->a, e->b);
        *verdict = V_DROP;
        *to = 0;
        return V_DROP;
    case E_XT:
        return xt_eval(e, p, verdict, to);
    case E_NAT:
        *verdict = nat_expr(e, regs);
        *to = 0;
        return *verdict;
    }
    return V_BREAK;
}

/* a base chain: V_ACCEPT or V_DROP */
static int run_chain(struct chain *base, const struct pkt *p)
{
    struct { struct chain *c; struct rule *r; } stack[STACK_MAX];
    int sp = 0;
    struct chain *c = base;
    struct rule *r = c->rules;
    uint32_t regs[20];
    for (;;) {
        if (!r) {                       /* the chain's end: back, or the policy */
            if (sp == 0)
                return (int)base->policy;
            sp--;
            c = stack[sp].c;
            r = stack[sp].r;
            continue;
        }
        int verdict = V_CONTINUE;
        struct chain *to = 0;
        memset(regs, 0, sizeof regs);
        for (int i = 0; i < r->nexpr; i++) {
            int v = eval(&r->e[i], regs, p, &verdict, &to);
            if (v == V_BREAK) {
                verdict = V_BREAK;
                break;
            }
            if (v != V_CONTINUE)
                break;
        }
        struct rule *next = r->next;
        switch (verdict) {
        case V_ACCEPT:
        case V_DROP:
            return verdict;
        case V_JUMP:
            if (sp >= STACK_MAX || !to)
                return V_DROP;          /* (cannot be: loops and depth refused when taken) */
            stack[sp].c = c;
            stack[sp].r = next;
            sp++;
            /* fall through */
        case V_GOTO:
            if (!to)
                return V_DROP;
            c = to;
            r = to->rules;
            continue;
        case V_RETURN:
            if (sp == 0)
                return (int)base->policy;
            sp--;
            c = stack[sp].c;
            r = stack[sp].r;
            continue;
        default:                        /* continue, break: the next rule */
            r = next;
        }
    }
}

/* a new connection's packet through the hook's nat chains: 0 dropped */
static int nat_chains(int hook, uint8_t *ip, size_t len, int iif, int oif)
{
    nc.ip = ip, nc.hook = hook, nc.iif = iif, nc.oif = oif, nc.bound = 0;
    for (int i = 0; i < nn()->nnat[hook] && !nc.bound; i++) {
        struct pkt p;
        pkt_init(&p, ip, len, iif, oif, 0);
        p.ct = cur.state;
        if (run_chain(nn()->natc[hook][i], &p) == V_DROP)
            return 0;
    }
    return 1;
}

/* a hook's filter chains of priorities lo to hi: 0 dropped */
#define PRIO_MIN (-2147483647 - 1)
#define PRIO_MAX 2147483647
#define PRIO_CT   (-200)                /* Linux's NF_IP_PRI_CONNTRACK, _NAT_DST, _NAT_SRC */
#define PRIO_DNAT (-100)
#define PRIO_SNAT 100
static int filter_chains(struct chain *const *v, int n, const uint8_t *ip, size_t len, int iif, int oif, int six,
                         int ct, int32_t lo, int32_t hi)
{
    struct pkt p;
    int made = 0;
    for (int i = 0; i < n; i++) {
        if (v[i]->prio < lo || v[i]->prio > hi)
            continue;
        if (!made++) {
            pkt_init(&p, ip, len, iif, oif, six);
            p.ct = ct;
        }
        if (run_chain(v[i], &p) == V_DROP)
            return 0;
    }
    return 1;
}

/* Conntrack and NAT come between the chains, at Linux's priorities: a raw
   chain (-300) sees a packet nothing tracks yet, one before -100 an
   answer's destination before NAT gives it back its own (Docker's raw
   table drops what is sent to a container's address from outside, and
   lets the answers by so) */
int nft_hook(int hook, uint8_t *ip, size_t len, int iif, int oif)
{
    if (hook < 0 || hook >= HOOKS || len < 20)
        return 1;
    int to_hook = hook == NFT_PREROUTING || hook == NFT_OUTPUT, from_hook = hook == NFT_INPUT || hook == NFT_POSTROUTING;
    int nat = nft_nat_on(), n = nn()->nhooked[hook];
    struct chain *const *v = nn()->hooked[hook];
    int32_t from = PRIO_MIN, till = PRIO_MAX;   /* the chains still to run, before the source's NAT */
    if (to_hook) {
        cur.mark = hook == NFT_OUTPUT ? net_tx_mark : 0;
        if (nn()->ct_used) {
            if (!filter_chains(v, n, ip, len, iif, oif, 0, CT_INVALID, from, PRIO_CT - 1))
                goto drop;
            from = PRIO_CT;
            ct_look(ip, len, 0);
        }
        if (nat) {
            if (!filter_chains(v, n, ip, len, iif, oif, 0, cur.state, from, PRIO_DNAT - 1))
                goto drop;
            from = PRIO_DNAT;
            nat_dst_stage(ip, len);
            if (nc.fresh && !nat_chains(hook, ip, len, iif, oif))
                goto drop;
        }
    }
    if (nat && from_hook)
        till = PRIO_SNAT;
    if (!filter_chains(v, n, ip, len, iif, oif, 0, cur.state, from, till))
        goto drop;
    if (nat && from_hook) {
        if (nc.fresh) {
            if (!nat_chains(hook, ip, len, iif, oif))
                goto drop;
        } else {
            nat_src_stage(ip);
        }
        if (!filter_chains(v, n, ip, len, iif, oif, 0, cur.state, PRIO_SNAT + 1, PRIO_MAX))
            goto drop;
    }
    if (nn()->ct_used && from_hook) {
        ct_confirm();
        nat_confirm();
    }
    return 1;
drop:
    cur.pending = 0;
    nc.fresh = 0;
    return 0;
}

int nft_hook6(int hook, const uint8_t *ip, size_t len, int iif, int oif)
{
    if (hook < 0 || hook >= HOOKS || len < 40)
        return 1;
    struct chain *const *v = nn()->hooked6[hook];
    int n = nn()->nhooked6[hook];
    int32_t from = PRIO_MIN;
    if (hook == NFT_PREROUTING || hook == NFT_OUTPUT) {
        cur.mark = hook == NFT_OUTPUT ? net_tx_mark : 0;
        if (nn()->ct_used) {
            if (!filter_chains(v, n, ip, len, iif, oif, 1, CT_INVALID, from, PRIO_CT - 1))
                goto drop;
            from = PRIO_CT;
            ct_look(ip, len, 1);
        }
    }
    if (!filter_chains(v, n, ip, len, iif, oif, 1, cur.state, from, PRIO_MAX))
        goto drop;
    if (nn()->ct_used && (hook == NFT_INPUT || hook == NFT_POSTROUTING))
        ct_confirm();
    return 1;
drop:
    cur.pending = 0;
    return 0;
}

/* ---- the reply ---- */

struct nlh {
    uint32_t len;
    uint16_t type, flags;
    uint32_t seq, pid;
};

struct out {
    struct socket *s;
    uint32_t len;
    uint8_t buf[4096];
};

/* a message being built: whole, then put in the reply */
struct msg {
    uint32_t len;
    int over;
    uint8_t b[3968];
};

static void flush(struct out *o)
{
    if (o->len)
        nl_answer(o->s, o->buf, o->len);
    o->len = 0;
}

static void emit(struct out *o, struct msg *m)
{
    if (m->over)
        return;
    if (o->len + m->len > sizeof o->buf)
        flush(o);
    memcpy(o->buf + o->len, m->b, m->len);
    o->len += NLA_ALIGN(m->len);
}

static void m_begin(struct msg *m, uint16_t type, uint16_t flags, uint32_t seq, uint32_t pid, int family)
{
    m->len = sizeof(struct nlh) + 4;
    m->over = 0;
    struct nlh *h = (struct nlh *)m->b;
    h->type = type;
    h->flags = flags;
    h->seq = seq;
    h->pid = pid;
    uint8_t *g = m->b + sizeof *h;
    g[0] = (uint8_t)family;
    g[1] = 0;                           /* NFNETLINK_V0 */
    g[2] = (uint8_t)(nn()->genid >> 8);       /* res_id: the generation, big-endian */
    g[3] = (uint8_t)nn()->genid;
}

static void m_end(struct msg *m)
{
    ((struct nlh *)m->b)->len = m->len;
}

static void put(struct msg *m, uint16_t type, const void *d, uint32_t n)
{
    if (m->len + NLA_ALIGN(4 + n) > sizeof m->b) {
        m->over = 1;
        return;
    }
    struct nla *a = (struct nla *)(m->b + m->len);
    a->len = (uint16_t)(4 + n);
    a->type = type;
    memcpy(a + 1, d, n);
    memset((uint8_t *)(a + 1) + n, 0, NLA_ALIGN(4 + n) - 4 - n);
    m->len += NLA_ALIGN(4 + n);
}

static void put32(struct msg *m, uint16_t type, uint32_t v)
{
    v = htonl(v);
    put(m, type, &v, 4);
}

static void put64(struct msg *m, uint16_t type, uint64_t v)
{
    uint8_t b[8];
    for (int i = 0; i < 8; i++)
        b[i] = (uint8_t)(v >> (56 - 8 * i));
    put(m, type, b, 8);
}

static void putstr(struct msg *m, uint16_t type, const char *s)
{
    put(m, type, s, (uint32_t)strlen(s) + 1);
}

static uint32_t nest(struct msg *m, uint16_t type)
{
    uint32_t at = m->len;
    put(m, type | NLA_F_NESTED, 0, 0);
    return at;
}

static void nest_end(struct msg *m, uint32_t at)
{
    if (!m->over)
        ((struct nla *)(m->b + at))->len = (uint16_t)(m->len - at);
}

static void ack(struct out *o, const struct nlh *req, int err)
{
    static struct msg m;
    m.len = sizeof(struct nlh);
    m.over = 0;
    struct nlh *h = (struct nlh *)m.b;
    h->type = NLMSG_ERROR;
    h->flags = 0x100;                   /* NLM_F_CAPPED: the request's header alone */
    h->seq = req->seq;
    h->pid = o->s->lip;
    int32_t e = -errno_out(-err);
    memcpy(m.b + m.len, &e, 4);
    memcpy(m.b + m.len + 4, req, sizeof *req);
    m.len += 4 + sizeof *req;
    m_end(&m);
    emit(o, &m);
}

static void done(struct out *o, const struct nlh *req)
{
    static struct msg m;
    m.len = sizeof(struct nlh);
    m.over = 0;
    struct nlh *h = (struct nlh *)m.b;
    h->type = NLMSG_DONE;
    h->flags = NLM_F_MULTI;
    h->seq = req->seq;
    h->pid = o->s->lip;
    memset(m.b + m.len, 0, 4);
    m.len += 4;
    m_end(&m);
    emit(o, &m);
}

/* ---- the objects, told ---- */

static void table_msg(struct msg *m, struct table *t, uint16_t flags, uint32_t seq, uint32_t pid)
{
    m_begin(m, SUBSYS << 8 | M_NEWTABLE, flags, seq, pid, t->family);
    putstr(m, TA_NAME, t->name);
    put32(m, TA_FLAGS, t->flags);
    uint32_t use = 0;
    for (struct chain *c = t->chains; c; c = c->next)
        use++;
    put32(m, TA_USE, use);
    put64(m, TA_HANDLE, t->handle);
    if (t->udlen)
        put(m, TA_USERDATA, t->udata, t->udlen);
    m_end(m);
}

static uint32_t chain_use(struct chain *c)
{
    uint32_t n = 0;
    for (struct chain *x = c->table->chains; x; x = x->next)
        for (struct rule *r = x->rules; r; r = r->next)
            for (int i = 0; i < r->nexpr; i++)
                n += r->e[i].kind == E_IMM && r->e[i].to == c;
    return n;
}

static void chain_msg(struct msg *m, struct chain *c, uint16_t flags, uint32_t seq, uint32_t pid)
{
    m_begin(m, SUBSYS << 8 | M_NEWCHAIN, flags, seq, pid, c->table->family);
    putstr(m, CA_TABLE, c->table->name);
    putstr(m, CA_NAME, c->name);
    put64(m, CA_HANDLE, c->handle);
    if (c->base) {
        uint32_t n = nest(m, CA_HOOK);
        put32(m, HA_HOOKNUM, c->hook);
        put32(m, HA_PRIORITY, (uint32_t)c->prio);
        nest_end(m, n);
        put32(m, CA_POLICY, c->policy);
        putstr(m, CA_TYPE, c->nat ? "nat" : "filter");
    }
    put32(m, CA_USE, chain_use(c));
    put32(m, CA_FLAGS, c->base ? CHAIN_BASE : 0);
    if (c->udlen)
        put(m, CA_USERDATA, c->udata, c->udlen);
    m_end(m);
}

/* a rule's expressions as sent, the counters' values now */
static void rule_msg(struct msg *m, struct chain *c, struct rule *r, uint16_t flags, uint32_t seq, uint32_t pid)
{
    m_begin(m, SUBSYS << 8 | M_NEWRULE, flags, seq, pid, c->table->family);
    putstr(m, RA_TABLE, c->table->name);
    putstr(m, RA_CHAIN, c->name);
    put64(m, RA_HANDLE, r->handle);
    uint32_t list = nest(m, RA_EXPRESSIONS);
    const uint8_t *p = r->raw;
    uint32_t n = r->rawlen;
    int i = 0;
    while (n >= 4 && i < r->nexpr) {
        const struct nla *el = (const struct nla *)p;
        uint32_t step = NLA_ALIGN(el->len);
        struct expr *e = &r->e[i];
        if (e->kind == E_COUNTER) {
            uint32_t a = nest(m, LIST_ELEM);
            putstr(m, EA_NAME, "counter");
            uint32_t d = nest(m, EA_DATA);
            put64(m, 1, e->bytes);
            put64(m, 2, e->packets);
            nest_end(m, d);
            nest_end(m, a);
        } else if (e->kind == E_LOOKUP && e->set) {
            /* by the set's name (nft may have named it by its id, or "__set%d") */
            uint32_t a = nest(m, LIST_ELEM);
            putstr(m, EA_NAME, "lookup");
            uint32_t d = nest(m, EA_DATA);
            putstr(m, 1, e->set->name);
            put32(m, 2, (uint32_t)e->sreg + 4);         /* (NFT_REG32_00 + word - 4) */
            if (e->op)
                put32(m, 5, 1);
            nest_end(m, d);
            nest_end(m, a);
        } else if (e->kind == E_IMM && e->to && (e->a == (uint32_t)V_JUMP || e->a == (uint32_t)V_GOTO)) {
            /* by the chain's name (nft may have named it by its id) */
            uint32_t a = nest(m, LIST_ELEM);
            putstr(m, EA_NAME, "immediate");
            uint32_t d = nest(m, EA_DATA);
            put32(m, 1, 0);
            uint32_t dd = nest(m, 2), v = nest(m, DATA_VERDICT);
            put32(m, VA_CODE, e->a);
            putstr(m, VA_CHAIN, e->to->name);
            nest_end(m, v);
            nest_end(m, dd);
            nest_end(m, d);
            nest_end(m, a);
        } else if (m->len + step <= sizeof m->b) {
            memcpy(m->b + m->len, p, el->len);
            memset(m->b + m->len + el->len, 0, step - el->len);
            m->len += step;
        } else {
            m->over = 1;
        }
        i++;
        if (step >= n)
            break;
        p += step;
        n -= step;
    }
    nest_end(m, list);
    if (r->udlen)
        put(m, RA_USERDATA, r->udata, r->udlen);
    m_end(m);
}

static void set_msg(struct msg *m, struct set *s, uint16_t flags, uint32_t seq, uint32_t pid)
{
    m_begin(m, SUBSYS << 8 | M_NEWSET, flags, seq, pid, s->table->family);
    putstr(m, 1, s->table->name);
    putstr(m, 2, s->name);
    put64(m, 16, s->handle);
    put32(m, 3, s->flags);
    put32(m, 4, s->ktype);
    put32(m, 5, s->klen);
    if (s->udlen)
        put(m, 13, s->udata, s->udlen);
    m_end(m);
}

/* a set's elements: as many messages as they take */
static void elems_msgs(struct out *o, struct set *s, uint32_t seq, uint32_t pid)
{
    static struct msg m;
    int i = 0;
    do {
        m_begin(&m, SUBSYS << 8 | M_NEWSETELEM, NLM_F_MULTI, seq, pid, s->table->family);
        putstr(&m, 1, s->table->name);
        putstr(&m, 2, s->name);
        uint32_t list = nest(&m, 3);
        for (; i < s->n && m.len + 64 + s->e[i].udlen < sizeof m.b; i++) {
            uint32_t el = nest(&m, LIST_ELEM);
            uint32_t k = nest(&m, 1);
            put(&m, DATA_VALUE, s->e[i].key, s->klen);
            nest_end(&m, k);
            if (s->e[i].flags)
                put32(&m, 3, s->e[i].flags);
            if (s->e[i].udlen)
                put(&m, 6, s->e[i].udata, s->e[i].udlen);
            nest_end(&m, el);
        }
        nest_end(&m, list);
        m_end(&m);
        emit(o, &m);
    } while (i < s->n);
}

/* ---- a batch's work, on the copy ---- */

struct batch {
    struct table *t;                    /* the copy */
    /* rules one after the other, as nft sends them: how many there are
       (-1: to be counted), and the last one of the chain appended to, so
       that thousands do not each walk all before them */
    int nrules;
    struct chain *tail_of;
    struct rule *tail;
    int family;                         /* the message's */
    uint16_t flags;
    uint64_t last;                      /* the handle of what the message made */
};

static struct table *table_find(struct table *all, int family, const char *name)
{
    for (struct table *t = all; t; t = t->next)
        if (t->family == family && strcmp(t->name, name) == 0)
            return t;
    return 0;
}

static struct chain *chain_find(struct table *t, const char *name)
{
    for (struct chain *c = t->chains; c; c = c->next)
        if (strcmp(c->name, name) == 0)
            return c;
    return 0;
}

static struct chain *chain_by_id(struct table *t, uint32_t id)
{
    for (struct chain *c = t->chains; c; c = c->next)
        if (c->id == id && id)
            return c;
    return 0;
}

/* the table a message names (NFTA_*_TABLE or the table's own NAME) */
static int find_table(struct batch *b, const struct nla *name, struct table **out)
{
    char n[NAME_MAX_];
    if (str(name, n) < 0)
        return -EINVAL;
    *out = table_find(b->t, b->family, n);
    return *out ? 0 : -ENOENT;
}

static int new_table(struct batch *b, const struct nla **tb)
{
    if (b->family != FAM_IPV4 && b->family != FAM_INET && b->family != FAM_IPV6)
        return -EOPNOTSUPP;             /* (arp, bridge, netdev: not here) */
    char name[NAME_MAX_];
    if (str(tb[TA_NAME], name) < 0)
        return -EINVAL;
    uint32_t flags = 0;
    if (tb[TA_FLAGS] && be32(tb[TA_FLAGS], &flags) < 0)
        return -EINVAL;
    if (flags & ~TABLE_DORMANT)
        return -EOPNOTSUPP;             /* (owner, persist: not yet) */
    struct table *t = table_find(b->t, b->family, name);
    if (t) {
        if (b->flags & NLM_F_EXCL)
            return -EEXIST;
        if (tb[TA_FLAGS])
            t->flags = flags;
        return 0;
    }
    int n = 0;
    for (struct table *x = b->t; x; x = x->next)
        n++;
    if (n >= TABLES_MAX)
        return -ENOSPC;
    if (!(t = kmalloc(sizeof *t)))
        return -ENOMEM;
    memset(t, 0, sizeof *t);
    int err = udata(tb[TA_USERDATA], &t->udata, &t->udlen);
    if (err < 0) {
        kfree(t);
        return err;
    }
    t->family = b->family;
    t->flags = flags;
    t->handle = nn()->next_handle++;
    memcpy(t->name, name, sizeof name);
    struct table **tp = &b->t;
    while (*tp)
        tp = &(*tp)->next;
    *tp = t;
    return 0;
}

static void unlink_table(struct batch *b, struct table *t)
{
    for (struct table **tp = &b->t; *tp; tp = &(*tp)->next)
        if (*tp == t) {
            *tp = t->next;
            table_free(t);
            return;
        }
}

static int del_table(struct batch *b, const struct nla **tb, int destroy)
{
    if (!tb[TA_NAME] && !tb[TA_HANDLE]) {      /* (nft flush ruleset): every table of the family */
        for (struct table *t = b->t, *n; t; t = n) {
            n = t->next;
            if (!b->family || t->family == b->family)
                unlink_table(b, t);
        }
        return 0;
    }
    struct table *t = 0;
    if (tb[TA_HANDLE]) {
        uint64_t h;
        if (be64(tb[TA_HANDLE], &h) < 0)
            return -EINVAL;
        for (struct table *x = b->t; x; x = x->next)
            if (x->handle == h && x->family == b->family)
                t = x;
    } else {
        char name[NAME_MAX_];
        if (str(tb[TA_NAME], name) < 0)
            return -EINVAL;
        t = table_find(b->t, b->family, name);
    }
    if (!t)
        return destroy ? 0 : -ENOENT;
    unlink_table(b, t);
    return 0;
}

static int base_chains_in(struct table *all)
{
    int n = 0;
    for (struct table *t = all; t; t = t->next)
        for (struct chain *c = t->chains; c; c = c->next)
            n += c->base;
    return n;
}

static int new_chain(struct batch *b, const struct nla **tb)
{
    struct table *t;
    int err = find_table(b, tb[CA_TABLE], &t);
    if (err < 0)
        return err;
    /* (CA_COUNTERS: a base chain's starting counts, as iptables-nft sends
       them; taken, not kept: the policy's counts are not told back) */
    uint32_t flags = 0;
    if (tb[CA_FLAGS] && be32(tb[CA_FLAGS], &flags) < 0)
        return -EINVAL;
    if (flags & ~CHAIN_BASE)
        return -EOPNOTSUPP;             /* (hardware offload, a binding chain) */
    char name[NAME_MAX_];
    struct chain *c = 0;
    if (tb[CA_NAME]) {
        if (str(tb[CA_NAME], name) < 0)
            return -EINVAL;
        c = chain_find(t, name);
    } else if (tb[CA_HANDLE]) {         /* (a rename or an update by handle) */
        uint64_t h;
        if (be64(tb[CA_HANDLE], &h) < 0)
            return -EINVAL;
        if (!(c = chain_by_handle(t, h)))
            return -ENOENT;
        memcpy(name, c->name, sizeof name);
    } else {
        return -EINVAL;
    }
    uint32_t hooknum = 0, policy = V_ACCEPT;
    int32_t prio = 0;
    int base = tb[CA_HOOK] != 0, nat = 0;
    if (base) {
        const struct nla *hb[HA_MAX + 1];
        if ((err = nested(tb[CA_HOOK], hb, HA_MAX)) < 0)
            return err;
        if (hb[HA_DEV] || hb[4])
            return -EOPNOTSUPP;         /* (a device: netdev's) */
        uint32_t pr;
        if (be32(hb[HA_HOOKNUM], &hooknum) < 0 || be32(hb[HA_PRIORITY], &pr) < 0)
            return -EINVAL;
        if (hooknum >= HOOKS)
            return -EOPNOTSUPP;
        prio = (int32_t)pr;
        /* nat: taken while it has no rules (libvirt makes its guest_nat
           chain for every network, rules only for a NAT one); route: not here */
        nat = tb[CA_TYPE] && str_is(tb[CA_TYPE], "nat") && hooknum != 2 /* forward */;
        if (tb[CA_TYPE] && !nat && !str_is(tb[CA_TYPE], "filter"))
            return -EOPNOTSUPP;
    } else if (tb[CA_TYPE]) {
        return -EINVAL;
    }
    if (tb[CA_POLICY]) {
        if (be32(tb[CA_POLICY], &policy) < 0)
            return -EINVAL;
        if (policy != V_ACCEPT && policy != V_DROP)
            return -EINVAL;
        if (!base && !(c && c->base))
            return -EOPNOTSUPP;
    }
    if (policy == V_DROP && (nat || (c && c->nat)) && t->family != FAM_IPV4)
        return -EOPNOTSUPP;             /* (an ip6 or inet nat chain is never run: a drop would not be) */
    uint32_t id = 0;
    if (tb[CA_ID] && be32(tb[CA_ID], &id) < 0)
        return -EINVAL;
    if (c) {                            /* there: its policy may change, nothing else */
        if (b->flags & NLM_F_EXCL)
            return -EEXIST;
        if (base && (!c->base || c->hook != hooknum || c->prio != prio || c->nat != nat))
            return -EOPNOTSUPP;
        if (tb[CA_POLICY])
            c->policy = policy;
        if (id)
            c->id = id;
        return 0;
    }
    int n = 0;
    for (struct chain *x = t->chains; x; x = x->next)
        n++;
    if (n >= CHAINS_MAX || (base && base_chains_in(b->t) >= HOOK_CHAINS))
        return -ENOSPC;
    if (!(c = kmalloc(sizeof *c)))
        return -ENOMEM;
    memset(c, 0, sizeof *c);
    if ((err = udata(tb[CA_USERDATA], &c->udata, &c->udlen)) < 0) {
        kfree(c);
        return err;
    }
    c->table = t;
    c->handle = nn()->next_handle++;
    c->id = id;
    c->base = base;
    c->nat = nat;
    c->hook = hooknum;
    c->prio = prio;
    c->policy = policy;
    memcpy(c->name, name, sizeof name);
    struct chain **cp = &t->chains;
    while (*cp)
        cp = &(*cp)->next;
    *cp = c;
    return 0;
}

static int del_chain(struct batch *b, const struct nla **tb, int destroy)
{
    struct table *t;
    int err = find_table(b, tb[CA_TABLE], &t);
    if (err < 0)
        return destroy && err == -ENOENT ? 0 : err;
    struct chain *c = 0;
    if (tb[CA_HANDLE]) {
        uint64_t h;
        if (be64(tb[CA_HANDLE], &h) < 0)
            return -EINVAL;
        c = chain_by_handle(t, h);
    } else {
        char name[NAME_MAX_];
        if (str(tb[CA_NAME], name) < 0)
            return -EINVAL;
        c = chain_find(t, name);
    }
    if (!c)
        return destroy ? 0 : -ENOENT;
    if (chain_use(c))
        return -EBUSY;                  /* a rule jumps to it */
    for (struct chain **cp = &t->chains; *cp; cp = &(*cp)->next)
        if (*cp == c) {
            *cp = c->next;
            break;
        }
    chain_free(c);
    return 0;
}

/* ---- expressions ---- */

/* a data register: its 32-bit word, room for len bytes; -1: no */
static int data_reg(const struct nla *a, uint32_t len)
{
    uint32_t r;
    if (be32(a, &r) < 0)
        return -1;
    int w;
    if (r >= 1 && r <= 4)
        w = (int)r * 4;                 /* NFT_REG_1..4: 16 bytes each */
    else if (r >= 8 && r <= 23)
        w = (int)r - 8 + 4;             /* NFT_REG32_00..15 */
    else
        return -1;
    if (len == 0 || w * 4 + len > 80)
        return -1;
    return w;
}

/* NFTA_DATA_VALUE: at most 16 bytes */
static int data_value(const struct nla *a, uint8_t out[16], uint32_t *len)
{
    const struct nla *tb[3];
    if (!a || nested(a, tb, 2) < 0 || !tb[DATA_VALUE] || tb[DATA_VERDICT])
        return -EINVAL;
    uint32_t n = nla_len(tb[DATA_VALUE]);
    if (n == 0 || n > 16)
        return -EINVAL;
    memset(out, 0, 16);
    memcpy(out, nla_data(tb[DATA_VALUE]), n);
    *len = n;
    return 0;
}

/* an extension's name and revision: done here? (the probe's and the parse's) */
static int xt_known(int family, int target, const char *n, uint32_t rev)
{
    if (family == FAM_IPV6) {           /* ip6tables': its own icmp6, hl, rt; no icmp, addrtype */
        if (!strcmp(n, "icmp") || !strcmp(n, "addrtype"))
            return 0;
        if (!target && rev == 0 && (!strcmp(n, "icmp6") || !strcmp(n, "hl") || !strcmp(n, "rt")))
            return 1;
    } else if (!target && (!strcmp(n, "icmp6") || !strcmp(n, "hl") || !strcmp(n, "rt"))) {
        return 0;
    }
    if (target && family != FAM_IPV6 && (!strcmp(n, "SNAT") || !strcmp(n, "DNAT")))
        return rev <= 2;
    if (target && family != FAM_IPV6 && (!strcmp(n, "MASQUERADE") || !strcmp(n, "REDIRECT")))
        return rev == 0;
    if (target && !strcmp(n, "MARK"))
        return rev == 2;
    if (!target && !strcmp(n, "mark"))
        return rev == 1;
    if (target)
        return rev == 0 && (!strcmp(n, "REJECT") || !strcmp(n, "LOG"));
    if (!strcmp(n, "conntrack"))
        return rev >= 1 && rev <= 3;
    if (!strcmp(n, "multiport") || !strcmp(n, "addrtype"))
        return rev == 1;
    return rev == 0 && (!strcmp(n, "tcp") || !strcmp(n, "udp") || !strcmp(n, "icmp") || !strcmp(n, "comment") ||
                        !strcmp(n, "state") || !strcmp(n, "limit"));
}

static int xt_parse(int family, int target, const struct nla *data, struct expr *e)
{
    const struct nla *tb[4];
    char n[32];
    uint32_t rev;
    int err = nested(data, tb, 3);
    if (err < 0)
        return err;
    if (!tb[1] || !tb[2] || !tb[3] || nla_len(tb[1]) >= sizeof n || be32(tb[2], &rev) < 0)
        return -EINVAL;
    memset(n, 0, sizeof n);
    memcpy(n, nla_data(tb[1]), nla_len(tb[1]));
    if (!xt_known(family, target, n, rev))
        return -EOPNOTSUPP;
    const uint8_t *in = nla_data(tb[3]);
    uint32_t len = nla_len(tb[3]);
    memset(e, 0, sizeof *e);
    e->kind = E_XT;
#define NEED(k) do { if (len < (k)) return -EINVAL; } while (0)
    if (target && !strcmp(n, "REJECT") && family == FAM_IPV6) {    /* ip6t_reject_info: with */
        NEED(4);
        static const uint8_t code6[9] = { 0, 1, 2, 3, 4, 0xFF, 0xFE, 5, 6 };
        uint32_t w = he32(in);
        if (w > 8 || code6[w] == 0xFF)
            return -EINVAL;
        e->op = XT_REJECT;
        e->a = code6[w] == 0xFE ? 1 : 0;
        e->b = code6[w] == 0xFE ? 0 : code6[w];
        return 0;
    }
    if (!strcmp(n, "icmp6")) {          /* type, code[2], invflags: as icmp's */
        NEED(4);
        e->op = XT_ICMP;
        memcpy(e->d1, in, 3);
        e->b = in[3] & 1;
        return 0;
    }
    if (!strcmp(n, "hl")) {             /* mode, hop_limit */
        NEED(2);
        if (in[0] > 3)
            return -EINVAL;
        e->op = XT_HL;
        e->a = in[0];
        e->b = in[1];
        return 0;
    }
    if (!strcmp(n, "rt")) {             /* rt_type, segsleft[2], hdrlen, flags, invflags, addrs: the type alone here */
        NEED(18);
        if (in[16] & ~1u)
            return -EOPNOTSUPP;         /* (segments left, length, addresses) */
        e->op = XT_RT;
        e->a = he32(in);
        e->b = in[16];
        e->size = in[17] & 1;
        return 0;
    }
    if (target && !strcmp(n, "REJECT")) {       /* ipt_reject_info: with */
        NEED(4);
        static const uint8_t code[9] = { 0, 1, 2, 3, 0xFF, 9, 10, 0xFE, 13 };
        uint32_t w = he32(in);
        if (w > 8 || code[w] == 0xFF)
            return -EINVAL;             /* (echo-reply: gone from Linux too) */
        e->op = XT_REJECT;
        e->a = code[w] == 0xFE ? 1 : 0; /* TCP reset, else ICMP unreachable */
        e->b = code[w] == 0xFE ? 0 : code[w];
        return 0;
    }
    if (target && (!strcmp(n, "SNAT") || !strcmp(n, "DNAT") || !strcmp(n, "MASQUERADE") || !strcmp(n, "REDIRECT"))) {
        /* revision 0: nf_nat_ipv4_multi_range_compat (rangesize, then flags,
           min_ip, max_ip, min and max port); 1 and 2: nf_nat_range(2)
           (flags, min_addr[16], max_addr[16], min and max port; base) */
        uint32_t flags;
        e->kind = E_NAT;
        e->op = n[0] == 'S' ? NAT_SNAT : n[0] == 'D' ? NAT_DNAT : n[0] == 'M' ? NAT_MASQ : NAT_REDIR;
        e->size = 1;                    /* (given here, not in registers) */
        if (rev == 0) {
            NEED(20);
            if (he32(in) != 1)
                return -EINVAL;         /* (one range, as Linux) */
            flags = he32(in + 4);
            memcpy(e->d1, in + 8, 8);   /* min_ip, max_ip (network order) */
            memcpy(e->d1 + 8, in + 16, 4);      /* the ports (network order) */
        } else {
            NEED(40);
            flags = he32(in);
            memcpy(e->d1, in + 4, 4);
            memcpy(e->d1 + 4, in + 20, 4);
            memcpy(e->d1 + 8, in + 36, 4);
        }
        if (flags & ~(uint32_t)NATF_TAKEN)
            return -EOPNOTSUPP;         /* (a port offset, netmap) */
        if ((e->op == NAT_SNAT || e->op == NAT_DNAT) && !(flags & (NATF_MAP_IPS | NATF_PROTO)))
            return -EINVAL;
        if (e->op == NAT_MASQ || e->op == NAT_REDIR)
            flags &= ~(uint32_t)NATF_MAP_IPS;
        e->a = flags;
        return 0;
    }
    if (target && !strcmp(n, "MARK")) {           /* v2: mark, mask */
        NEED(8);
        e->op = XT_SETMARK;
        e->a = he32(in);
        e->b = he32(in + 4);
        return 0;
    }
    if (target) {                       /* LOG: level, logflags, prefix[30] */
        NEED(32);
        e->op = XT_LOG;
        memcpy(e->d1, in + 2, 16);      /* the prefix (29 and a NUL): over d1 and d2 */
        memcpy(e->d2, in + 18, 14);
        e->d2[13] = 0;
        return 0;
    }
    if (!strcmp(n, "tcp") || !strcmp(n, "udp")) {
        int tcp = n[0] == 't';
        NEED(tcp ? 12 : 10);
        e->op = tcp ? XT_TCP : XT_UDP;
        memcpy(e->d1, in, 8);           /* the port ranges */
        if (tcp) {
            if (in[8])
                return -EOPNOTSUPP;     /* (--tcp-option) */
            e->d1[8] = in[9];
            e->d1[9] = in[10];
            e->b = in[11] & 7;
        } else {
            e->b = in[8] & 3;
        }
        return 0;
    }
    if (!strcmp(n, "icmp")) {           /* type, code[2], invflags */
        NEED(4);
        e->op = XT_ICMP;
        memcpy(e->d1, in, 3);
        e->b = in[3] & 1;
        return 0;
    }
    if (!strcmp(n, "comment")) {
        e->op = XT_COMMENT;
        return 0;
    }
    if (!strcmp(n, "state")) {          /* statemask */
        NEED(4);
        e->op = XT_STATE;
        e->a = he32(in);
        return 0;
    }
    if (!strcmp(n, "conntrack")) {
        /* 8 addresses and masks (128), expires (8), l4proto, 4 ports (10):
           then match_flags, invert_flags, state_mask (u8 in rev 1, u16 after) */
        NEED(rev == 1 ? 149 : 152);
        unsigned mf = rev == 1 ? in[146] : he16(in + 146);
        unsigned inv = rev == 1 ? in[147] : he16(in + 148);
        unsigned st = rev == 1 ? in[148] : he16(in + 150);
        if (mf & ~(1u | 0x2000u))
            return -EOPNOTSUPP;         /* (anything but --ctstate, or -m state: its alias flag) */
        e->op = XT_STATE;
        e->a = mf ? st : 0xFFFF;
        e->b = (inv & 1) != 0;
        return 0;
    }
    if (!strcmp(n, "multiport")) {      /* v1: flags, count, ports[15], pflags[15], invert */
        NEED(48);
        if (in[0] > 2 || in[1] > 15)
            return -EINVAL;
        e->op = XT_MULTIPORT;
        memcpy(e->d1, in + 2, 30);
        for (int i = 0; i < 15; i++)
            if (in[32 + i])
                e->a |= 1u << i;
        e->b = in[0] | (uint32_t)in[1] << 8 | (uint32_t)(in[47] & 1) << 16;
        return 0;
    }
    if (!strcmp(n, "mark")) {           /* v1: mark, mask, invert */
        NEED(12);
        e->op = XT_MARK;
        e->a = he32(in);
        e->b = he32(in + 4);
        e->len = in[8] != 0;
        return 0;
    }
    if (!strcmp(n, "addrtype")) {       /* v1: source, dest, flags */
        NEED(8);
        uint32_t fl = he32(in + 4);
        if (fl & ~3u)
            return -EOPNOTSUPP;         /* (--limit-iface-in/out) */
        e->op = XT_ADDRTYPE;
        e->a = he16(in) | (uint32_t)he16(in + 2) << 16;
        e->b = fl;
        return 0;
    }
    if (!strcmp(n, "limit")) {          /* avg, burst */
        NEED(8);
        e->op = XT_LIMIT;
        e->a = he32(in);
        e->b = he32(in + 4);
        if (!e->a || !e->b)
            return -EINVAL;
        e->packets = (uint64_t)e->a * e->b;     /* a full bucket */
        e->bytes = clock_ns() / 100000;
        return 0;
    }
#undef NEED
    return -EOPNOTSUPP;
}

/* the revision probe (NFNL_SUBSYS_NFT_COMPAT, NFNL_MSG_COMPAT_GET): the
   extension told back if done here, else ENOENT, as Linux without it */
static void compat_get(struct out *o, const struct nlh *h)
{
    const struct nla *tb[4];
    char n[32];
    uint32_t rev, type;
    const uint8_t *body = (const uint8_t *)(h + 1) + 4;
    if (h->len < sizeof *h + 4 || parse(body, h->len - (uint32_t)sizeof *h - 4, tb, 3) < 0 ||
        !tb[1] || !tb[2] || !tb[3] || nla_len(tb[1]) >= sizeof n || be32(tb[2], &rev) < 0 || be32(tb[3], &type) < 0) {
        ack(o, h, -EINVAL);
        return;
    }
    memset(n, 0, sizeof n);
    memcpy(n, nla_data(tb[1]), nla_len(tb[1]));
    if (!xt_known(((const uint8_t *)(h + 1))[0], type == 1, n, rev)) {
        ack(o, h, -ENOENT);
        return;
    }
    static struct msg m;
    m_begin(&m, 11 << 8 | 0, 0, h->seq, h->pid, ((const uint8_t *)(h + 1))[0]);
    putstr(&m, 1, n);
    put32(&m, 2, rev);
    put32(&m, 3, type);
    m_end(&m);
    emit(o, &m);
}

static int expr_parse(struct batch *b, struct table *t, const char *name, const struct nla *data, struct expr *e)
{
    const struct nla *tb[9];
    memset(e, 0, sizeof *e);
    int err;
    uint32_t v, len;
    if (strcmp(name, "counter") == 0) {
        e->kind = E_COUNTER;
        if (data) {
            if ((err = nested(data, tb, 3)) < 0)
                return err;
            if (tb[1] && be64(tb[1], &e->bytes) < 0)
                return -EINVAL;
            if (tb[2] && be64(tb[2], &e->packets) < 0)
                return -EINVAL;
        }
        return 0;
    }
    if (!data && strcmp(name, "masq") && strcmp(name, "redir"))
        return -EINVAL;                 /* (a bare masquerade or redirect: none needed) */
    if (strcmp(name, "immediate") == 0) {
        if ((err = nested(data, tb, 2)) < 0)
            return err;
        e->kind = E_IMM;
        uint32_t r;
        if (be32(tb[1], &r) < 0 || !tb[2])
            return -EINVAL;
        const struct nla *db[3];
        if ((err = nested(tb[2], db, 2)) < 0)
            return err;
        if (r == 0) {                   /* the verdict */
            const struct nla *vb[4];
            if (!db[DATA_VERDICT] || (err = nested(db[DATA_VERDICT], vb, 3)) < 0)
                return err < 0 ? err : -EINVAL;
            if (be32(vb[VA_CODE], &v) < 0)
                return -EINVAL;
            int code = (int)v;
            if (code == V_JUMP || code == V_GOTO) {
                struct chain *to = 0;
                char cn[NAME_MAX_];
                if (vb[VA_CHAIN]) {
                    if (str(vb[VA_CHAIN], cn) < 0)
                        return -EINVAL;
                    to = chain_find(t, cn);
                } else if (vb[VA_CHAIN_ID]) {
                    uint32_t id;
                    if (be32(vb[VA_CHAIN_ID], &id) < 0)
                        return -EINVAL;
                    to = chain_by_id(t, id);
                } else {
                    return -EINVAL;
                }
                if (!to)
                    return -ENOENT;
                if (to->base)
                    return -EOPNOTSUPP;     /* (as Linux: never into a base chain) */
                e->jump = to->handle;
                e->to = to;
            } else if (vb[VA_CHAIN] || vb[VA_CHAIN_ID]) {
                return -EINVAL;
            } else if (code != V_ACCEPT && code != V_DROP && code != V_CONTINUE && code != V_RETURN) {
                return -EOPNOTSUPP;         /* (queue, stolen, a drop's errno) */
            }
            e->a = (uint32_t)code;
            e->dreg = 0;
            return 0;
        }
        if ((err = data_value(tb[2], e->d1, &len)) < 0)
            return err;
        int w = data_reg(tb[1], len);
        if (w < 0)
            return -EINVAL;
        e->dreg = (uint8_t)w;
        e->len = (uint8_t)len;
        return 0;
    }
    if (strcmp(name, "cmp") == 0) {
        if ((err = nested(data, tb, 3)) < 0)
            return err;
        e->kind = E_CMP;
        if (be32(tb[2], &v) < 0 || v > 5 || (err = data_value(tb[3], e->d1, &len)) < 0)
            return -EINVAL;
        int w = data_reg(tb[1], len);
        if (w < 0)
            return -EINVAL;
        e->op = (uint8_t)v;
        e->sreg = (uint8_t)w;
        e->len = (uint8_t)len;
        return 0;
    }
    if (strcmp(name, "range") == 0) {
        if ((err = nested(data, tb, 4)) < 0)
            return err;
        e->kind = E_RANGE;
        uint32_t l2;
        if (be32(tb[2], &v) < 0 || v > 1 || data_value(tb[3], e->d1, &len) < 0 ||
            data_value(tb[4], e->d2, &l2) < 0 || len != l2)
            return -EINVAL;
        int w = data_reg(tb[1], len);
        if (w < 0)
            return -EINVAL;
        e->op = (uint8_t)v;
        e->sreg = (uint8_t)w;
        e->len = (uint8_t)len;
        return 0;
    }
    if (strcmp(name, "payload") == 0) {
        if ((err = nested(data, tb, 8)) < 0)
            return err;
        if (tb[5])
            return -EOPNOTSUPP;         /* (a write: mangling) */
        for (int i = 6; i <= 8; i++)
            if (tb[i] && (be32(tb[i], &v) < 0 || v))
                return -EOPNOTSUPP;
        e->kind = E_PAYLOAD;
        uint32_t off;
        if (be32(tb[2], &e->a) < 0 || be32(tb[3], &off) < 0 || be32(tb[4], &len) < 0)
            return -EINVAL;
        if (e->a != 1 && e->a != 2)
            return -EOPNOTSUPP;         /* (the link layer's, an inner header's) */
        if (len == 0 || len > 16 || off > 255)
            return -EINVAL;
        int w = data_reg(tb[1], len);
        if (w < 0)
            return -EINVAL;
        e->b = off;
        e->dreg = (uint8_t)w;
        e->len = (uint8_t)len;
        return 0;
    }
    if (strcmp(name, "meta") == 0) {
        if ((err = nested(data, tb, 3)) < 0)
            return err;
        e->kind = E_META;
        if (be32(tb[2], &e->a) < 0)
            return -EINVAL;
        if (tb[3]) {                    /* setting one: a mark (a priority: not here) */
            if (e->a != MK_MARK)
                return -EOPNOTSUPP;
            int w = data_reg(tb[3], 4);
            if (w < 0)
                return -EINVAL;
            e->op = 1;
            e->sreg = (uint8_t)w;
            return 0;
        }
        switch (e->a) {
        case MK_LEN: case MK_MARK: case MK_IIF: case MK_OIF: len = 4; break;
        case MK_PROTOCOL: case MK_IIFTYPE: case MK_OIFTYPE: len = 2; break;
        case MK_NFPROTO: case MK_L4PROTO: len = 1; break;
        case MK_IIFNAME: case MK_OIFNAME: len = 16; break;
        default: return -EOPNOTSUPP;    /* (skuid, cgroup, time...: not yet) */
        }
        int w = data_reg(tb[1], len);
        if (w < 0)
            return -EINVAL;
        e->dreg = (uint8_t)w;
        e->len = (uint8_t)len;
        return 0;
    }
    if (strcmp(name, "bitwise") == 0) {
        if ((err = nested(data, tb, 7)) < 0)
            return err;
        if ((tb[6] && (be32(tb[6], &v) < 0 || v)) || tb[7])
            return -EOPNOTSUPP;         /* (shifts, and/or/xor of registers) */
        e->kind = E_BITWISE;
        uint32_t lm, lx;
        if (be32(tb[3], &len) < 0 || len == 0 || len > 16 ||
            data_value(tb[4], e->d1, &lm) < 0 || data_value(tb[5], e->d2, &lx) < 0 || lm != len || lx != len)
            return -EINVAL;
        int ws = data_reg(tb[1], len), wd = data_reg(tb[2], len);
        if (ws < 0 || wd < 0)
            return -EINVAL;
        e->sreg = (uint8_t)ws;
        e->dreg = (uint8_t)wd;
        e->len = (uint8_t)len;
        return 0;
    }
    if (strcmp(name, "byteorder") == 0) {
        if ((err = nested(data, tb, 5)) < 0)
            return err;
        e->kind = E_BYTEORDER;
        uint32_t size;
        if (be32(tb[3], &v) < 0 || v > 1 || be32(tb[4], &len) < 0 || be32(tb[5], &size) < 0)
            return -EINVAL;
        if ((size != 2 && size != 4 && size != 8) || len == 0 || len > 16 || len % size)
            return -EINVAL;
        int ws = data_reg(tb[1], len), wd = data_reg(tb[2], len);
        if (ws < 0 || wd < 0)
            return -EINVAL;
        e->op = (uint8_t)v;
        e->sreg = (uint8_t)ws;
        e->dreg = (uint8_t)wd;
        e->len = (uint8_t)len;
        e->size = (uint8_t)size;
        return 0;
    }
    if (strcmp(name, "lookup") == 0) {
        if ((err = nested(data, tb, 5)) < 0)
            return err;
        if (tb[3])
            return -EOPNOTSUPP;         /* (a map: not yet) */
        struct set *s = 0;
        if (tb[4]) {                    /* (made in this batch: by its id first) */
            uint32_t id;
            if (be32(tb[4], &id) < 0)
                return -EINVAL;
            for (struct set *x = t->sets; x; x = x->next)
                if (x->id == id && id)
                    s = x;
        }
        if (!s && tb[1]) {
            char sn[NAME_MAX_];
            if (str(tb[1], sn) < 0)
                return -EINVAL;
            for (struct set *x = t->sets; x; x = x->next)
                if (strcmp(x->name, sn) == 0)
                    s = x;
        }
        if (!s)
            return -ENOENT;
        uint32_t fl = 0;
        if (tb[5] && (be32(tb[5], &fl) < 0 || (fl & ~1u)))
            return -EINVAL;
        int w = data_reg(tb[2], s->klen);
        if (w < 0)
            return -EINVAL;
        e->kind = E_LOOKUP;
        e->sreg = (uint8_t)w;
        e->len = (uint8_t)s->klen;
        e->op = (uint8_t)(fl & 1);      /* NFT_LOOKUP_F_INV */
        e->jump = s->handle;
        e->set = s;
        return 0;
    }
    if (strcmp(name, "match") == 0 || strcmp(name, "target") == 0)
        return xt_parse(b->family, strcmp(name, "target") == 0, data, e);
    if (strcmp(name, "limit") == 0) {   /* RATE (u64), UNIT (u64, s), BURST, TYPE (0 packets), FLAGS (1 invert) */
        uint64_t rate, unit;
        uint32_t burst = 0, type = 0, fl = 0;
        if ((err = nested(data, tb, 5)) < 0)
            return err;
        if (be64(tb[1], &rate) < 0 || be64(tb[2], &unit) < 0 || !rate || !unit || unit > 7 * 86400)
            return -EINVAL;
        if ((tb[3] && be32(tb[3], &burst) < 0) || (tb[4] && be32(tb[4], &type) < 0) || (tb[5] && be32(tb[5], &fl) < 0))
            return -EINVAL;
        if (type != 0 || (fl & ~1u))
            return -EOPNOTSUPP;         /* (bytes per second) */
        memset(e, 0, sizeof *e);
        e->kind = E_XT;
        e->op = XT_NLIMIT;
        uint64_t cost = unit * 1000000 / rate;      /* microseconds a packet */
        if (!cost)
            cost = 1;
        uint64_t cap = cost * (burst ? burst : 5);  /* (Linux's default burst for packets: 5) */
        memcpy(e->d1, &cost, 8);
        memcpy(e->d1 + 8, &cap, 8);
        e->b = fl & 1;
        e->packets = cap;               /* a full bucket */
        e->bytes = clock_ns() / 1000;
        return 0;
    }
    if (strcmp(name, "log") == 0) {     /* GROUP, PREFIX, SNAPLEN, QTHRESHOLD, LEVEL, FLAGS: the prefix and a line */
        if ((err = nested(data, tb, 6)) < 0)
            return err;
        if (tb[1] || tb[3] || tb[4])
            return -EOPNOTSUPP;         /* (nflog to a group) */
        memset(e, 0, sizeof *e);
        e->kind = E_XT;
        e->op = XT_LOG;
        if (tb[2]) {
            uint32_t l = nla_len(tb[2]);
            uint8_t pre[30];
            memset(pre, 0, sizeof pre);
            memcpy(pre, nla_data(tb[2]), l < 29 ? l : 29);
            memcpy(e->d1, pre, 16);
            memcpy(e->d2, pre + 16, 14);
        }
        return 0;
    }
    if (strcmp(name, "reject") == 0) {
        if ((err = nested(data, tb, 2)) < 0)
            return err;
        if (be32(tb[1], &v) < 0 || v > 2)
            return -EINVAL;
        uint32_t code = 0;
        if (tb[2]) {
            if (nla_len(tb[2]) != 1)
                return -EINVAL;
            code = *(const uint8_t *)nla_data(tb[2]);
        }
        if ((v == 0 && code > 15) || (v == 2 && code > 3))
            return -EINVAL;
        e->kind = E_REJECT;
        e->a = v;
        e->b = code;
        return 0;
    }
    if (strcmp(name, "ct") == 0) {
        if ((err = nested(data, tb, 4)) < 0)
            return err;
        if (tb[3] || tb[4])
            return -EOPNOTSUPP;         /* (a direction's tuple; setting a mark) */
        if (be32(tb[2], &v) < 0)
            return -EINVAL;
        if (v != 0)
            return -EOPNOTSUPP;         /* (state alone: not status, mark, ...) */
        int w = data_reg(tb[1], 4);
        if (w < 0)
            return -EINVAL;
        e->kind = E_CT;
        e->dreg = (uint8_t)w;
        e->len = 4;
        return 0;
    }
    if (strcmp(name, "masq") == 0 || strcmp(name, "nat") == 0 || strcmp(name, "redir") == 0) {
        /* masq: flags 1, proto min 2, max 3; redir: proto min 1, max 2,
           flags 3; nat: type 1, family 2, addr min 3, max 4, proto min 5,
           max 6, flags 7 (registers) */
        int masq = name[0] == 'm', redir = name[0] == 'r';
        if (!data && (masq || redir))
            memset(tb, 0, 8 * sizeof tb[0]);    /* (a bare masquerade: no attributes) */
        else if ((err = nested(data, tb, 7)) < 0)
            return err;
        const struct nla *fl = masq ? tb[1] : redir ? tb[3] : tb[7];
        const struct nla *regs[4] = { 0, 0, masq ? tb[2] : redir ? tb[1] : tb[5], masq ? tb[3] : redir ? tb[2] : tb[6] };
        uint32_t flags = 0;
        if (fl && be32(fl, &flags) < 0)
            return -EINVAL;
        if (flags & ~(uint32_t)NATF_TAKEN)
            return -EOPNOTSUPP;         /* (a port offset, netmap: not here) */
        memset(e->d2, 0xFF, 4);
        e->kind = E_NAT;
        e->a = flags;
        e->op = masq ? NAT_MASQ : redir ? NAT_REDIR : NAT_SNAT;
        if (!masq && !redir) {
            uint32_t type, fam;
            if (be32(tb[1], &type) < 0 || type > 1 || be32(tb[2], &fam) < 0)
                return -EINVAL;
            if (fam != FAM_IPV4)
                return -EOPNOTSUPP;     /* (IPv6 NAT: not here) */
            e->op = (uint8_t)type;
            regs[0] = tb[3], regs[1] = tb[4];
            if (!tb[3] && !tb[5])
                return -EINVAL;
        }
        for (int i = 0; i < 4; i++) {
            if (!regs[i])
                continue;
            int w = data_reg(regs[i], i < 2 ? 4 : 2);
            if (w < 0)
                return -EINVAL;
            e->d2[i] = (uint8_t)w;
        }
        if ((e->d2[1] != 0xFF && e->d2[0] == 0xFF) || (e->d2[3] != 0xFF && e->d2[2] == 0xFF))
            return -EINVAL;
        return 0;
    }
    (void)b;
    return -EOPNOTSUPP;                 /* (log to a group, queue, dup, ...: not yet) */
}

/* how deep jumps go from c: > STACK_MAX for a loop or too deep */
static int depth_of(struct chain *c, int path)
{
    if (c->vmark == 1 || path > STACK_MAX)
        return STACK_MAX + 1;           /* on the path already: a loop */
    if (c->vmark == 2)
        return c->vdepth;
    c->vmark = 1;
    int d = 0;
    for (struct rule *r = c->rules; r && d <= STACK_MAX; r = r->next)
        for (int i = 0; i < r->nexpr; i++)
            if (r->e[i].kind == E_IMM && r->e[i].to) {
                int k = 1 + depth_of(r->e[i].to, path + 1);
                if (k > d)
                    d = k;
            }
    c->vmark = 2;
    c->vdepth = d;
    return d;
}

/* every chain of t: no loop, no deeper than the jump stack */
static int table_valid(struct table *t)
{
    for (struct chain *c = t->chains; c; c = c->next)
        c->vmark = 0;
    for (struct chain *c = t->chains; c; c = c->next)
        if (depth_of(c, 0) > STACK_MAX)
            return 0;
    return 1;
}

/* the kinds of NAT a chain reaches (1: the source's, 2: the destination's) */
static int nat_kinds(struct chain *c, int depth)
{
    int k = 0;
    if (depth > STACK_MAX)
        return 0;
    for (struct rule *r = c->rules; r; r = r->next)
        for (int i = 0; i < r->nexpr; i++) {
            const struct expr *e = &r->e[i];
            if (e->kind == E_NAT)
                k |= e->op == NAT_SNAT || e->op == NAT_MASQ ? 1 : 2;
            else if (e->kind == E_IMM && e->to)
                k |= nat_kinds(e->to, depth + 1);
        }
    return k;
}

/* at commit: a nat expression only where it runs: reached from an ip
   table's nat chain of a hook for its kind (snat, masquerade:
   postrouting, input; dnat, redirect: prerouting, output), as Linux's
   hook validation */
static int nat_check(struct table *all)
{
    for (struct table *t = all; t; t = t->next)
        for (struct chain *c = t->chains; c; c = c->next) {
            if (!c->base)
                continue;
            int k = nat_kinds(c, 0);
            if (!k)
                continue;
            if (!c->nat || t->family != FAM_IPV4)
                return -EOPNOTSUPP;
            if ((k & 1) && c->hook != NFT_POSTROUTING && c->hook != NFT_INPUT)
                return -EOPNOTSUPP;
            if ((k & 2) && c->hook != NFT_PREROUTING && c->hook != NFT_OUTPUT)
                return -EOPNOTSUPP;
        }
    return 0;
}

static int count_rules(struct table *all)
{
    int n = 0;
    for (struct table *t = all; t; t = t->next)
        for (struct chain *c = t->chains; c; c = c->next)
            for (struct rule *r = c->rules; r; r = r->next)
                n++;
    return n;
}

static int find_chain(struct table *t, const struct nla *name, const struct nla *id, struct chain **out)
{
    if (name) {
        char n[NAME_MAX_];
        if (str(name, n) < 0)
            return -EINVAL;
        *out = chain_find(t, n);
    } else if (id) {
        uint32_t i;
        if (be32(id, &i) < 0)
            return -EINVAL;
        *out = chain_by_id(t, i);
    } else {
        return -EINVAL;
    }
    return *out ? 0 : -ENOENT;
}

/* a rule's expressions, a list of NFTA_LIST_ELEM { NAME, DATA }, into ex[EXPRS_MAX]: how many */
static int rule_exprs(struct batch *b, struct table *t, const struct nla *list, struct expr *ex)
{
    int n = 0, err;
    const uint8_t *p = nla_data(list);
    uint32_t left = nla_len(list);
    while (left >= 4) {
        const struct nla *el = (const struct nla *)p;
        if (el->len < 4 || el->len > left || (el->type & 0x3fff) != LIST_ELEM)
            return -EINVAL;
        if (n >= EXPRS_MAX)
            return -E2BIG;
        const struct nla *eb[3];
        char name[32];
        if ((err = nested(el, eb, 2)) < 0)
            return err;
        if (!eb[EA_NAME] || nla_len(eb[EA_NAME]) >= sizeof name)
            return -EINVAL;
        memset(name, 0, sizeof name);
        memcpy(name, nla_data(eb[EA_NAME]), nla_len(eb[EA_NAME]));
        if ((err = expr_parse(b, t, name, eb[EA_DATA], &ex[n])) < 0)
            return err;
        n++;
        uint32_t step = NLA_ALIGN(el->len);
        if (step >= left)
            break;
        p += step;
        left -= step;
    }
    for (int i = 0; i < n; i++)
        if (ex[i].kind == E_NAT && t->family != FAM_IPV4)
            return -EOPNOTSUPP;         /* (NAT: IPv4's alone) */
    return n;
}

static int new_rule(struct batch *b, const struct nla **tb)
{
    struct table *t;
    struct chain *c;
    int err = find_table(b, tb[RA_TABLE], &t);
    if (err < 0)
        return err;
    if ((err = find_chain(t, tb[RA_CHAIN], tb[RA_CHAIN_ID], &c)) < 0)
        return err;
    if (c->nat && t->family != FAM_IPV4)
        return -EOPNOTSUPP;             /* (an ip6 or inet nat chain is never run: no IPv6 NAT here) */
    if (tb[RA_POSITION_ID])
        return -EOPNOTSUPP;
    if (tb[RA_COMPAT]) {                /* iptables-nft's: the rule's protocol, for its matches (which check it themselves) */
        const struct nla *cb[3];
        uint32_t v;
        if ((err = nested(tb[RA_COMPAT], cb, 2)) < 0 || (cb[1] && be32(cb[1], &v) < 0) || (cb[2] && be32(cb[2], &v) < 0))
            return err < 0 ? err : -EINVAL;
    }
    if (!tb[RA_EXPRESSIONS])
        return -EINVAL;
    uint32_t rawlen = nla_len(tb[RA_EXPRESSIONS]);
    if (rawlen > RAW_MAX)
        return -E2BIG;
    if (b->nrules < 0)
        b->nrules = count_rules(b->t);
    if (b->nrules >= RULES_MAX)
        return -ENOSPC;
    struct expr *ex = kmalloc(EXPRS_MAX * sizeof *ex);  /* (too much for a kernel stack) */
    if (!ex)
        return -ENOMEM;
    int n = rule_exprs(b, t, tb[RA_EXPRESSIONS], ex);
    struct rule *r = n < 0 ? 0 : kmalloc(sizeof *r + (size_t)n * sizeof r->e[0]);
    if (!r) {
        kfree(ex);
        return n < 0 ? n : -ENOMEM;
    }
    memset(r, 0, sizeof *r);
    memcpy(r->e, ex, (size_t)n * sizeof ex[0]);
    kfree(ex);
    r->nexpr = (uint16_t)n;
    r->rawlen = (uint16_t)rawlen;
    if (rawlen && !(r->raw = kmalloc(rawlen))) {
        kfree(r);
        return -ENOMEM;
    }
    if (rawlen)
        memcpy(r->raw, nla_data(tb[RA_EXPRESSIONS]), rawlen);
    if ((err = udata(tb[RA_USERDATA], &r->udata, &r->udlen)) < 0) {
        kfree(r->raw);
        kfree(r);
        return err;
    }
    if (tb[RA_ID])
        be32(tb[RA_ID], &r->id);
    /* where: replacing a handle; after (append) or before a position; else the end or the start */
    struct rule **at = &c->rules, *old = 0;
    if (b->flags & NLM_F_REPLACE) {
        uint64_t h;
        if (be64(tb[RA_HANDLE], &h) < 0) {
            rule_free(r);
            return -EINVAL;
        }
        while (*at && (*at)->handle != h)
            at = &(*at)->next;
        if (!*at) {
            rule_free(r);
            return -ENOENT;
        }
        old = *at;
        r->next = old->next;
        r->handle = old->handle;
        *at = r;
    } else {
        if (tb[RA_POSITION]) {
            uint64_t h;
            if (be64(tb[RA_POSITION], &h) < 0) {
                rule_free(r);
                return -EINVAL;
            }
            while (*at && (*at)->handle != h)
                at = &(*at)->next;
            if (!*at) {
                rule_free(r);
                return -ENOENT;
            }
            if (b->flags & NLM_F_APPEND)
                at = &(*at)->next;
        } else if (b->flags & NLM_F_APPEND) {
            if (b->tail_of == c)
                at = &b->tail->next;
            while (*at)
                at = &(*at)->next;
        }
        r->handle = nn()->next_handle++;
        r->next = *at;
        *at = r;
    }
    b->tail_of = 0;
    int jumps = 0;
    for (int i = 0; i < n; i++)
        jumps |= r->e[i].kind == E_IMM && r->e[i].to;
    if (jumps && !table_valid(t)) {     /* a loop, or deeper than 16 jumps: undone */
        if (old) {
            *at = old;
        } else {
            *at = r->next;
        }
        rule_free(r);
        return -ELOOP;
    }
    if (old)
        rule_free(old);
    else
        b->nrules++;
    if (!r->next)
        b->tail_of = c, b->tail = r;
    b->last = r->handle;
    return 0;
}

static int del_rule(struct batch *b, const struct nla **tb, int destroy)
{
    struct table *t;
    int err = find_table(b, tb[RA_TABLE], &t);
    if (err < 0)
        return destroy && err == -ENOENT ? 0 : err;
    struct chain *only = 0;
    if (tb[RA_CHAIN] || tb[RA_CHAIN_ID])
        if ((err = find_chain(t, tb[RA_CHAIN], tb[RA_CHAIN_ID], &only)) < 0)
            return destroy && err == -ENOENT ? 0 : err;
    if (tb[RA_HANDLE]) {
        uint64_t h;
        if (be64(tb[RA_HANDLE], &h) < 0 || !only)
            return -EINVAL;
        for (struct rule **rp = &only->rules; *rp; rp = &(*rp)->next)
            if ((*rp)->handle == h) {
                struct rule *r = *rp;
                *rp = r->next;
                rule_free(r);
                return 0;
            }
        return destroy ? 0 : -ENOENT;
    }
    /* no handle: the chain's rules, or every chain's in the table (a flush) */
    for (struct chain *c = t->chains; c; c = c->next) {
        if (only && c != only)
            continue;
        while (c->rules) {
            struct rule *r = c->rules;
            c->rules = r->next;
            rule_free(r);
        }
    }
    return 0;
}

/* ---- sets ---- */

#define SA_TABLE 1
#define SA_NAME 2
#define SA_FLAGS 3
#define SA_KEY_TYPE 4
#define SA_KEY_LEN 5
#define SA_DATA_TYPE 6
#define SA_DATA_LEN 7
#define SA_POLICY 8
#define SA_DESC 9
#define SA_ID 10
#define SA_TIMEOUT 11
#define SA_GC_INTERVAL 12
#define SA_USERDATA 13
#define SA_PAD 14
#define SA_OBJ_TYPE 15
#define SA_HANDLE 16
#define SA_MAX 20
#define LA_TABLE 1
#define LA_SET 2
#define LA_ELEMENTS 3
#define LA_SET_ID 4
#define LA_MAX 4
#define XA_KEY 1
#define XA_FLAGS 3
#define XA_USERDATA 6
#define XA_MAX 11

static struct set *set_find(struct table *t, const struct nla *name, const struct nla *id)
{
    if (id) {
        uint32_t i;
        if (be32(id, &i) == 0 && i)
            for (struct set *s = t->sets; s; s = s->next)
                if (s->id == i)
                    return s;
    }
    char n[NAME_MAX_];
    if (name && str(name, n) == 0)
        for (struct set *s = t->sets; s; s = s->next)
            if (strcmp(s->name, n) == 0)
                return s;
    return 0;
}

static int set_used(struct set *s)
{
    for (struct chain *c = s->table->chains; c; c = c->next)
        for (struct rule *r = c->rules; r; r = r->next)
            for (int i = 0; i < r->nexpr; i++)
                if (r->e[i].kind == E_LOOKUP && r->e[i].set == s)
                    return 1;
    return 0;
}

static int new_set(struct batch *b, const struct nla **tb)
{
    struct table *t;
    int err = find_table(b, tb[SA_TABLE], &t);
    if (err < 0)
        return err;
    if (tb[SA_DATA_TYPE] || tb[SA_DATA_LEN] || tb[SA_TIMEOUT] || tb[SA_GC_INTERVAL] || tb[SA_OBJ_TYPE] ||
        tb[17] || tb[18] || tb[19] || tb[20])
        return -EOPNOTSUPP;             /* (maps, timeouts, objects, expressions) */
    char name[NAME_MAX_];
    uint32_t flags = 0, ktype = 0, klen;
    if (str(tb[SA_NAME], name) < 0 || be32(tb[SA_KEY_LEN], &klen) < 0)
        return -EINVAL;
    if (tb[SA_FLAGS] && be32(tb[SA_FLAGS], &flags) < 0)
        return -EINVAL;
    if (tb[SA_KEY_TYPE] && be32(tb[SA_KEY_TYPE], &ktype) < 0)
        return -EINVAL;
    if (flags & ~(SET_ANONYMOUS | SET_CONSTANT | SET_INTERVAL | SET_CONCAT))
        return -EOPNOTSUPP;
    if ((flags & SET_INTERVAL) && (flags & SET_CONCAT))
        return -EOPNOTSUPP;             /* (ranges of concatenations: a key's end) */
    if (klen == 0)
        return -EINVAL;
    if (klen > 16)
        return -EOPNOTSUPP;             /* (longer keys: not yet) */
    if (tb[SA_DESC]) {
        const struct nla *db[3];
        if ((err = nested(tb[SA_DESC], db, 2)) < 0)
            return err;                 /* (a size hint and a concatenation's parts: taken as hints) */
    }
    struct set *s;
    for (s = t->sets; s; s = s->next)
        if (strcmp(s->name, name) == 0)
            break;
    if (s) {
        if (b->flags & NLM_F_EXCL)
            return -EEXIST;
        if (s->flags != flags || s->klen != klen)
            return -EEXIST;             /* (as Linux: another kind of set by that name) */
        return 0;
    }
    /* "%d" in the name: the first number free (anonymous sets: __set%d) */
    char *pct = 0;
    for (char *c = name; c[0] && c[1]; c++)
        if (c[0] == '%' && c[1] == 'd')
            pct = c;
    if (pct) {
        char head[NAME_MAX_], tail[NAME_MAX_];
        size_t h = (size_t)(pct - name);
        memcpy(head, name, h);
        head[h] = 0;
        size_t tl = strlen(pct + 2);
        memcpy(tail, pct + 2, tl + 1);
        int found = 0;
        for (int k = 0; k < 100000 && !found; k++) {
            char cand[NAME_MAX_];
            if (ksnprintf(cand, sizeof cand, "%s%d%s", head, k, tail) >= (int)sizeof cand)
                return -EINVAL;
            struct set *x;
            for (x = t->sets; x; x = x->next)
                if (strcmp(x->name, cand) == 0)
                    break;
            if (!x) {
                memcpy(name, cand, sizeof cand);
                found = 1;
            }
        }
        if (!found)
            return -ENFILE;
    }
    if (!(s = kmalloc(sizeof *s)))
        return -ENOMEM;
    memset(s, 0, sizeof *s);
    if ((err = udata(tb[SA_USERDATA], &s->udata, &s->udlen)) < 0) {
        kfree(s);
        return err;
    }
    s->table = t;
    s->handle = nn()->next_handle++;
    s->flags = flags;
    s->ktype = ktype;
    s->klen = klen;
    s->fresh = 1;
    if (tb[SA_ID])
        be32(tb[SA_ID], &s->id);
    memcpy(s->name, name, sizeof s->name);
    struct set **sp = &t->sets;
    while (*sp)
        sp = &(*sp)->next;
    *sp = s;
    b->last = s->handle;
    return 0;
}

static int del_set(struct batch *b, const struct nla **tb, int destroy)
{
    struct table *t;
    int err = find_table(b, tb[SA_TABLE], &t);
    if (err < 0)
        return destroy && err == -ENOENT ? 0 : err;
    struct set *s = 0;
    if (tb[SA_HANDLE]) {
        uint64_t h;
        if (be64(tb[SA_HANDLE], &h) < 0)
            return -EINVAL;
        s = set_by_handle(t, h);
    } else {
        s = set_find(t, tb[SA_NAME], 0);
    }
    if (!s)
        return destroy ? 0 : -ENOENT;
    if (set_used(s))
        return -EBUSY;                  /* a rule looks in it */
    for (struct set **sp = &t->sets; *sp; sp = &(*sp)->next)
        if (*sp == s) {
            *sp = s->next;
            break;
        }
    set_free(s);
    return 0;
}

/* each element of a NEWSETELEM or DELSETELEM, added or taken out */
static int set_elems(struct batch *b, const struct nla **tb, int add, int destroy)
{
    struct table *t;
    int err = find_table(b, tb[LA_TABLE], &t);
    if (err < 0)
        return destroy && err == -ENOENT ? 0 : err;
    struct set *s = set_find(t, tb[LA_SET], tb[LA_SET_ID]);
    if (!s)
        return destroy ? 0 : -ENOENT;
    if ((s->flags & SET_CONSTANT) && !s->fresh)
        return -EBUSY;                  /* (a constant set: its elements came with it) */
    if (!tb[LA_ELEMENTS]) {
        if (add)
            return 0;
        for (int i = 0; i < s->n; i++)  /* (no list: flush the set) */
            kfree(s->e[i].udata);
        s->n = 0;
        return 0;
    }
    const uint8_t *p = nla_data(tb[LA_ELEMENTS]);
    uint32_t left = nla_len(tb[LA_ELEMENTS]);
    while (left >= 4) {
        const struct nla *el = (const struct nla *)p;
        if (el->len < 4 || el->len > left)
            return -EINVAL;             /* (any type: libnftnl numbers them 1, 2, ...; Linux does not look) */
        const struct nla *xb[XA_MAX + 1];
        if ((err = nested(el, xb, XA_MAX)) < 0)
            return err;
        for (int k = 2; k <= XA_MAX; k++)
            if (xb[k] && k != XA_FLAGS && k != XA_USERDATA && k != 8)
                return -EOPNOTSUPP;     /* (data, timeouts, expressions, a key's end) */
        struct elem x;
        memset(&x, 0, sizeof x);
        uint32_t klen;
        if (data_value(xb[XA_KEY], x.key, &klen) < 0 || klen != s->klen)
            return -EINVAL;
        if (xb[XA_FLAGS] && be32(xb[XA_FLAGS], &x.flags) < 0)
            return -EINVAL;
        if (x.flags & ~(uint32_t)ELEM_INTERVAL_END)
            return -EOPNOTSUPP;
        if ((x.flags & ELEM_INTERVAL_END) && !(s->flags & SET_INTERVAL))
            return -EINVAL;
        int i = floor_of(s, x.key);
        int there = i >= 0 && memcmp(s->e[i].key, x.key, s->klen) == 0;
        if (add) {
            if (there) {
                if (b->flags & NLM_F_EXCL)
                    return -EEXIST;
                s->e[i].flags = x.flags;
            } else {
                if (s->n >= ELEMS_MAX)
                    return -ENFILE;
                if (s->n == s->cap) {
                    int nc = s->cap ? s->cap * 2 : 16;
                    struct elem *ne = kmalloc((size_t)nc * sizeof *ne);
                    if (!ne)
                        return -ENOMEM;
                    if (s->n)
                        memcpy(ne, s->e, (size_t)s->n * sizeof *ne);
                    kfree(s->e);
                    s->e = ne;
                    s->cap = nc;
                }
                if ((err = udata(xb[XA_USERDATA], &x.udata, &x.udlen)) < 0)
                    return err;
                int at = i + 1;
                memmove(&s->e[at + 1], &s->e[at], (size_t)(s->n - at) * sizeof *s->e);
                s->e[at] = x;
                s->n++;
            }
        } else {
            if (!there) {
                if (!destroy)
                    return -ENOENT;
            } else {
                kfree(s->e[i].udata);
                memmove(&s->e[i], &s->e[i + 1], (size_t)(s->n - i - 1) * sizeof *s->e);
                s->n--;
            }
        }
        uint32_t step = NLA_ALIGN(el->len);
        if (step >= left)
            break;
        p += step;
        left -= step;
    }
    return 0;
}

/* at a commit: anonymous sets no rule looks in go (as Linux's, bound to their rule) */
static void sets_gc(struct table *all)
{
    for (struct table *t = all; t; t = t->next)
        for (struct set **sp = &t->sets; *sp;) {
            struct set *s = *sp;
            if ((s->flags & SET_ANONYMOUS) && !set_used(s)) {
                *sp = s->next;
                set_free(s);
            } else {
                sp = &s->next;
            }
        }
}

/* ---- the messages ---- */

static const struct nla **attrs(const struct nlh *h, const struct nla **tb, int max, int *err)
{
    *err = parse((const uint8_t *)(h + 1) + 4, h->len - (uint32_t)sizeof *h - 4, tb, max);
    return tb;
}

/* one message of a batch, on the copy: 0 or an errno */
static int apply(struct batch *b, const struct nlh *h)
{
    if (h->type >> 8 != SUBSYS)
        return -EINVAL;
    if (h->len < sizeof *h + 4)
        return -EINVAL;
    b->family = *(const uint8_t *)(h + 1);
    b->flags = h->flags;
    b->last = 0;
    if ((h->type & 0xFF) != M_NEWRULE)
        b->nrules = -1, b->tail_of = 0;
    const struct nla *tb[24];
    int err;
    switch (h->type & 0xFF) {
    case M_NEWTABLE:
        attrs(h, tb, TA_MAX, &err);
        if (!err && tb[TA_OWNER])
            err = -EOPNOTSUPP;
        return err ? err : new_table(b, tb);
    case M_DELTABLE: case M_DESTROYTABLE:
        attrs(h, tb, TA_MAX, &err);
        return err ? err : del_table(b, tb, (h->type & 0xFF) == M_DESTROYTABLE);
    case M_NEWCHAIN:
        attrs(h, tb, CA_MAX, &err);
        return err ? err : new_chain(b, tb);
    case M_DELCHAIN: case M_DESTROYCHAIN:
        attrs(h, tb, CA_MAX, &err);
        return err ? err : del_chain(b, tb, (h->type & 0xFF) == M_DESTROYCHAIN);
    case M_NEWRULE:
        attrs(h, tb, RA_MAX, &err);
        return err ? err : new_rule(b, tb);
    case M_DELRULE: case M_DESTROYRULE:
        attrs(h, tb, RA_MAX, &err);
        return err ? err : del_rule(b, tb, (h->type & 0xFF) == M_DESTROYRULE);
    case M_NEWSET:
        attrs(h, tb, SA_MAX, &err);
        return err ? err : new_set(b, tb);
    case M_DELSET: case M_DESTROYSET:
        attrs(h, tb, SA_MAX, &err);
        return err ? err : del_set(b, tb, (h->type & 0xFF) == M_DESTROYSET);
    case M_NEWSETELEM:
        attrs(h, tb, LA_MAX, &err);
        return err ? err : set_elems(b, tb, 1, 0);
    case M_DELSETELEM: case M_DESTROYSETELEM:
        attrs(h, tb, LA_MAX, &err);
        return err ? err : set_elems(b, tb, 0, (h->type & 0xFF) == M_DESTROYSETELEM);
    case M_DESTROYOBJ: case M_DESTROYFLOWTABLE:
        return 0;                       /* none there: nothing to do */
    case M_DELOBJ: case M_DELFLOWTABLE:
        return -ENOENT;
    default:                            /* sets, objects, flowtables: not yet */
        return -EOPNOTSUPP;
    }
}

static void gen_msg(struct out *o, const struct nlh *h)
{
    static struct msg m;
    m_begin(&m, SUBSYS << 8 | M_NEWGEN, 0, h->seq, o->s->lip, 0);
    put32(&m, GA_ID, nn()->genid);
    put32(&m, GA_PROC_PID, (uint32_t)current->pid);
    putstr(&m, GA_PROC_NAME, current->name);
    m_end(&m);
    emit(o, &m);
}

/* a request outside a batch: the generation, a dump, or one object */
static void get(struct out *o, const struct nlh *h)
{
    static struct msg m;
    int family = h->len >= sizeof *h + 4 ? *(const uint8_t *)(h + 1) : 0;
    int dump = (h->flags & NLM_F_DUMP) == NLM_F_DUMP;
    const struct nla *tb[24];
    int err = 0;
    char tn[NAME_MAX_], cn[NAME_MAX_];
    uint32_t pid = o->s->lip;
    if (h->len < sizeof *h + 4) {
        ack(o, h, -EINVAL);
        return;
    }
    switch (h->type & 0xFF) {
    case M_GETGEN:
        gen_msg(o, h);
        goto told;
    case M_GETTABLE:
        attrs(h, tb, TA_MAX, &err);
        if (err)
            break;
        if (dump) {
            for (struct table *t = nn()->tables; t; t = t->next)
                if (!family || t->family == family) {
                    table_msg(&m, t, NLM_F_MULTI, h->seq, pid);
                    emit(o, &m);
                }
            done(o, h);
            return;
        }
        if (str(tb[TA_NAME], tn) < 0) {
            err = -EINVAL;
            break;
        }
        for (struct table *t = nn()->tables; t; t = t->next)
            if (t->family == family && strcmp(t->name, tn) == 0) {
                table_msg(&m, t, 0, h->seq, pid);
                emit(o, &m);
                goto told;
            }
        err = -ENOENT;
        break;
    case M_GETCHAIN:
        attrs(h, tb, CA_MAX, &err);
        if (err)
            break;
        if (tb[CA_TABLE] && str(tb[CA_TABLE], tn) < 0) {
            err = -EINVAL;
            break;
        }
        if (!dump && (!tb[CA_TABLE] || str(tb[CA_NAME], cn) < 0)) {
            err = -EINVAL;
            break;
        }
        for (struct table *t = nn()->tables; t; t = t->next) {
            if ((family && t->family != family) || (tb[CA_TABLE] && strcmp(t->name, tn)))
                continue;
            for (struct chain *c = t->chains; c; c = c->next) {
                if (!dump && strcmp(c->name, cn))
                    continue;
                chain_msg(&m, c, dump ? NLM_F_MULTI : 0, h->seq, pid);
                emit(o, &m);
                if (!dump)
                    goto told;
            }
        }
        if (dump) {
            done(o, h);
            return;
        }
        err = -ENOENT;
        break;
    case M_GETRULE: {
        attrs(h, tb, RA_MAX, &err);
        if (err)
            break;
        if ((tb[RA_TABLE] && str(tb[RA_TABLE], tn) < 0) || (tb[RA_CHAIN] && str(tb[RA_CHAIN], cn) < 0)) {
            err = -EINVAL;
            break;
        }
        uint64_t hd = 0;
        if (!dump && (!tb[RA_TABLE] || !tb[RA_CHAIN] || be64(tb[RA_HANDLE], &hd) < 0)) {
            err = -EINVAL;
            break;
        }
        for (struct table *t = nn()->tables; t; t = t->next) {
            if ((family && t->family != family) || (tb[RA_TABLE] && strcmp(t->name, tn)))
                continue;
            for (struct chain *c = t->chains; c; c = c->next) {
                if (tb[RA_CHAIN] && strcmp(c->name, cn))
                    continue;
                for (struct rule *r = c->rules; r; r = r->next) {
                    if (!dump && r->handle != hd)
                        continue;
                    rule_msg(&m, c, r, dump ? NLM_F_MULTI : 0, h->seq, pid);
                    emit(o, &m);
                    if (!dump)
                        goto told;
                }
            }
        }
        if (dump) {
            done(o, h);
            return;
        }
        err = -ENOENT;
        break;
    }
    case M_GETSET: {
        attrs(h, tb, SA_MAX, &err);
        if (err)
            break;
        if ((tb[SA_TABLE] && str(tb[SA_TABLE], tn) < 0) || (!dump && str(tb[SA_NAME], cn) < 0)) {
            err = -EINVAL;
            break;
        }
        for (struct table *t = nn()->tables; t; t = t->next) {
            if ((family && t->family != family) || (tb[SA_TABLE] && strcmp(t->name, tn)))
                continue;
            for (struct set *s = t->sets; s; s = s->next) {
                if (!dump && strcmp(s->name, cn))
                    continue;
                set_msg(&m, s, dump ? NLM_F_MULTI : 0, h->seq, pid);
                emit(o, &m);
                if (!dump)
                    goto told;
            }
        }
        if (dump) {
            done(o, h);
            return;
        }
        err = -ENOENT;
        break;
    }
    case M_GETSETELEM: {
        attrs(h, tb, LA_MAX, &err);
        if (err)
            break;
        if (str(tb[LA_TABLE], tn) < 0 || str(tb[LA_SET], cn) < 0 || !dump) {
            err = -EINVAL;              /* (a dump of one set's elements: what nft asks) */
            break;
        }
        for (struct table *t = nn()->tables; t; t = t->next)
            if (t->family == family && strcmp(t->name, tn) == 0)
                for (struct set *s = t->sets; s; s = s->next)
                    if (strcmp(s->name, cn) == 0) {
                        elems_msgs(o, s, h->seq, pid);
                        done(o, h);
                        return;
                    }
        err = -ENOENT;
        break;
    }
    case M_GETOBJ: case M_GETFLOWTABLE:
        if (dump) {
            done(o, h);                 /* none */
            return;
        }
        err = -ENOENT;
        break;
    default:                            /* (resets; NEW and DEL outside a batch) */
        err = (h->type & 0xFF) == M_GETRULE_RESET || (h->type & 0xFF) == M_GETOBJ_RESET ? -EOPNOTSUPP : -EINVAL;
        break;
    }
    ack(o, h, err);                     /* (an error, always) */
    return;
told:                                   /* one object told: an ack after it, if asked (nft reads to it) */
    if (h->flags & NLM_F_ACK)
        ack(o, h, 0);
}

/* a batch, BATCH_BEGIN .. BATCH_END; returns where it ended */
static uint64_t run_batch(struct out *o, const char *buf, uint64_t off, uint64_t n)
{
    const struct nlh *begin = (const struct nlh *)(buf + off);
    uint64_t at = off + NLA_ALIGN(begin->len);
    uint16_t res = begin->len >= sizeof *begin + 4 ?
                   (uint16_t)(((const uint8_t *)(begin + 1))[2] << 8 | ((const uint8_t *)(begin + 1))[3]) : 0;
    if (res != SUBSYS) {
        ack(o, begin, -EINVAL);
        return n;                       /* (as Linux: the rest is not looked at) */
    }
    const struct nla *gb[2];
    if (parse((const uint8_t *)(begin + 1) + 4, begin->len - (uint32_t)sizeof *begin - 4, gb, 1) == 0 && gb[BATCH_GENID]) {
        uint32_t g;
        if (be32(gb[BATCH_GENID], &g) == 0 && g != nn()->genid) {
            ack(o, begin, -85);         /* ERESTART: the ruleset changed under it; nft tries again */
            return n;
        }
    }
    int err = 0;
    struct batch b;
    memset(&b, 0, sizeof b);
    b.nrules = -1;
    b.t = copy_all(nn()->tables, &err);
    if (err) {
        ack(o, begin, err);
        return n;
    }
    /* a place for each message's result (more than 1024 asking for an ACK were refused, and not told) */
    uint64_t most = 1;
    for (uint64_t k = at; k + sizeof(struct nlh) <= n; most++) {
        const struct nlh *h = (const struct nlh *)(buf + k);
        if (h->len < sizeof *h || k + h->len > n || h->type == BATCH_END)
            break;
        k += NLA_ALIGN(h->len);
    }
    struct { const struct nlh *h; int err; uint64_t made; } *res_ = kmalloc(most * sizeof *res_);
    if (!res_) {
        all_free(b.t);
        ack(o, begin, -ENOMEM);
        return n;
    }
    int nres = 0, failed = 0, ended = 0;
    const struct nlh *last = 0;
    while (at + sizeof(struct nlh) <= n) {
        const struct nlh *h = (const struct nlh *)(buf + at);
        if (h->len < sizeof *h || at + h->len > n)
            break;
        at += NLA_ALIGN(h->len);
        if (h->type == BATCH_END) {
            ended = 1;
            break;
        }
        if (!(h->flags & NLM_F_REQUEST) || h->type == NLMSG_NOOP)
            continue;
        int r = apply(&b, h);
        if (r)
            failed = 1;
        last = h;
        if (r || (h->flags & (NLM_F_ACK | NLM_F_ECHO))) {
            res_[nres].h = h;
            res_[nres].err = r;
            res_[nres].made = r ? 0 : b.last;
            nres++;
        }
    }
    if (!ended)
        failed = 1;
    int nerr;
    if (!failed && last && (nerr = nat_check(b.t)) < 0) {
        failed = 1;                     /* (a nat expression where it cannot run: the last message is told) */
        int i = 0;
        while (i < nres && res_[i].h != last)
            i++;
        if (i == nres)
            res_[nres++].h = last;
        if (i < nres)
            res_[i].err = nerr;
    }
    if (!failed) {
        struct table *old = nn()->tables;
        nn()->tables = b.t;
        nn()->genid++;
        resolve(nn()->tables);
        sets_gc(nn()->tables);
        rehook();
        all_free(old);
        /* the echoes: what was made, as it now is */
        static struct msg m;
        for (int i = 0; i < nres; i++) {
            const struct nlh *h = res_[i].h;
            if (!(h->flags & NLM_F_ECHO) || (h->type & 0xFF) != M_NEWRULE || !res_[i].made)
                continue;
            for (struct table *t = nn()->tables; t; t = t->next)
                for (struct chain *c = t->chains; c; c = c->next)
                    for (struct rule *r = c->rules; r; r = r->next)
                        if (r->handle == res_[i].made) {
                            rule_msg(&m, c, r, 0, h->seq, o->s->lip);
                            emit(o, &m);
                        }
        }
    } else {
        all_free(b.t);
        if (!ended && !nres)
            ack(o, begin, -EINVAL);
    }
    for (int i = 0; i < nres; i++)
        if (res_[i].err || (res_[i].h->flags & NLM_F_ACK))
            ack(o, res_[i].h, res_[i].err);
    kfree(res_);
    return at;
}

long nft_send(struct socket *s, const char *buf, uint64_t n)
{
    if (nn() == &none) {                /* (its first use here) */
        struct nft_net *x = kzalloc(sizeof *x);
        if (!x)
            return -ENOMEM;
        x->genid = 1;
        x->next_handle = 1;
        net_nif()->nft = x;
    }
    static struct out o;
    o.s = s;
    o.len = 0;
    uint64_t off = 0;
    while (off + sizeof(struct nlh) <= n) {
        const struct nlh *h = (const struct nlh *)(buf + off);
        if (h->len < sizeof *h || off + h->len > n)
            break;
        if (!(h->flags & NLM_F_REQUEST) || h->type == NLMSG_NOOP) {
            off += NLA_ALIGN(h->len);
            continue;
        }
        if (!capable(CAP_NET_ADMIN)) {  /* (as Linux: every nfnetlink message) */
            ack(&o, h, -EPERM);
            off += NLA_ALIGN(h->len);
            continue;
        }
        if (h->type == BATCH_BEGIN) {
            off = run_batch(&o, buf, off, n);
            continue;
        }
        if (h->type == BATCH_END) {
            ack(&o, h, -EINVAL);        /* (an end without a begin) */
        } else if (h->type >> 8 == 11) {   /* NFNL_SUBSYS_NFT_COMPAT */
            compat_get(&o, h);
        } else if (h->type >> 8 != SUBSYS) {
            ack(&o, h, -EINVAL);
        } else {
            get(&o, h);
        }
        off += NLA_ALIGN(h->len);
    }
    flush(&o);
    return (long)n;
}
