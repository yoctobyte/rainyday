/* Rainyday: the AML interpreter (see aml.h). Code runs straight from the
   table: a term is decoded and done in one pass, so a branch not taken is
   stepped over by its package length and never decoded. Names resolve as
   the code reaches them, which is how the firmware expects its tables to
   be read (ACPI 6.5 §5.3 and §19; the encoding: §20).

   Objects are reference counted. An operand is the object itself (shared,
   never changed by the operator); a store makes a copy, except that a
   buffer field or Index() reaches into the very buffer or package it was
   made over, as the specification requires. */
#include "aml.h"
#include "aml_os.h"
#include "../lib/string.h"

struct aml_stats aml_stats;
aml_node *aml_root;
int aml_int64 = 1;

static aml_space_fn space_fn[16];
static void *space_ctx[16];
static aml_notify_fn notify_fn;

#define ONES (aml_int64 ? ~0ULL : 0xFFFFFFFFULL)
#define MAX_DEPTH 48                    /* methods within methods */
#define MAX_LOOP_100NS (5ULL * 10000000)        /* a While running this long is stopped */
#define MAX_EVAL_100NS (30ULL * 10000000)       /* and an evaluation from outside, all of it
                                                   (ACPICA's loop timeout): methods that recurse,
                                                   each with its own While, held the big lock
                                                   for depth x 5 s (0067) */

/* ================================================================ objects */

aml_obj *aml_new(int type)
{
    aml_obj *o = aml_os_alloc(sizeof *o);
    if (!o)
        return 0;
    o->refs = 1;
    o->type = (uint8_t)type;
    aml_stats.live_objs++;
    return o;
}

aml_obj *aml_int(uint64_t v)
{
    aml_obj *o = aml_new(AML_INTEGER);
    if (o)
        o->integer = v;
    return o;
}

aml_obj *aml_string(const char *s, uint32_t len)
{
    aml_obj *o = aml_new(AML_STRING);
    if (!o)
        return 0;
    o->str.data = aml_os_alloc(len + 1);
    if (!o->str.data) {
        aml_put(o);
        return 0;
    }
    if (s)
        memcpy(o->str.data, s, len);
    o->str.len = len;
    return o;
}

aml_obj *aml_buffer(const void *data, uint32_t len)
{
    aml_obj *o = aml_new(AML_BUFFER);
    if (!o)
        return 0;
    o->buf.data = aml_os_alloc(len ? len : 1);
    if (!o->buf.data) {
        aml_put(o);
        return 0;
    }
    if (data)
        memcpy(o->buf.data, data, len);
    o->buf.len = len;
    return o;
}

aml_obj *aml_package(uint32_t n)
{
    aml_obj *o = aml_new(AML_PACKAGE);
    if (!o)
        return 0;
    o->pkg.elem = aml_os_alloc((n ? n : 1) * sizeof(aml_obj *));
    if (!o->pkg.elem) {
        aml_put(o);
        return 0;
    }
    o->pkg.n = n;
    return o;
}

aml_obj *aml_get(aml_obj *o)
{
    if (o)
        o->refs++;
    return o;
}

/* a node or a method's frame may outlive its scope while a reference to it
   does (RefOf a method's Name or Local, returned or stored away): emptied
   then, freed at the last reference, never dangling (0032) */
static void node_hold(aml_node *n)
{
    if (n)
        n->refs++;
}

static void node_drop(aml_node *n)
{
    if (n && !--n->refs && n->dead) {
        aml_obj *o = n->obj;
        n->obj = 0;
        aml_os_free(n);
        aml_put(o);
    }
}

static void frame_drop(void *fp);

void aml_put(aml_obj *o)
{
    if (!o || --o->refs)
        return;
    switch (o->type) {
    case AML_STRING:
        aml_os_free(o->str.data);
        break;
    case AML_BUFFER:
        aml_os_free(o->buf.data);
        break;
    case AML_PACKAGE:
        for (uint32_t i = 0; i < o->pkg.n; i++)
            aml_put(o->pkg.elem[i]);
        aml_os_free(o->pkg.elem);
        break;
    case AML_BUFFER_FIELD:
        aml_put(o->bfield.buf);
        break;
    case AML_REFERENCE:
        aml_put(o->ref.obj);
        if (o->ref.kind == AML_REF_NODE)
            node_drop(o->ref.node);
        else if (o->ref.kind == AML_REF_SLOT)
            frame_drop(o->ref.frame);
        break;
    case AML_NAMEREF:
        aml_os_free(o->nameref.path);
        node_drop(o->nameref.scope);
        break;
    }
    aml_stats.live_objs--;
    aml_os_free(o);
}

const char *aml_type_name(int t)
{
    static const char *const names[] = {
        "Uninitialized", "Integer", "String", "Buffer", "Package", "FieldUnit",
        "Device", "Event", "Method", "Mutex", "OpRegion", "PowerResource",
        "Processor", "ThermalZone", "BufferField", "DDBHandle", "Debug",
    };
    if (t >= 0 && t <= AML_DEBUG)
        return names[t];
    return t == AML_REFERENCE ? "Reference" : t == AML_NAMEREF ? "Name" : "?";
}

/* a copy that a store may keep (data copied; a package's elements too) */
static aml_obj *copy_obj(aml_obj *o)
{
    if (!o)
        return 0;
    switch (o->type) {
    case AML_INTEGER:
        return aml_int(o->integer);
    case AML_STRING:
        return aml_string(o->str.data, o->str.len);
    case AML_BUFFER:
        return aml_buffer(o->buf.data, o->buf.len);
    case AML_PACKAGE: {
        aml_obj *p = aml_package(o->pkg.n);
        if (!p)
            return 0;
        for (uint32_t i = 0; i < o->pkg.n; i++)
            if (o->pkg.elem[i] && !(p->pkg.elem[i] = copy_obj(o->pkg.elem[i]))) {
                aml_put(p);
                return 0;
            }
        return p;
    }
    default:
        return aml_get(o);              /* references, ...: the same */
    }
}

/* ============================================================== namespace */

static uint32_t seg_of(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static aml_node *new_node(aml_node *parent, uint32_t name)
{
    aml_node *n = aml_os_alloc(sizeof *n);
    if (!n)
        return 0;
    n->name = name;
    n->parent = parent;
    if (parent) {                       /* at the end: the order the table gave */
        aml_node **pp = &parent->child;
        while (*pp)
            pp = &(*pp)->next;
        *pp = n;
    }
    aml_stats.nodes++;
    return n;
}

static aml_node *child_of(aml_node *parent, uint32_t name)
{
    for (aml_node *c = parent ? parent->child : 0; c; c = c->next)
        if (c->name == name)
            return c;
    return 0;
}

aml_node *aml_resolve(aml_node *n)
{
    for (int i = 0; n && n->alias && i < 16; i++)
        n = n->alias;
    return n;
}

static void free_node(aml_node *n)
{
    while (n->child)
        free_node(n->child);
    if (n->parent) {
        aml_node **pp = &n->parent->child;
        while (*pp && *pp != n)
            pp = &(*pp)->next;
        if (*pp)
            *pp = n->next;
    }
    aml_stats.nodes--;
    if (n->refs) {                      /* still referenced: empty, out of the namespace */
        n->parent = n->next = 0;
        n->alias = 0;
        n->dead = 1;
        aml_obj *o = n->obj;
        n->obj = 0;
        aml_put(o);
        return;
    }
    aml_put(n->obj);
    aml_os_free(n);
}

/* a NameString as it sits in the code */
struct name {
    uint8_t abs, up, n;                 /* \, ^ count, segments */
    const uint8_t *segs;
};

/* a name's node: the search rules (§5.3) apply to one plain segment */
static aml_node *lookup(aml_node *scope, const struct name *nm)
{
    aml_node *s = nm->abs ? aml_root : aml_resolve(scope);
    for (int i = 0; i < nm->up && s; i++)
        s = s->parent;
    if (!s)
        return 0;
    if (nm->n == 0)
        return s;
    if (nm->n == 1 && !nm->abs && !nm->up) {
        uint32_t name = seg_of(nm->segs);
        for (; s; s = s->parent) {
            aml_node *c = child_of(aml_resolve(s), name);
            if (c)
                return c;
        }
        return 0;
    }
    for (int i = 0; i < nm->n && s; i++)
        s = child_of(aml_resolve(s), seg_of(nm->segs + 4 * i));
    return s;
}

static void name_text(const struct name *nm, char *buf, size_t len)
{
    size_t k = 0;
    if (nm->abs && k + 1 < len)
        buf[k++] = '\\';
    for (int i = 0; i < nm->up && k + 1 < len; i++)
        buf[k++] = '^';
    for (int i = 0; i < nm->n; i++) {
        if (i && k + 1 < len)
            buf[k++] = '.';
        for (int j = 0; j < 4 && k + 1 < len; j++)
            buf[k++] = (char)nm->segs[4 * i + j];
    }
    buf[len ? (k < len ? k : len - 1) : 0] = 0;
}

void aml_path(aml_node *n, char *buf, size_t len)
{
    aml_node *chain[64];
    int d = 0;
    for (; n && n != aml_root && d < 64; n = n->parent)
        chain[d++] = n;
    size_t k = 0;
    if (len)
        buf[k++] = '\\';
    for (int i = d - 1; i >= 0; i--) {
        for (int j = 0; j < 4 && k + 1 < len; j++)
            buf[k++] = (char)(chain[i]->name >> (8 * j));
        if (i && k + 1 < len)
            buf[k++] = '.';
    }
    if (len)
        buf[k < len ? k : len - 1] = 0;
}

/* a path given as text ("\\_SB.PCI0", "_HID", "^^FOO.BAR") */
aml_node *aml_find(aml_node *scope, const char *path)
{
    uint8_t segs[4 * 16];
    struct name nm = { 0, 0, 0, segs };
    if (*path == '\\') {
        nm.abs = 1;
        path++;
    }
    while (*path == '^') {
        nm.up++;
        path++;
    }
    while (*path && nm.n < 16) {
        int j = 0;
        for (; j < 4 && *path && *path != '.'; j++)
            segs[4 * nm.n + j] = (uint8_t)*path++;
        for (; j < 4; j++)
            segs[4 * nm.n + j] = '_';
        nm.n++;
        if (*path == '.')
            path++;
    }
    return lookup(scope ? scope : aml_root, &nm);
}

static int walk(aml_node *n, int (*fn)(aml_node *, void *), void *arg)
{
    for (aml_node *c = n->child; c; c = c->next) {
        int r = fn(c, arg);
        if (r)
            return r;
        if ((r = walk(c, fn, arg)))
            return r;
    }
    return 0;
}

int aml_walk(aml_node *scope, int (*fn)(aml_node *n, void *arg), void *arg)
{
    return walk(scope ? scope : aml_root, fn, arg);
}

/* =========================================================== the machine */

struct frame {
    aml_obj *local[8], *arg[7];
    aml_node **temps;                   /* nodes this method made */
    uint32_t ntemps, cap;
    uint32_t refs;                      /* references to its locals and args: kept while any (0032) */
    int done;                           /* the method has returned */
};

enum { ST_OK, ST_RETURN, ST_BREAK, ST_CONTINUE, ST_ERROR };

struct ctx {
    const uint8_t *p, *end;             /* the code; end: of the method or table */
    const uint8_t *base;                /* (for messages: offsets from here) */
    aml_node *scope;
    struct frame *f;                    /* 0: a table's code */
    int status;
    aml_obj *ret;
    int depth;
};

static int depth_now;

static void *fail(struct ctx *c, const char *what)
{
    if (c->status != ST_ERROR) {
        char path[80];
        aml_path(c->scope, path, sizeof path);
        aml_os_log("aml: %s (in %s, at +%#lx)\n", what, path,
                   (unsigned long)(c->p - c->base));
        aml_stats.errors++;
    }
    c->status = ST_ERROR;
    return 0;
}

static int more(struct ctx *c, size_t n)
{
    return c->p + n <= c->end;
}

static uint8_t next(struct ctx *c)
{
    if (c->p >= c->end) {
        fail(c, "code ends early");
        return 0;
    }
    return *c->p++;
}

/* PkgLength (§20.2.4): the end of the package it starts */
static const uint8_t *pkg_end(struct ctx *c)
{
    const uint8_t *start = c->p;
    uint8_t lead = next(c);
    int k = lead >> 6;
    uint32_t len = k ? lead & 0x0F : lead & 0x3F;
    for (int i = 0; i < k; i++)
        len |= (uint32_t)next(c) << (4 + 8 * i);
    if (c->status == ST_ERROR)
        return 0;
    if (start + len > c->end || len < (uint32_t)(c->p - start)) {
        fail(c, "a package runs past its end");
        return 0;
    }
    return start + len;
}

static int lead_char(uint8_t b)
{
    return (b >= 'A' && b <= 'Z') || b == '_';
}

static int is_name_start(uint8_t b)
{
    return lead_char(b) || b == '\\' || b == '^' || b == 0x2E || b == 0x2F;
}

static int parse_name(struct ctx *c, struct name *nm)
{
    nm->abs = nm->up = nm->n = 0;
    if (more(c, 1) && *c->p == '\\') {
        nm->abs = 1;
        c->p++;
    } else
        while (more(c, 1) && *c->p == '^') {
            nm->up++;
            c->p++;
        }
    uint8_t b = next(c);
    if (b == 0x00)
        nm->n = 0;
    else if (b == 0x2E)
        nm->n = 2;
    else if (b == 0x2F)
        nm->n = next(c);
    else {
        nm->n = 1;
        c->p--;
    }
    nm->segs = c->p;
    if (c->status == ST_ERROR || !more(c, 4u * nm->n)) {
        fail(c, "a name runs past the code");
        return -1;
    }
    c->p += 4u * nm->n;
    return 0;
}

static void note_temp(struct ctx *c, aml_node *n)
{
    struct frame *f = c->f;
    if (!f)
        return;
    if (f->ntemps == f->cap) {
        uint32_t cap = f->cap ? 2 * f->cap : 8;
        aml_node **t = aml_os_alloc(cap * sizeof *t);
        if (!t)
            return;                     /* (it stays: a small leak, not a fault) */
        if (f->temps)
            memcpy(t, f->temps, f->ntemps * sizeof *t);
        aml_os_free(f->temps);
        f->temps = t;
        f->cap = cap;
    }
    n->temp = 1;
    f->temps[f->ntemps++] = n;
}

/* a new named object: every segment but the last must be there */
static aml_node *create(struct ctx *c, const struct name *nm, aml_obj *obj)
{
    if (nm->n == 0) {
        aml_put(obj);
        return fail(c, "a new object without a name");
    }
    struct name parent = *nm;
    parent.n = (uint8_t)(nm->n - 1);
    aml_node *s;
    if (parent.n == 0 && !nm->abs && !nm->up)
        s = aml_resolve(c->scope);
    else {
        s = lookup(c->scope, &parent);
        if (parent.n == 0 && s)
            s = aml_resolve(s);
    }
    uint32_t name = seg_of(nm->segs + 4 * (nm->n - 1));
    char text[80];
    if (!s) {
        name_text(nm, text, sizeof text);
        aml_put(obj);
        aml_os_log("aml: no scope for %s\n", text);
        aml_stats.errors++;
        return 0;
    }
    s = aml_resolve(s);
    if (child_of(s, name)) {
        name_text(nm, text, sizeof text);
        aml_put(obj);
        aml_os_log("aml: %s is there already\n", text);
        aml_stats.errors++;
        return 0;
    }
    aml_node *n = new_node(s, name);
    if (!n) {
        aml_put(obj);
        return fail(c, "out of memory");
    }
    n->obj = obj;
    note_temp(c, n);
    return n;
}

/* ============================================================ conversions */

static uint64_t mask(uint64_t v)
{
    return aml_int64 ? v : v & 0xFFFFFFFFULL;
}

static int hexval(int ch)
{
    if (ch >= '0' && ch <= '9')
        return ch - '0';
    if (ch >= 'a' && ch <= 'f')
        return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F')
        return ch - 'A' + 10;
    return -1;
}

static uint64_t field_read_int(aml_node *n, int *err);
static aml_obj *field_read(aml_obj *f);
static aml_obj *bfield_read(aml_obj *f);
static aml_obj *node_value(struct ctx *c, aml_node *n);

aml_obj *aml_deref(aml_obj *o)
{
    if (!o)
        return 0;
    if (o->type == AML_REFERENCE) {
        switch (o->ref.kind) {
        case AML_REF_NODE: {
            aml_node *n = aml_resolve(o->ref.node);
            if (!n->obj)
                return aml_get(o);
            if (n->obj->type == AML_FIELD_UNIT)
                return field_read(n->obj);
            if (n->obj->type == AML_BUFFER_FIELD)
                return bfield_read(n->obj);
            return aml_get(n->obj);
        }
        case AML_REF_PKG: {
            aml_obj *e = o->ref.index < o->ref.obj->pkg.n ? o->ref.obj->pkg.elem[o->ref.index] : 0;
            return e ? aml_get(e) : aml_new(AML_UNINIT);
        }
        case AML_REF_BUF: {
            aml_obj *b = o->ref.obj;
            const uint8_t *d = b->type == AML_STRING ? (const uint8_t *)b->str.data : b->buf.data;
            uint32_t len = b->type == AML_STRING ? b->str.len : b->buf.len;
            return aml_int(o->ref.index < len ? d[o->ref.index] : 0);
        }
        case AML_REF_SLOT:
            return *o->ref.slot ? aml_get(*o->ref.slot) : aml_new(AML_UNINIT);
        }
    }
    if (o->type == AML_NAMEREF) {
        aml_node *n = aml_find(o->nameref.scope, o->nameref.path);
        if (n && n->obj)
            return aml_deref(&(aml_obj){ .refs = 1, .type = AML_REFERENCE,
                                         .ref = { .kind = AML_REF_NODE, .node = n } });
    }
    if (o->type == AML_FIELD_UNIT)
        return field_read(o);
    if (o->type == AML_BUFFER_FIELD)
        return bfield_read(o);
    return aml_get(o);
}

int aml_to_int(aml_obj *o, uint64_t *v)
{
    if (!o)
        return -1;
    switch (o->type) {
    case AML_INTEGER:
        *v = o->integer;
        return 0;
    case AML_STRING: {                  /* implicitly: hexadecimal (§19.3.5.7) */
        uint64_t r = 0;
        const char *s = o->str.data;
        int digits = 0;
        while (*s == ' ')
            s++;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
            s += 2;
        for (; hexval(*s) >= 0 && digits < (aml_int64 ? 16 : 8); s++, digits++)
            r = r << 4 | (uint64_t)hexval(*s);
        *v = r;
        return 0;
    }
    case AML_BUFFER: {
        uint64_t r = 0;
        uint32_t n = o->buf.len < (aml_int64 ? 8u : 4u) ? o->buf.len : (aml_int64 ? 8u : 4u);
        for (uint32_t i = 0; i < n; i++)
            r |= (uint64_t)o->buf.data[i] << (8 * i);
        *v = r;
        return 0;
    }
    case AML_FIELD_UNIT:
    case AML_BUFFER_FIELD:
    case AML_REFERENCE:
    case AML_NAMEREF: {
        aml_obj *d = aml_deref(o);
        int r = d && d != o && d->type != AML_REFERENCE ? aml_to_int(d, v) : -1;
        aml_put(d);
        return r;
    }
    }
    return -1;
}

/* the integer as bytes: 4 or 8, little-endian */
static aml_obj *int_bytes(uint64_t v)
{
    uint8_t b[8];
    for (int i = 0; i < 8; i++)
        b[i] = (uint8_t)(v >> (8 * i));
    return aml_buffer(b, aml_int64 ? 8 : 4);
}

/* implicitly to a buffer (§19.3.5.7): an integer's bytes, a string's
   characters (and its NUL) */
static aml_obj *to_buffer(aml_obj *o)
{
    aml_obj *d = aml_deref(o), *r = 0;
    if (!d)
        return 0;
    if (d->type == AML_BUFFER)
        return d;
    if (d->type == AML_INTEGER)
        r = int_bytes(d->integer);
    else if (d->type == AML_STRING)
        r = aml_buffer(d->str.data, d->str.len ? d->str.len + 1 : 0);
    aml_put(d);
    return r;
}

static void put_hex(char *out, uint64_t v, int digits)
{
    for (int i = digits - 1; i >= 0; i--, v >>= 4)
        out[i] = "0123456789ABCDEF"[v & 15];
}

/* implicitly to a string: an integer as hex digits, a buffer's bytes as
   "XX XX" pairs (the forms other interpreters give) */
static aml_obj *to_string(aml_obj *o)
{
    aml_obj *d = aml_deref(o), *r = 0;
    if (!d)
        return 0;
    if (d->type == AML_STRING)
        return d;
    if (d->type == AML_INTEGER) {
        int n = aml_int64 ? 16 : 8;
        r = aml_string(0, (uint32_t)n);
        if (r)
            put_hex(r->str.data, d->integer, n);
    } else if (d->type == AML_BUFFER) {
        uint32_t n = d->buf.len ? 3 * d->buf.len - 1 : 0;
        r = aml_string(0, n);
        for (uint32_t i = 0; r && i < d->buf.len; i++) {
            put_hex(r->str.data + 3 * i, d->buf.data[i], 2);
            if (i + 1 < d->buf.len)
                r->str.data[3 * i + 2] = ' ';
        }
    }
    aml_put(d);
    return r;
}

/* ================================================== regions and fields */

void aml_set_space(int space, aml_space_fn fn, void *ctx)
{
    if (space >= 0 && space < 16) {
        space_fn[space] = fn;
        space_ctx[space] = ctx;
    }
}

void aml_set_notify(aml_notify_fn fn)
{
    notify_fn = fn;
}

static int eisa_is(aml_obj *o, uint32_t eisa, const char *text)
{
    if (!o)
        return 0;
    if (o->type == AML_INTEGER)
        return (uint32_t)o->integer == eisa;
    if (o->type == AML_STRING)
        return strcmp(o->str.data, text) == 0;
    if (o->type == AML_PACKAGE)
        for (uint32_t i = 0; i < o->pkg.n; i++)
            if (eisa_is(o->pkg.elem[i], eisa, text))
                return 1;
    return 0;
}

/* PNP0A03 (PCI) or PNP0A08 (PCI Express) in _HID or _CID */
static int is_root_bridge(aml_node *dev)
{
    static const char *const ids[2] = { "_HID", "_CID" };
    for (int i = 0; i < 2; i++) {
        aml_obj *o = 0;
        if (aml_eval_path(dev, ids[i], 0, 0, &o) == 0 && o) {
            aml_node *own = aml_find(dev, ids[i]);
            int yes = own && own->parent == dev &&
                      (eisa_is(o, 0x030AD041, "PNP0A03") || eisa_is(o, 0x080AD041, "PNP0A08"));
            aml_put(o);
            if (yes)
                return 1;
        }
    }
    return 0;
}

static uint64_t own_int(aml_node *dev, const char *name, uint64_t dflt)
{
    aml_node *n = aml_find(dev, name);
    uint64_t v;
    if (!n || n->parent != dev || aml_eval_int(dev, name, &v) < 0)
        return dflt;
    return v;
}

/* the PCI bus a device in the namespace is on: its root bridge's _BBN, or
   the secondary bus of the bridge above it (read from that bridge) */
static int pci_bus_of(aml_node *dev, uint16_t *seg, uint8_t *bus, int depth)
{
    aml_node *up = dev->parent;
    if (!up || depth > 16)
        return -1;
    if (is_root_bridge(up)) {
        *seg = (uint16_t)own_int(up, "_SEG", 0);
        *bus = (uint8_t)own_int(up, "_BBN", 0);
        return 0;
    }
    uint8_t ubus;
    if (pci_bus_of(up, seg, &ubus, depth + 1) < 0)
        return -1;
    uint64_t adr = own_int(up, "_ADR", 0), v = 0;
    if (aml_os_pci(0, *seg, ubus, (uint8_t)(adr >> 16), (uint8_t)adr, 0x18, 32, &v) < 0)
        return -1;
    *bus = (uint8_t)(v >> 8);           /* the secondary bus number */
    return 0;
}

int aml_pci_bus_below(aml_node *dev, uint16_t *seg, uint8_t *bus)
{
    if (is_root_bridge(dev)) {
        *seg = (uint16_t)own_int(dev, "_SEG", 0);
        *bus = (uint8_t)own_int(dev, "_BBN", 0);
        return 0;
    }
    uint8_t on;
    if (pci_bus_of(dev, seg, &on, 0) < 0)
        return -1;
    uint64_t adr = own_int(dev, "_ADR", 0), v = 0;
    if (aml_os_pci(0, *seg, on, (uint8_t)(adr >> 16), (uint8_t)adr, 0x18, 32, &v) < 0 ||
        (v & 0xFFFFFF) == 0xFFFFFF)
        return -1;
    *bus = (uint8_t)(v >> 8);
    return 0;
}

static int region_pci_addr(aml_obj *r)
{
    if (r->region.pci_known)
        return 0;
    aml_node *dev = r->region.node;
    uint16_t seg = 0;
    uint8_t bus = 0;
    if (is_root_bridge(dev)) {
        seg = (uint16_t)own_int(dev, "_SEG", 0);
        bus = (uint8_t)own_int(dev, "_BBN", 0);
    } else if (pci_bus_of(dev, &seg, &bus, 0) < 0)
        bus = 0;                        /* (a region at the top: bus 0) */
    uint64_t adr = own_int(dev, "_ADR", 0);
    r->region.seg = seg;
    r->region.bus = bus;
    r->region.dev = (uint8_t)(adr >> 16);
    r->region.fn = (uint8_t)adr;
    r->region.pci_known = 1;
    return 0;
}

static int region_rw(aml_obj *r, int write, uint64_t off, int width, uint64_t *v)
{
    uint64_t addr = r->region.base + off;
    if (!write)
        *v = 0;
    if (off + (uint64_t)width / 8 > r->region.len && r->region.space != AML_SPACE_EC) {
        static int told;
        if (!told++)
            aml_os_log("aml: an access past its region's end (offset %#lx)\n", (unsigned long)off);
    }
    switch (r->region.space) {
    case AML_SPACE_MEMORY:
        return aml_os_mem(write, addr, width, v);
    case AML_SPACE_IO:
        return aml_os_io(write, addr, width, v);
    case AML_SPACE_PCI:
        region_pci_addr(r);
        return aml_os_pci(write, r->region.seg, r->region.bus, r->region.dev, r->region.fn,
                          (uint32_t)addr, width, v);
    case AML_SPACE_TABLE: {
        const uint8_t *p = (const uint8_t *)(uintptr_t)addr;
        /* a kernel address: only within the table (no table found: no base), 0032 */
        if (write || !r->region.base || off > r->region.len || (uint64_t)width / 8 > r->region.len - off)
            return -1;
        for (int i = 0; i < width / 8; i++)
            *v |= (uint64_t)p[i] << (8 * i);
        return 0;
    }
    }
    if (r->region.space < 16 && space_fn[r->region.space])
        return space_fn[r->region.space](space_ctx[r->region.space], write, addr, width, v);
    static uint32_t told;
    if (!(told & 1u << (r->region.space & 31))) {
        told |= 1u << (r->region.space & 31);
        aml_os_log("aml: no handler for address space %u\n", r->region.space);
    }
    return -1;
}

static int access_bits(aml_obj *f)
{
    switch (f->field.flags & 0x0F) {
    case 2: return 16;
    case 3: return 32;
    case 4: return 64;
    case 0: {                           /* AnyAcc: the smallest one access covers */
        for (int w = 8; w <= 32; w *= 2)
            if (f->field.bit_off / w == (f->field.bit_off + f->field.bit_len - 1) / w)
                return w;
        return 8;
    }
    default: return 8;                  /* ByteAcc, BufferAcc */
    }
}

static int field_write_int(aml_node *n, uint64_t v);

/* one access-sized unit of a field (unit u: at byte u * width / 8) */
static int unit_rw(aml_obj *f, int write, uint32_t u, int width, uint64_t *v)
{
    uint64_t byte_off = (uint64_t)u * (uint64_t)(width / 8);
    switch (f->field.kind) {
    case AML_FIELD_BANK:
        if (field_write_int(f->field.bank, f->field.bank_value) < 0)
            return -1;
        /* fall through */
    case AML_FIELD_NORMAL: {
        aml_obj *r = aml_resolve(f->field.region)->obj;
        if (!r || r->type != AML_REGION)
            return -1;
        return region_rw(r, write, byte_off, width, v);
    }
    case AML_FIELD_INDEX: {
        if (field_write_int(f->field.index, byte_off) < 0)
            return -1;
        if (write)
            return field_write_int(f->field.data, *v);
        int err = 0;
        *v = field_read_int(f->field.data, &err);
        return err ? -1 : 0;
    }
    }
    return -1;
}

static int get_bit(const uint8_t *b, uint32_t i)
{
    return b[i >> 3] >> (i & 7) & 1;
}

static void set_bit(uint8_t *b, uint32_t i, int v)
{
    if (v)
        b[i >> 3] = (uint8_t)(b[i >> 3] | 1u << (i & 7));
    else
        b[i >> 3] = (uint8_t)(b[i >> 3] & ~(1u << (i & 7)));
}

/* the field's bits to or from bits[] (bit_len of them) */
static int field_rw(aml_obj *f, int write, uint8_t *bits)
{
    int w = access_bits(f);
    uint32_t start = f->field.bit_off, end = start + f->field.bit_len;
    int locked = (f->field.flags & 0x10) && aml_os_global_lock(1);
    int r = 0;
    for (uint32_t u = start / (uint32_t)w; (uint64_t)u * (uint32_t)w < end; u++) {
        uint32_t u0 = u * (uint32_t)w, lo = start > u0 ? start : u0;
        uint32_t hi = end < u0 + (uint32_t)w ? end : u0 + (uint32_t)w;
        uint64_t v = 0;
        if (!write) {
            if (unit_rw(f, 0, u, w, &v) < 0)
                r = -1;
            for (uint32_t i = lo; i < hi; i++)
                set_bit(bits, i - start, (int)(v >> (i - u0) & 1));
            continue;
        }
        if (lo > u0 || hi < u0 + (uint32_t)w) {         /* part of the unit: the update rule */
            switch (f->field.flags >> 5 & 3) {
            case 0:
                if (unit_rw(f, 0, u, w, &v) < 0)
                    r = -1;
                break;
            case 1:
                v = ~0ULL;
                break;
            default:
                v = 0;
            }
        }
        for (uint32_t i = lo; i < hi; i++) {
            uint64_t m = 1ULL << (i - u0);
            v = get_bit(bits, i - start) ? v | m : v & ~m;
        }
        if (w < 64)
            v &= (1ULL << w) - 1;
        if (unit_rw(f, 1, u, w, &v) < 0)
            r = -1;
    }
    if (locked)
        aml_os_global_lock(0);
    return r;
}

/* bits[] as the value: an integer if it fits, else a buffer */
static aml_obj *bits_value(const uint8_t *bits, uint32_t bit_len)
{
    if (bit_len <= (aml_int64 ? 64u : 32u)) {
        uint64_t v = 0;
        for (uint32_t i = 0; i < (bit_len + 7) / 8; i++)
            v |= (uint64_t)bits[i] << (8 * i);
        return aml_int(v);
    }
    return aml_buffer(bits, (bit_len + 7) / 8);
}

/* the value's bits (as many as the field has; zeros past the value) */
static uint8_t *value_bits(aml_obj *v, uint32_t bit_len)
{
    uint32_t n = (bit_len + 7) / 8;
    uint8_t *bits = aml_os_alloc(n ? n : 1);
    if (!bits)
        return 0;
    aml_obj *d = aml_deref(v);
    if (d && d->type == AML_INTEGER) {
        for (uint32_t i = 0; i < n && i < 8; i++)
            bits[i] = (uint8_t)(d->integer >> (8 * i));
    } else {
        aml_obj *b = to_buffer(d);
        if (b)
            memcpy(bits, b->buf.data, b->buf.len < n ? b->buf.len : n);
        aml_put(b);
    }
    aml_put(d);
    if (bit_len & 7)
        bits[n - 1] &= (uint8_t)((1u << (bit_len & 7)) - 1);
    return bits;
}

static aml_obj *field_read(aml_obj *f)
{
    uint32_t n = (f->field.bit_len + 7) / 8;
    uint8_t *bits = aml_os_alloc(n ? n : 1);
    if (!bits)
        return 0;
    field_rw(f, 0, bits);
    aml_obj *r = bits_value(bits, f->field.bit_len);
    aml_os_free(bits);
    return r;
}

static int field_write(aml_obj *f, aml_obj *v)
{
    uint8_t *bits = value_bits(v, f->field.bit_len);
    if (!bits)
        return -1;
    int r = field_rw(f, 1, bits);
    aml_os_free(bits);
    return r;
}

static uint64_t field_read_int(aml_node *n, int *err)
{
    n = aml_resolve(n);
    aml_obj *f = n ? n->obj : 0;
    uint64_t v = 0;
    if (!f || f->type != AML_FIELD_UNIT) {
        *err = 1;
        return 0;
    }
    aml_obj *o = field_read(f);
    if (aml_to_int(o, &v) < 0)
        *err = 1;
    aml_put(o);
    return v;
}

static int field_write_int(aml_node *n, uint64_t v)
{
    n = aml_resolve(n);
    aml_obj *f = n ? n->obj : 0;
    if (!f || f->type != AML_FIELD_UNIT)
        return -1;
    aml_obj *o = aml_int(v);
    int r = o ? field_write(f, o) : -1;
    aml_put(o);
    return r;
}

static aml_obj *bfield_read(aml_obj *f)
{
    aml_obj *b = f->bfield.buf;
    uint32_t n = (f->bfield.bit_len + 7) / 8;
    uint8_t *bits = aml_os_alloc(n ? n : 1);
    if (!bits)
        return 0;
    for (uint32_t i = 0; i < f->bfield.bit_len; i++) {
        uint32_t s = f->bfield.bit_off + i;
        set_bit(bits, i, s / 8 < b->buf.len ? get_bit(b->buf.data, s) : 0);
    }
    aml_obj *r = bits_value(bits, f->bfield.bit_len);
    aml_os_free(bits);
    return r;
}

static int bfield_write(aml_obj *f, aml_obj *v)
{
    aml_obj *b = f->bfield.buf;
    uint8_t *bits = value_bits(v, f->bfield.bit_len);
    if (!bits)
        return -1;
    for (uint32_t i = 0; i < f->bfield.bit_len; i++) {
        uint32_t s = f->bfield.bit_off + i;
        if (s / 8 < b->buf.len)
            set_bit(b->buf.data, s, get_bit(bits, i));
    }
    aml_os_free(bits);
    return 0;
}

/* ================================================================ stores */

enum { T_NONE, T_NODE, T_LOCAL, T_ARG, T_DEBUG, T_REF };

struct target {
    int kind;
    aml_node *node;
    aml_obj **slot;
    aml_obj *ref;                       /* T_REF: owned */
};

static void target_done(struct target *t)
{
    aml_put(t->ref);
    t->ref = 0;
}

static void debug_print(aml_obj *v)
{
    aml_obj *d = aml_deref(v);
    if (!d)
        return;
    switch (d->type) {
    case AML_INTEGER:
        aml_os_log("aml: [Debug] %#llx\n", (unsigned long long)d->integer);
        break;
    case AML_STRING:
        aml_os_log("aml: [Debug] \"%s\"\n", d->str.data);
        break;
    default:
        aml_os_log("aml: [Debug] (%s)\n", aml_type_name(d->type));
    }
    aml_put(d);
}

/* v into a named object: converted to the type it already has (§19.3.5.8) */
static int store_node(struct ctx *c, aml_node *n, aml_obj *v)
{
    n = aml_resolve(n);
    aml_obj *cur = n->obj;
    if (cur && cur->type == AML_FIELD_UNIT)
        return field_write(cur, v);
    if (cur && cur->type == AML_BUFFER_FIELD)
        return bfield_write(cur, v);
    aml_obj *d = aml_deref(v), *nv = 0;
    if (!d)
        return -1;
    if (cur && cur->type == AML_INTEGER && d->type != AML_PACKAGE) {
        uint64_t x;
        if (aml_to_int(d, &x) == 0)
            nv = aml_int(mask(x));
    } else if (cur && cur->type == AML_STRING && d->type != AML_PACKAGE) {
        aml_obj *s = to_string(d);
        nv = s ? aml_string(s->str.data, s->str.len) : 0;
        aml_put(s);
    } else if (cur && cur->type == AML_BUFFER && d->type != AML_PACKAGE) {
        /* in place, its length kept (buffer fields point into it) */
        aml_obj *b = to_buffer(d);
        if (b) {
            uint32_t k = b->buf.len < cur->buf.len ? b->buf.len : cur->buf.len;
            memset(cur->buf.data, 0, cur->buf.len);
            memcpy(cur->buf.data, b->buf.data, k);
        }
        aml_put(b);
        aml_put(d);
        return b ? 0 : -1;
    } else if (!cur || cur->type <= AML_PACKAGE || cur->type == AML_REFERENCE) {
        nv = copy_obj(d);
    } else {
        aml_put(d);
        fail(c, "a store to an object that cannot hold data");
        return -1;
    }
    aml_put(d);
    if (!nv)
        return -1;
    aml_put(n->obj);
    n->obj = nv;
    return 0;
}

static int store_ref(struct ctx *c, aml_obj *ref, aml_obj *v)
{
    switch (ref->ref.kind) {
    case AML_REF_NODE:
        return store_node(c, ref->ref.node, v);
    case AML_REF_PKG: {
        aml_obj *p = ref->ref.obj;
        if (ref->ref.index >= p->pkg.n)
            return -1;
        aml_obj *d = aml_deref(v), *nv = copy_obj(d);
        aml_put(d);
        if (!nv)
            return -1;
        aml_put(p->pkg.elem[ref->ref.index]);
        p->pkg.elem[ref->ref.index] = nv;
        return 0;
    }
    case AML_REF_BUF: {
        aml_obj *b = ref->ref.obj;
        uint64_t x;
        if (aml_to_int(v, &x) < 0)
            return -1;
        if (b->type == AML_BUFFER && ref->ref.index < b->buf.len)
            b->buf.data[ref->ref.index] = (uint8_t)x;
        else if (b->type == AML_STRING && ref->ref.index < b->str.len)
            b->str.data[ref->ref.index] = (char)x;
        return 0;
    }
    case AML_REF_SLOT: {
        aml_obj *d = aml_deref(v), *nv = copy_obj(d);
        aml_put(d);
        aml_put(*ref->ref.slot);
        *ref->ref.slot = nv;
        return 0;
    }
    }
    return -1;
}

static int store(struct ctx *c, struct target *t, aml_obj *v)
{
    switch (t->kind) {
    case T_NONE:
        return 0;
    case T_DEBUG:
        debug_print(v);
        return 0;
    case T_NODE:
        return store_node(c, t->node, v);
    case T_ARG:
        if (*t->slot && (*t->slot)->type == AML_REFERENCE)    /* (RefOf passed in: through it) */
            return store_ref(c, *t->slot, v);
        /* fall through */
    case T_LOCAL: {
        aml_obj *nv = v->type == AML_REFERENCE ? aml_get(v) : 0;
        if (!nv) {
            aml_obj *d = aml_deref(v);
            nv = copy_obj(d);
            aml_put(d);
        }
        aml_put(*t->slot);
        *t->slot = nv;
        return 0;
    }
    case T_REF:
        return store_ref(c, t->ref, v);
    }
    return -1;
}

/* ============================================================= the terms */

static aml_obj *eval(struct ctx *c);
static void exec_list(struct ctx *c, const uint8_t *end);
static aml_obj *call(struct ctx *c, aml_node *m, aml_obj **args, int nargs);

static aml_obj *operand(struct ctx *c)
{
    if (c->status != ST_OK)
        return 0;
    aml_obj *o = eval(c);
    if (!o && c->status == ST_OK)
        fail(c, "an operand gives no value");
    return o;
}

static int operand_int(struct ctx *c, uint64_t *v)
{
    aml_obj *o = operand(c);
    if (!o)
        return -1;
    int r = aml_to_int(o, v);
    aml_put(o);
    if (r < 0)
        fail(c, "an operand is not an integer");
    return r;
}

static aml_obj *new_ref(int kind, aml_node *n, aml_obj *o, uint32_t index, aml_obj **slot);

/* a reference to one of this method's locals or args: it holds the frame */
static aml_obj *slot_ref(struct ctx *c, aml_obj **slot)
{
    aml_obj *r = new_ref(AML_REF_SLOT, 0, 0, 0, slot);
    if (r && c->f) {
        r->ref.frame = c->f;
        c->f->refs++;
    }
    return r;
}

static aml_obj *new_ref(int kind, aml_node *n, aml_obj *o, uint32_t index, aml_obj **slot)
{
    aml_obj *r = aml_new(AML_REFERENCE);
    if (!r) {
        aml_put(o);
        return 0;
    }
    r->ref.kind = (uint8_t)kind;
    r->ref.node = n;
    if (kind == AML_REF_NODE)
        node_hold(n);
    r->ref.obj = o;                     /* (owned) */
    r->ref.index = index;
    r->ref.slot = slot;
    return r;
}

/* a named object as an operand: data, a field's value, or for a device
   and the like a reference to it */
static aml_obj *node_value(struct ctx *c, aml_node *n)
{
    n = aml_resolve(n);
    aml_obj *o = n->obj;
    if (!o)
        return new_ref(AML_REF_NODE, n, 0, 0, 0);
    switch (o->type) {
    case AML_FIELD_UNIT:
        return field_read(o);
    case AML_BUFFER_FIELD:
        return bfield_read(o);
    case AML_DEVICE: case AML_PROCESSOR: case AML_THERMAL: case AML_POWER_RES:
    case AML_MUTEX: case AML_EVENT: case AML_REGION: case AML_METHOD:
        return new_ref(AML_REF_NODE, n, 0, 0, 0);
    }
    (void)c;
    return aml_get(o);
}

static int is_target_ref_op(uint8_t b)
{
    return b == 0x71 || b == 0x83 || b == 0x88;
}

/* SuperName or Target; cond: CondRefOf (a name not there is no error) */
static int parse_target(struct ctx *c, struct target *t, int cond)
{
    t->kind = T_NONE;
    t->ref = 0;
    if (!more(c, 1)) {
        fail(c, "code ends early");
        return -1;
    }
    uint8_t b = *c->p;
    if (b == 0x00) {
        c->p++;
        return 0;
    }
    if (b >= 0x60 && b <= 0x6E) {
        c->p++;
        if (!c->f) {
            fail(c, "a local or argument outside a method");
            return -1;
        }
        t->kind = b <= 0x67 ? T_LOCAL : T_ARG;
        t->slot = b <= 0x67 ? &c->f->local[b - 0x60] : &c->f->arg[b - 0x68];
        return 0;
    }
    if (b == 0x5B && more(c, 2) && c->p[1] == 0x31) {
        c->p += 2;
        t->kind = T_DEBUG;
        return 0;
    }
    if (is_target_ref_op(b)) {
        aml_obj *r;
        if (b == 0x83) {                /* DerefOf(x) as a target: what x refers to */
            c->p++;
            r = operand(c);
            if (r && r->type == AML_STRING) {
                aml_node *n = aml_find(c->scope, r->str.data);
                aml_put(r);
                r = n ? new_ref(AML_REF_NODE, n, 0, 0, 0) : 0;
            }
        } else
            r = operand(c);
        if (!r)
            return -1;
        if (r->type != AML_REFERENCE) {
            aml_put(r);
            fail(c, "a target that is not a reference");
            return -1;
        }
        t->kind = T_REF;
        t->ref = r;
        return 0;
    }
    if (is_name_start(b)) {
        struct name nm;
        if (parse_name(c, &nm) < 0)
            return -1;
        aml_node *n = lookup(c->scope, &nm);
        if (!n) {
            if (cond)
                return 1;
            char text[80], msg[100];
            name_text(&nm, text, sizeof text);
            memcpy(msg, "no object ", 10);
            memcpy(msg + 10, text, strlen(text) + 1);
            fail(c, msg);
            return -1;
        }
        t->kind = T_NODE;
        t->node = n;
        return 0;
    }
    fail(c, "not a target");
    return -1;
}

/* the value a SuperName names (for Increment, SizeOf, ...) */
static aml_obj *target_value(struct ctx *c, struct target *t)
{
    switch (t->kind) {
    case T_NODE:
        return node_value(c, t->node);
    case T_LOCAL:
    case T_ARG: {
        aml_obj *o = *t->slot;
        if (!o)
            return fail(c, "a local or argument without a value");
        if (t->kind == T_ARG && o->type == AML_REFERENCE)
            return aml_deref(o);
        return aml_get(o);
    }
    case T_REF:
        return aml_deref(t->ref);
    }
    return fail(c, "no value there");
}

static aml_obj *result(struct ctx *c, struct target *t, aml_obj *v)
{
    if (v && store(c, t, v) < 0 && c->status == ST_OK)
        fail(c, "the store failed");
    target_done(t);
    return v;
}

/* a value, then its Target */
static aml_obj *int_result(struct ctx *c, uint64_t v)
{
    struct target t;
    aml_obj *o = aml_int(mask(v));
    if (parse_target(c, &t, 0) < 0) {
        aml_put(o);
        return 0;
    }
    return result(c, &t, o);
}

static int cmp_data(aml_obj *a, aml_obj *b, int *r)
{
    /* the second converted to the first's type */
    if (a->type == AML_INTEGER) {
        uint64_t x;
        if (aml_to_int(b, &x) < 0)
            return -1;
        *r = a->integer < x ? -1 : a->integer > x;
        return 0;
    }
    aml_obj *o = a->type == AML_STRING ? to_string(b) : a->type == AML_BUFFER ? to_buffer(b) : 0;
    if (!o)
        return -1;
    const uint8_t *pa = a->type == AML_STRING ? (const uint8_t *)a->str.data : a->buf.data;
    const uint8_t *pb = o->type == AML_STRING ? (const uint8_t *)o->str.data : o->buf.data;
    uint32_t la = a->type == AML_STRING ? a->str.len : a->buf.len;
    uint32_t lb = o->type == AML_STRING ? o->str.len : o->buf.len;
    uint32_t k = la < lb ? la : lb;
    int m = k ? memcmp(pa, pb, k) : 0;
    *r = m ? (m < 0 ? -1 : 1) : (la < lb ? -1 : la > lb);
    aml_put(o);
    return 0;
}

static aml_obj *logic_cmp(struct ctx *c, int op)
{
    aml_obj *a = operand(c), *b = a ? operand(c) : 0, *da = 0;
    int r = 0, ok = -1;
    if (b) {
        da = aml_deref(a);
        ok = da ? cmp_data(da, b, &r) : -1;
    }
    aml_put(a);
    aml_put(b);
    aml_put(da);
    if (c->status != ST_OK)
        return 0;
    if (ok < 0)
        return fail(c, "values that cannot be compared");
    int v = op == 0 ? r == 0 : op == 1 ? r > 0 : r < 0;
    return aml_int(v ? ONES : 0);
}

static aml_obj *concat(struct ctx *c)
{
    aml_obj *a = operand(c), *b = a ? operand(c) : 0, *r = 0;
    struct target t;
    if (!b || parse_target(c, &t, 0) < 0) {
        aml_put(a);
        aml_put(b);
        return 0;
    }
    aml_obj *da = aml_deref(a);
    if (da && da->type == AML_INTEGER) {
        uint64_t y = 0;
        aml_to_int(b, &y);
        int w = aml_int64 ? 8 : 4;
        r = aml_buffer(0, 2u * (uint32_t)w);
        for (int i = 0; r && i < w; i++) {
            r->buf.data[i] = (uint8_t)(da->integer >> (8 * i));
            r->buf.data[w + i] = (uint8_t)(y >> (8 * i));
        }
    } else if (da && da->type == AML_BUFFER) {
        aml_obj *bb = to_buffer(b);
        if (bb && (r = aml_buffer(0, da->buf.len + bb->buf.len))) {
            memcpy(r->buf.data, da->buf.data, da->buf.len);
            memcpy(r->buf.data + da->buf.len, bb->buf.data, bb->buf.len);
        }
        aml_put(bb);
    } else if (da) {
        aml_obj *sa = to_string(da), *sb = to_string(b);
        if (sa && sb && (r = aml_string(0, sa->str.len + sb->str.len))) {
            memcpy(r->str.data, sa->str.data, sa->str.len);
            memcpy(r->str.data + sa->str.len, sb->str.data, sb->str.len);
        }
        aml_put(sa);
        aml_put(sb);
    }
    aml_put(da);
    aml_put(a);
    aml_put(b);
    if (!r) {
        target_done(&t);
        return fail(c, "values that cannot be joined");
    }
    return result(c, &t, r);
}

/* the length of a resource template without its end tag */
static uint32_t res_len(aml_obj *b)
{
    uint32_t i = 0;
    while (i < b->buf.len) {
        uint8_t tag = b->buf.data[i];
        if (tag == 0x79)
            break;
        if (tag & 0x80)
            i += 3 + (i + 2 < b->buf.len ? (uint32_t)(b->buf.data[i + 1] | b->buf.data[i + 2] << 8) : 0);
        else
            i += 1 + (tag & 7);
    }
    return i < b->buf.len ? i : b->buf.len;
}

static aml_obj *concat_res(struct ctx *c)
{
    aml_obj *a = operand(c), *b = a ? operand(c) : 0, *r = 0;
    struct target t;
    if (!b || parse_target(c, &t, 0) < 0) {
        aml_put(a);
        aml_put(b);
        return 0;
    }
    aml_obj *ba = to_buffer(a), *bb = to_buffer(b);
    if (ba && bb) {
        uint32_t la = res_len(ba), lb = res_len(bb);
        if ((r = aml_buffer(0, la + lb + 2))) {
            memcpy(r->buf.data, ba->buf.data, la);
            memcpy(r->buf.data + la, bb->buf.data, lb);
            r->buf.data[la + lb] = 0x79;
        }
    }
    aml_put(ba);
    aml_put(bb);
    aml_put(a);
    aml_put(b);
    if (!r) {
        target_done(&t);
        return fail(c, "resource templates that cannot be joined");
    }
    return result(c, &t, r);
}

static aml_obj *index_op(struct ctx *c)
{
    aml_obj *src = operand(c);
    uint64_t i = 0;
    struct target t;
    if (!src || operand_int(c, &i) < 0 || parse_target(c, &t, 0) < 0) {
        aml_put(src);
        return 0;
    }
    aml_obj *d = src->type == AML_REFERENCE ? aml_deref(src) : aml_get(src);
    aml_put(src);
    aml_obj *r = 0;
    if (d && d->type == AML_PACKAGE && i < d->pkg.n)
        r = new_ref(AML_REF_PKG, 0, d, (uint32_t)i, 0);
    else if (d && d->type == AML_BUFFER && i < d->buf.len)
        r = new_ref(AML_REF_BUF, 0, d, (uint32_t)i, 0);
    else if (d && d->type == AML_STRING && i < d->str.len)
        r = new_ref(AML_REF_BUF, 0, d, (uint32_t)i, 0);
    else {
        aml_put(d);
        target_done(&t);
        return fail(c, "an index past the end");
    }
    return result(c, &t, r);
}

static aml_obj *match_op(struct ctx *c)
{
    aml_obj *p = operand(c);
    uint8_t op1 = next(c);
    aml_obj *o1 = operand(c);
    uint8_t op2 = next(c);
    aml_obj *o2 = operand(c);
    uint64_t start = 0;
    aml_obj *r = 0;
    if (p && o1 && o2 && operand_int(c, &start) == 0) {
        aml_obj *pk = aml_deref(p);
        uint64_t found = ONES;
        for (uint64_t i = start; pk && pk->type == AML_PACKAGE && i < pk->pkg.n; i++) {
            aml_obj *e = pk->pkg.elem[i] ? aml_deref(pk->pkg.elem[i]) : 0;
            int ok = 1;
            for (int k = 0; k < 2 && e; k++) {
                uint8_t op = k ? op2 : op1;
                int cr = 0;
                if (op == 0)
                    continue;
                if (e->type > AML_BUFFER || cmp_data(e, k ? o2 : o1, &cr) < 0) {
                    ok = 0;
                    break;
                }
                ok = op == 1 ? cr == 0 : op == 2 ? cr <= 0 : op == 3 ? cr < 0 :
                     op == 4 ? cr >= 0 : op == 5 ? cr > 0 : 0;
                if (!ok)
                    break;
            }
            aml_put(e);
            if (e && ok) {
                found = i;
                break;
            }
        }
        aml_put(pk);
        r = aml_int(found);
    }
    aml_put(p);
    aml_put(o1);
    aml_put(o2);
    return r;
}

static aml_obj *mid_op(struct ctx *c)
{
    aml_obj *s = operand(c);
    uint64_t i = 0, n = 0;
    struct target t;
    if (!s || operand_int(c, &i) < 0 || operand_int(c, &n) < 0 || parse_target(c, &t, 0) < 0) {
        aml_put(s);
        return 0;
    }
    aml_obj *d = aml_deref(s), *r = 0;
    aml_put(s);
    if (d && (d->type == AML_STRING || d->type == AML_BUFFER)) {
        uint32_t len = d->type == AML_STRING ? d->str.len : d->buf.len;
        const void *data = d->type == AML_STRING ? (const void *)d->str.data : d->buf.data;
        if (i > len)
            i = len;
        if (n > len - i)
            n = len - i;
        r = d->type == AML_STRING ? aml_string((const char *)data + i, (uint32_t)n)
                                  : aml_buffer((const uint8_t *)data + i, (uint32_t)n);
    }
    aml_put(d);
    if (!r) {
        target_done(&t);
        return fail(c, "Mid of something not a string or buffer");
    }
    return result(c, &t, r);
}

static aml_obj *to_integer_op(struct ctx *c)
{
    aml_obj *o = operand(c);
    struct target t;
    if (!o || parse_target(c, &t, 0) < 0) {
        aml_put(o);
        return 0;
    }
    aml_obj *d = aml_deref(o);
    aml_put(o);
    uint64_t v = 0;
    if (d && d->type == AML_STRING) {   /* explicitly: "0x..." hex, else decimal */
        const char *s = d->str.data;
        while (*s == ' ')
            s++;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
            for (s += 2; hexval(*s) >= 0; s++)
                v = v << 4 | (uint64_t)hexval(*s);
        else
            for (; *s >= '0' && *s <= '9'; s++)
                v = v * 10 + (uint64_t)(*s - '0');
    } else if (!d || aml_to_int(d, &v) < 0) {
        aml_put(d);
        target_done(&t);
        return fail(c, "ToInteger of something else");
    }
    aml_put(d);
    return result(c, &t, aml_int(mask(v)));
}

static aml_obj *to_text_op(struct ctx *c, int op)
{
    aml_obj *o = operand(c), *r = 0;
    uint64_t lim = ONES;
    struct target t;
    if (!o || (op == 0x9C && operand_int(c, &lim) < 0) || parse_target(c, &t, 0) < 0) {
        aml_put(o);
        return 0;
    }
    aml_obj *d = aml_deref(o);
    aml_put(o);
    char tmp[24];
    if (!d) {
    } else if (op == 0x96) {            /* ToBuffer */
        r = to_buffer(d);
    } else if (op == 0x9C) {            /* ToString: the bytes up to a NUL */
        if (d->type == AML_BUFFER) {
            uint32_t n = 0;
            while (n < d->buf.len && n < lim && d->buf.data[n])
                n++;
            r = aml_string((const char *)d->buf.data, n);
        }
    } else if (d->type == AML_STRING) {
        r = aml_get(d);
    } else if (d->type == AML_INTEGER) {
        int k = 0;
        if (op == 0x97) {               /* ToDecimalString */
            uint64_t v = d->integer;
            char rev[24];
            do
                rev[k++] = (char)('0' + v % 10);
            while ((v /= 10) && k < 24);
            for (int i = 0; i < k; i++)
                tmp[i] = rev[k - 1 - i];
        } else {                        /* ToHexString: 0x and the digits */
            int n = aml_int64 ? 16 : 8;
            uint64_t v = d->integer;
            while (n > 1 && !(v >> (4 * (n - 1)) & 15))
                n--;
            tmp[0] = '0';
            tmp[1] = 'x';
            put_hex(tmp + 2, v, n);
            k = n + 2;
        }
        r = aml_string(tmp, (uint32_t)k);
    } else if (d->type == AML_BUFFER) {        /* "0x01,0x02" or "1,2" */
        uint32_t cap = d->buf.len * 5 + 1, k = 0;
        r = aml_string(0, cap);
        for (uint32_t i = 0; r && i < d->buf.len; i++) {
            uint8_t v = d->buf.data[i];
            if (i)
                r->str.data[k++] = ',';
            if (op == 0x97) {
                if (v >= 100)
                    r->str.data[k++] = (char)('0' + v / 100);
                if (v >= 10)
                    r->str.data[k++] = (char)('0' + v / 10 % 10);
                r->str.data[k++] = (char)('0' + v % 10);
            } else {
                r->str.data[k++] = '0';
                r->str.data[k++] = 'x';
                put_hex(r->str.data + k, v, 2);
                k += 2;
            }
        }
        if (r) {
            r->str.data[k] = 0;
            r->str.len = k;
        }
    }
    aml_put(d);
    if (!r) {
        target_done(&t);
        return fail(c, "a conversion that cannot be made");
    }
    return result(c, &t, r);
}

/* Buffer (§19.6.10): a size, then the bytes that start it */
static aml_obj *buffer_op(struct ctx *c)
{
    const uint8_t *end = pkg_end(c);
    uint64_t size = 0;
    if (!end || operand_int(c, &size) < 0)
        return 0;
    if (c->p > end)
        return fail(c, "a buffer's size runs past it");
    uint32_t init = (uint32_t)(end - c->p);
    if (size > 0x1000000)
        return fail(c, "a buffer too large");
    uint32_t n = (uint32_t)size > init ? (uint32_t)size : init;
    aml_obj *b = aml_buffer(0, n);
    if (b)
        memcpy(b->buf.data, c->p, init);
    c->p = end;
    return b;
}

static aml_obj *package_op(struct ctx *c, int var)
{
    const uint8_t *end = pkg_end(c);
    uint64_t n = 0;
    if (!end)
        return 0;
    if (var) {
        if (operand_int(c, &n) < 0)
            return 0;
    } else
        n = next(c);
    if (n > 0x100000)
        return fail(c, "a package too large");
    aml_obj *p = aml_package((uint32_t)n);
    if (!p)
        return fail(c, "out of memory");
    const uint8_t *saved = c->end;
    c->end = end;
    for (uint32_t i = 0; c->p < end && c->status == ST_OK; i++) {
        aml_obj *e;
        if (is_name_start(*c->p)) {     /* a name: a reference to what it names */
            struct name nm;
            if (parse_name(c, &nm) < 0)
                break;
            aml_node *node = lookup(c->scope, &nm);
            if (node)
                e = new_ref(AML_REF_NODE, node, 0, 0, 0);
            else {
                char text[128];
                name_text(&nm, text, sizeof text);
                e = aml_new(AML_NAMEREF);
                if (e) {
                    size_t len = strlen(text);
                    e->nameref.path = aml_os_alloc(len + 1);
                    if (e->nameref.path)
                        memcpy(e->nameref.path, text, len + 1);
                    e->nameref.scope = c->scope;
                    node_hold(c->scope);
                }
            }
        } else
            e = operand(c);
        if (!e)
            break;
        if (i < p->pkg.n)
            p->pkg.elem[i] = e;
        else
            aml_put(e);                 /* (more than it said: dropped) */
    }
    c->end = saved;
    c->p = end;
    if (c->status != ST_OK) {
        aml_put(p);
        return 0;
    }
    return p;
}

static aml_obj *string_op(struct ctx *c)
{
    const uint8_t *s = c->p;
    while (c->p < c->end && *c->p)
        c->p++;
    if (c->p >= c->end)
        return fail(c, "a string without its end");
    aml_obj *o = aml_string((const char *)s, (uint32_t)(c->p - s));
    c->p++;
    return o;
}

static uint64_t imm(struct ctx *c, int bytes)
{
    uint64_t v = 0;
    for (int i = 0; i < bytes; i++)
        v |= (uint64_t)next(c) << (8 * i);
    return v;
}

/* ------------------------------------------------------- named objects */

static void field_list(struct ctx *c, const uint8_t *end, aml_obj *proto)
{
    uint32_t bit = 0;
    uint8_t flags = proto->field.flags;
    while (c->p < end && c->status == ST_OK) {
        uint8_t b = *c->p;
        if (b == 0x00) {                /* ReservedField: skip bits */
            c->p++;
            const uint8_t *s = c->p;
            uint8_t lead = next(c);
            int k = lead >> 6;
            uint32_t len = k ? lead & 0x0F : lead & 0x3F;
            for (int i = 0; i < k; i++)
                len |= (uint32_t)next(c) << (4 + 8 * i);
            (void)s;
            bit += len;
        } else if (b == 0x01) {         /* AccessField: type, attribute */
            c->p++;
            flags = (uint8_t)((flags & 0xF0) | (next(c) & 0x0F));
            proto->field.attrib = next(c);
        } else if (b == 0x03) {         /* ExtendedAccessField */
            c->p++;
            flags = (uint8_t)((flags & 0xF0) | (next(c) & 0x0F));
            proto->field.attrib = next(c);
            next(c);
        } else if (b == 0x02) {         /* ConnectField: a GPIO or serial bus connection */
            c->p++;
            if (more(c, 1) && *c->p == 0x11) {
                c->p++;
                aml_obj *o = buffer_op(c);
                aml_put(o);
            } else {
                struct name nm;
                parse_name(c, &nm);
            }
        } else {                        /* NamedField: a name and its width in bits */
            if (!more(c, 4)) {
                fail(c, "a field list runs past its end");
                return;
            }
            struct name nm = { 0, 0, 1, c->p };
            c->p += 4;
            uint8_t lead = next(c);
            int k = lead >> 6;
            uint32_t len = k ? lead & 0x0F : lead & 0x3F;
            for (int i = 0; i < k; i++)
                len |= (uint32_t)next(c) << (4 + 8 * i);
            aml_obj *f = aml_new(AML_FIELD_UNIT);
            if (!f) {
                fail(c, "out of memory");
                return;
            }
            f->field = proto->field;
            f->field.flags = flags;
            f->field.bit_off = bit;
            f->field.bit_len = len;
            bit += len;
            if (create(c, &nm, f))
                aml_stats.fields++;
        }
    }
    c->p = end;
}

/* Field, IndexField, BankField */
static void field_op(struct ctx *c, int kind)
{
    const uint8_t *end = pkg_end(c);
    struct name a, b;
    aml_obj proto;
    memset(&proto, 0, sizeof proto);
    proto.field.kind = (uint8_t)kind;
    if (!end || parse_name(c, &a) < 0)
        return;
    aml_node *na = lookup(c->scope, &a), *nb = 0;
    if (kind != AML_FIELD_NORMAL) {
        if (parse_name(c, &b) < 0)
            return;
        nb = lookup(c->scope, &b);
    }
    if (kind == AML_FIELD_BANK) {
        uint64_t v;
        if (operand_int(c, &v) < 0)
            return;
        proto.field.bank_value = v;
    }
    proto.field.flags = next(c);
    if (!na || (kind != AML_FIELD_NORMAL && !nb)) {
        char text[80];
        name_text(na ? &b : &a, text, sizeof text);
        aml_os_log("aml: a field over %s, which is not there\n", text);
        aml_stats.errors++;
        c->p = end;
        return;
    }
    if (kind == AML_FIELD_INDEX) {
        proto.field.index = na;
        proto.field.data = nb;
    } else {
        proto.field.region = na;
        proto.field.bank = nb;
    }
    field_list(c, end, &proto);
}

static void region_op(struct ctx *c)
{
    struct name nm;
    uint64_t off = 0, len = 0;
    if (parse_name(c, &nm) < 0)
        return;
    uint8_t space = next(c);
    if (operand_int(c, &off) < 0 || operand_int(c, &len) < 0)
        return;
    aml_obj *r = aml_new(AML_REGION);
    if (!r) {
        fail(c, "out of memory");
        return;
    }
    r->region.space = space;
    r->region.base = off;
    r->region.len = len;
    r->region.node = aml_resolve(c->scope);
    if (create(c, &nm, r))
        aml_stats.regions++;
}

struct acpi_header {
    char sig[4];
    uint32_t length;
    uint8_t revision, checksum;
    char oem[6], oem_table[8];
    uint32_t oem_rev, creator, creator_rev;
};

static void data_region_op(struct ctx *c)
{
    struct name nm;
    if (parse_name(c, &nm) < 0)
        return;
    aml_obj *s[3] = { 0, 0, 0 };
    for (int i = 0; i < 3; i++)
        if (!(s[i] = operand(c)))
            break;
    if (c->status == ST_OK) {
        aml_obj *t[3];
        for (int i = 0; i < 3; i++)
            t[i] = to_string(s[i]);
        const struct acpi_header *h = t[0] && t[1] && t[2] && t[0]->str.len == 4 ?
            aml_os_find_table(t[0]->str.data, t[1]->str.data, t[2]->str.data) : 0;
        aml_obj *r = aml_new(AML_REGION);
        if (r) {
            r->region.space = AML_SPACE_TABLE;
            r->region.base = (uint64_t)(uintptr_t)h;
            r->region.len = h ? h->length : 0;
            r->region.node = aml_resolve(c->scope);
            if (create(c, &nm, r))
                aml_stats.regions++;
        }
        for (int i = 0; i < 3; i++)
            aml_put(t[i]);
    }
    for (int i = 0; i < 3; i++)
        aml_put(s[i]);
}

/* CreateBitField, ...Byte, Word, DWord, QWord, CreateField */
static void create_field_op(struct ctx *c, int bits)
{
    aml_obj *src = operand(c);
    uint64_t idx = 0, n = (uint64_t)bits;
    struct name nm;
    if (!src || operand_int(c, &idx) < 0 || (bits == 0 && operand_int(c, &n) < 0) ||
        parse_name(c, &nm) < 0) {
        aml_put(src);
        return;
    }
    aml_obj *b = src->type == AML_REFERENCE ? aml_deref(src) : aml_get(src);
    aml_put(src);
    if (!b || b->type != AML_BUFFER) {
        aml_put(b);
        fail(c, "a buffer field over something not a buffer");
        return;
    }
    aml_obj *f = aml_new(AML_BUFFER_FIELD);
    if (!f) {
        aml_put(b);
        return;
    }
    f->bfield.buf = b;
    f->bfield.bit_off = (uint32_t)(bits == 1 || bits == 0 ? idx : idx * 8);
    f->bfield.bit_len = (uint32_t)n;
    if ((uint64_t)f->bfield.bit_off + n > (uint64_t)b->buf.len * 8) {
        aml_put(f);
        fail(c, "a buffer field past its buffer's end");
        return;
    }
    create(c, &nm, f);
}

/* Scope, Device, ThermalZone, Processor, PowerResource: a named scope */
static void scope_op(struct ctx *c, int type)
{
    const uint8_t *end = pkg_end(c);
    struct name nm;
    if (!end || parse_name(c, &nm) < 0)
        return;
    aml_node *n;
    if (type < 0) {                     /* Scope: it must be there */
        n = lookup(c->scope, &nm);
        if (!n) {
            char text[80];
            name_text(&nm, text, sizeof text);
            aml_os_log("aml: Scope(%s): not there\n", text);
            aml_stats.errors++;
            c->p = end;
            return;
        }
    } else {
        aml_obj *o = aml_new(type);
        if (!o) {
            fail(c, "out of memory");
            return;
        }
        if (type == AML_PROCESSOR) {
            o->proc.id = next(c);
            o->proc.pblk = (uint32_t)imm(c, 4);
            o->proc.pblk_len = next(c);
        } else if (type == AML_POWER_RES) {
            o->power.level = next(c);
            o->power.order = (uint16_t)imm(c, 2);
        }
        n = create(c, &nm, o);
        if (!n) {
            c->p = end;
            return;
        }
    }
    aml_node *saved = c->scope;
    c->scope = n;
    exec_list(c, end);
    c->scope = saved;
    c->p = end;
}

static void method_op(struct ctx *c)
{
    const uint8_t *end = pkg_end(c);
    struct name nm;
    if (!end || parse_name(c, &nm) < 0)
        return;
    aml_obj *m = aml_new(AML_METHOD);
    if (!m) {
        fail(c, "out of memory");
        return;
    }
    m->method.flags = next(c);
    m->method.code = c->p;
    m->method.end = end;
    if (create(c, &nm, m))
        aml_stats.methods++;
    c->p = end;
}

static int load_table(const void *table, uint64_t max, aml_node **handle);
static int load_table_1(const struct acpi_header *h, aml_node **handle);

static aml_obj *load_op(struct ctx *c)
{
    struct target src, t;
    if (parse_target(c, &src, 0) < 0)
        return 0;
    if (parse_target(c, &t, 0) < 0) {
        target_done(&src);
        return 0;
    }
    const void *table = 0;
    uint64_t max = ~0ULL;
    aml_node *n = src.kind == T_NODE ? aml_resolve(src.node) : 0;
    aml_obj *o = n ? n->obj : 0;
    aml_obj *bufv = 0;
    if (o && o->type == AML_REGION && o->region.space == AML_SPACE_MEMORY)
        table = aml_os_map_table(o->region.base);
    else if (o && o->type == AML_REGION && o->region.space == AML_SPACE_TABLE && o->region.base)
        table = (const void *)(uintptr_t)o->region.base, max = o->region.len;
    else {
        aml_obj *v = target_value(c, &src);
        bufv = v ? to_buffer(v) : 0;
        aml_put(v);
        if (bufv && bufv->buf.len >= sizeof(struct acpi_header))
            table = bufv->buf.data, max = bufv->buf.len;
    }
    target_done(&src);
    aml_node *h = 0;
    int ok = table && load_table(table, max, &h) == 0;
    aml_put(bufv);                      /* (the namespace keeps none of its bytes: see below) */
    aml_obj *r = aml_int(ok ? ONES : 0);
    if (!ok)
        aml_os_log("aml: Load failed\n");
    return result(c, &t, r);
}

static aml_obj *load_table_op(struct ctx *c)
{
    aml_obj *a[6] = { 0 };
    for (int i = 0; i < 6; i++)
        if (!(a[i] = operand(c)))
            break;
    aml_obj *r = 0;
    if (c->status == ST_OK) {
        aml_obj *s[3];
        for (int i = 0; i < 3; i++)
            s[i] = to_string(a[i]);
        const void *table = s[0] && s[1] && s[2] && s[0]->str.len == 4 ?
            aml_os_find_table(s[0]->str.data, s[1]->str.data, s[2]->str.data) : 0;
        for (int i = 0; i < 3; i++)
            aml_put(s[i]);
        int ok = table && aml_load_table(table, 0) == 0;
        r = aml_int(ok ? ONES : 0);
    }
    for (int i = 0; i < 6; i++)
        aml_put(a[i]);
    return r;
}

/* ---------------------------------------------------------- the opcodes */

static aml_obj *ext_op(struct ctx *c)
{
    uint8_t op = next(c);
    struct name nm;
    struct target t;
    uint64_t a = 0, b = 0;
    switch (op) {
    case 0x01: {                        /* Mutex */
        if (parse_name(c, &nm) < 0)
            return 0;
        aml_obj *m = aml_new(AML_MUTEX);
        if (m)
            m->mutex.sync = next(c) & 15;
        create(c, &nm, m);
        return 0;
    }
    case 0x02:                          /* Event */
        if (parse_name(c, &nm) < 0)
            return 0;
        create(c, &nm, aml_new(AML_EVENT));
        return 0;
    case 0x12: {                        /* CondRefOf */
        int r = parse_target(c, &t, 1);
        if (r < 0)
            return 0;
        aml_obj *ref = 0;
        if (r == 0 && t.kind == T_NODE)
            ref = new_ref(AML_REF_NODE, t.node, 0, 0, 0);
        else if (r == 0 && t.kind == T_REF)
            ref = aml_get(t.ref);
        else if (r == 0 && (t.kind == T_LOCAL || t.kind == T_ARG) && *t.slot)
            ref = slot_ref(c, t.slot);
        target_done(&t);
        struct target dst;
        if (parse_target(c, &dst, 0) < 0) {
            aml_put(ref);
            return 0;
        }
        if (ref)
            store(c, &dst, ref);
        target_done(&dst);
        aml_put(ref);
        return aml_int(ref ? ONES : 0);
    }
    case 0x13:                          /* CreateField */
        create_field_op(c, 0);
        return 0;
    case 0x1F:                          /* LoadTable */
        return load_table_op(c);
    case 0x20:                          /* Load */
        return load_op(c);
    case 0x21:                          /* Stall (microseconds) */
        if (operand_int(c, &a) == 0)
            aml_os_stall_us(a > 1000 ? 1000 : a);
        return 0;
    case 0x22:                          /* Sleep (milliseconds) */
        if (operand_int(c, &a) == 0)
            aml_os_sleep_ms(a > 10000 ? 10000 : a);
        return 0;
    case 0x23: {                        /* Acquire: Zero (got it) */
        if (parse_target(c, &t, 0) < 0)
            return 0;
        imm(c, 2);
        int got = 1;
        if (t.kind == T_NODE && aml_resolve(t.node) == aml_find(0, "\\_GL"))
            got = aml_os_global_lock(1);
        else if (t.kind == T_NODE && aml_resolve(t.node)->obj &&
                 aml_resolve(t.node)->obj->type == AML_MUTEX)
            aml_resolve(t.node)->obj->mutex.depth++;
        target_done(&t);
        return aml_int(got ? 0 : ONES);
    }
    case 0x24:                          /* Signal */
    case 0x26:                          /* Reset */
        if (parse_target(c, &t, 0) < 0)
            return 0;
        if (t.kind == T_NODE && aml_resolve(t.node)->obj &&
            aml_resolve(t.node)->obj->type == AML_EVENT) {
            aml_obj *e = aml_resolve(t.node)->obj;
            e->event.count = op == 0x24 ? e->event.count + 1 : 0;
        }
        target_done(&t);
        return 0;
    case 0x25: {                        /* Wait: Zero if signalled (never blocks here) */
        if (parse_target(c, &t, 0) < 0)
            return 0;
        operand_int(c, &a);
        int ok = 0;
        if (t.kind == T_NODE && aml_resolve(t.node)->obj &&
            aml_resolve(t.node)->obj->type == AML_EVENT && aml_resolve(t.node)->obj->event.count) {
            aml_resolve(t.node)->obj->event.count--;
            ok = 1;
        }
        target_done(&t);
        return aml_int(ok ? 0 : ONES);
    }
    case 0x27:                          /* Release */
        if (parse_target(c, &t, 0) < 0)
            return 0;
        if (t.kind == T_NODE && aml_resolve(t.node) == aml_find(0, "\\_GL"))
            aml_os_global_lock(0);
        else if (t.kind == T_NODE && aml_resolve(t.node)->obj &&
                 aml_resolve(t.node)->obj->type == AML_MUTEX &&
                 aml_resolve(t.node)->obj->mutex.depth)
            aml_resolve(t.node)->obj->mutex.depth--;
        target_done(&t);
        return 0;
    case 0x28: {                        /* FromBCD */
        if (operand_int(c, &a) < 0)
            return 0;
        uint64_t r = 0, m = 1;
        for (; a; a >>= 4, m *= 10)
            r += (a & 15) * m;
        return int_result(c, r);
    }
    case 0x29: {                        /* ToBCD */
        if (operand_int(c, &a) < 0)
            return 0;
        uint64_t r = 0;
        for (int sh = 0; a && sh < 64; a /= 10, sh += 4)
            r |= (a % 10) << sh;
        return int_result(c, r);
    }
    case 0x2A:                          /* Unload (the tables stay) */
        if (parse_target(c, &t, 0) < 0)
            return 0;
        target_done(&t);
        return 0;
    case 0x30:                          /* Revision: of this interpreter */
        return aml_int(0x20261115);
    case 0x31:                          /* Debug as an operand */
        return aml_new(AML_DEBUG);
    case 0x32:                          /* Fatal */
        a = next(c);
        b = imm(c, 4);
        operand_int(c, &a);
        aml_os_log("aml: Fatal(%#llx)\n", (unsigned long long)b);
        return 0;
    case 0x33:                          /* Timer */
        return aml_int(aml_os_ticks_100ns());
    case 0x80:                          /* OperationRegion */
        region_op(c);
        return 0;
    case 0x81:
        field_op(c, AML_FIELD_NORMAL);
        return 0;
    case 0x82:
        scope_op(c, AML_DEVICE);
        return 0;
    case 0x83:
        scope_op(c, AML_PROCESSOR);
        return 0;
    case 0x84:
        scope_op(c, AML_POWER_RES);
        return 0;
    case 0x85:
        scope_op(c, AML_THERMAL);
        return 0;
    case 0x86:
        field_op(c, AML_FIELD_INDEX);
        return 0;
    case 0x87:
        field_op(c, AML_FIELD_BANK);
        return 0;
    case 0x88:                          /* DataTableRegion */
        data_region_op(c);
        return 0;
    }
    c->p -= 2;
    return fail(c, "an unknown opcode (5B)");
}

/* two operands and a target: Add, And, ... */
static aml_obj *binop(struct ctx *c, uint8_t op)
{
    uint64_t a, b, r = 0;
    if (operand_int(c, &a) < 0 || operand_int(c, &b) < 0)
        return 0;
    switch (op) {
    case 0x72: r = a + b; break;
    case 0x74: r = a - b; break;
    case 0x77: r = a * b; break;
    case 0x79: r = b >= (aml_int64 ? 64u : 32u) ? 0 : a << b; break;
    case 0x7A: r = b >= 64 ? 0 : mask(a) >> b; break;
    case 0x7B: r = a & b; break;
    case 0x7C: r = ~(a & b); break;
    case 0x7D: r = a | b; break;
    case 0x7E: r = ~(a | b); break;
    case 0x7F: r = a ^ b; break;
    case 0x85:
        if (!b)
            return fail(c, "Mod by zero");
        r = a % b;
        break;
    }
    return int_result(c, r);
}

static aml_obj *call_by_name(struct ctx *c, aml_node *m)
{
    aml_obj *args[7] = { 0 };
    int n = m->obj->method.flags & 7;
    for (int i = 0; i < n; i++)
        if (!(args[i] = operand(c))) {
            for (int j = 0; j < i; j++)
                aml_put(args[j]);
            return 0;
        }
    aml_obj *r = call(c, m, args, n);
    for (int i = 0; i < n; i++)
        aml_put(args[i]);
    return r;
}

/* the interpreter recurses (terms in terms, methods in methods): what it
   may take of the stack, measured from where evaluation began, not
   counted in levels (a frame of eval is ~430 bytes: 48 methods deep, or a
   table's thousand nested Add()s, overflowed the 16 KiB kernel stack;
   0032). A method level is several frames (~1.5 KiB), so 8 KiB of the
   kernel stack was 5 levels: too few for firmware (_STA, _OSI chains).
   An evaluation from outside therefore runs on a stack of its own (x86-64
   and aarch64: aml_stack below), and the budget is that stack less a margin for the
   OS layer's calls. Sleep and Stall wait in place under the big lock, so
   no second evaluation from outside starts while one is on it. */
#if defined(__x86_64__) || defined(__aarch64__)
#define AML_OWN_STACK (64 * 1024)
#define AML_STACK_MAX (AML_OWN_STACK - 8192)
static uint8_t aml_stack[AML_OWN_STACK] __attribute__((aligned(16)));

long aml_on_stack(void *top, long (*fn)(void *), void *arg);   /* acpi/aml_stack.S */
#define on_stack aml_on_stack
#else
#define AML_STACK_MAX 8192
static long on_stack(void *top, long (*fn)(void *), void *arg)
{
    (void)top;
    return fn(arg);
}
#endif
static uintptr_t aml_sp0;
static int aml_entered;
static uint64_t aml_deadline;           /* (aml_os_ticks_100ns: the outer entry's start + MAX_EVAL) */
static unsigned aml_terms;

static int stack_left(void)
{
    uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
    return aml_sp0 && aml_sp0 > sp && aml_sp0 - sp > AML_STACK_MAX ? 0 : 1;
}

static aml_obj *eval(struct ctx *c)
{
    if (c->status != ST_OK)
        return 0;
    if (!stack_left())
        return fail(c, "terms nested too deep");
    if (!(++aml_terms & 1023) && aml_deadline && aml_os_ticks_100ns() > aml_deadline)
        return fail(c, "an evaluation that does not end");
    uint8_t op = next(c);
    if (c->status != ST_OK)
        return 0;
    struct target t;
    uint64_t a, b;
    aml_obj *o;
    switch (op) {
    case 0x00: return aml_int(0);
    case 0x01: return aml_int(1);
    case 0xFF: return aml_int(ONES);
    case 0x0A: return aml_int(imm(c, 1));
    case 0x0B: return aml_int(imm(c, 2));
    case 0x0C: return aml_int(imm(c, 4));
    case 0x0E: return aml_int(mask(imm(c, 8)));
    case 0x0D: return string_op(c);
    case 0x11: return buffer_op(c);
    case 0x12: return package_op(c, 0);
    case 0x13: return package_op(c, 1);
    case 0x5B: return ext_op(c);

    case 0x06: {                        /* Alias */
        struct name src, dst;
        if (parse_name(c, &src) < 0 || parse_name(c, &dst) < 0)
            return 0;
        aml_node *s = lookup(c->scope, &src);
        if (!s) {
            aml_os_log("aml: an alias of something not there\n");
            aml_stats.errors++;
            return 0;
        }
        aml_node *n = create(c, &dst, 0);
        if (n)
            n->alias = s;
        return 0;
    }
    case 0x08: {                        /* Name */
        struct name nm;
        if (parse_name(c, &nm) < 0)
            return 0;
        o = operand(c);
        if (o) {
            aml_obj *v = o->type == AML_REFERENCE || o->type == AML_NAMEREF ? aml_get(o) : copy_obj(o);
            aml_put(o);
            create(c, &nm, v);
        }
        return 0;
    }
    case 0x10:                          /* Scope */
        scope_op(c, -1);
        return 0;
    case 0x14:                          /* Method */
        method_op(c);
        return 0;
    case 0x15: {                        /* External: nothing to do */
        struct name nm;
        parse_name(c, &nm);
        next(c);
        next(c);
        return 0;
    }

    case 0x60: case 0x61: case 0x62: case 0x63:
    case 0x64: case 0x65: case 0x66: case 0x67:
    case 0x68: case 0x69: case 0x6A: case 0x6B:
    case 0x6C: case 0x6D: case 0x6E: {
        if (!c->f)
            return fail(c, "a local or argument outside a method");
        aml_obj *v = op <= 0x67 ? c->f->local[op - 0x60] : c->f->arg[op - 0x68];
        if (!v)
            return fail(c, op <= 0x67 ? "a local not set" : "an argument not given");
        return aml_get(v);
    }

    case 0x70:                          /* Store */
        o = operand(c);
        if (!o)
            return 0;
        if (parse_target(c, &t, 0) < 0) {
            aml_put(o);
            return 0;
        }
        return result(c, &t, o);
    case 0x71:                          /* RefOf */
        if (parse_target(c, &t, 0) < 0)
            return 0;
        if (t.kind == T_NODE)
            o = new_ref(AML_REF_NODE, t.node, 0, 0, 0);
        else if (t.kind == T_REF)
            o = aml_get(t.ref);
        else if (t.kind == T_LOCAL || t.kind == T_ARG)
            o = slot_ref(c, t.slot);
        else
            o = fail(c, "RefOf of nothing");
        target_done(&t);
        return o;
    case 0x72: case 0x74: case 0x77: case 0x79: case 0x7A: case 0x7B:
    case 0x7C: case 0x7D: case 0x7E: case 0x7F: case 0x85:
        return binop(c, op);
    case 0x73:
        return concat(c);
    case 0x84:
        return concat_res(c);
    case 0x75:                          /* Increment */
    case 0x76: {                        /* Decrement */
        if (parse_target(c, &t, 0) < 0)
            return 0;
        aml_obj *v = target_value(c, &t);
        if (!v || aml_to_int(v, &a) < 0) {
            aml_put(v);
            target_done(&t);
            return fail(c, "Increment of something not an integer");
        }
        aml_put(v);
        return result(c, &t, aml_int(mask(op == 0x75 ? a + 1 : a - 1)));
    }
    case 0x78: {                        /* Divide: remainder, then quotient */
        if (operand_int(c, &a) < 0 || operand_int(c, &b) < 0)
            return 0;
        if (!b)
            return fail(c, "Divide by zero");
        struct target rem;
        if (parse_target(c, &rem, 0) < 0)
            return 0;
        aml_obj *r = aml_int(a % b);
        result(c, &rem, r);
        aml_put(r);
        return int_result(c, a / b);
    }
    case 0x80:                          /* Not */
        if (operand_int(c, &a) < 0)
            return 0;
        return int_result(c, ~a);
    case 0x81:                          /* FindSetLeftBit: 1-based, 0 for none */
    case 0x82: {                        /* FindSetRightBit */
        if (operand_int(c, &a) < 0)
            return 0;
        a = mask(a);
        uint64_t n = 0;
        if (a) {
            if (op == 0x81)
                for (n = 64; !(a >> (n - 1) & 1); n--)
                    ;
            else
                for (n = 1; !(a >> (n - 1) & 1); n++)
                    ;
        }
        return int_result(c, n);
    }
    case 0x83: {                        /* DerefOf */
        o = operand(c);
        if (!o)
            return 0;
        aml_obj *r;
        if (o->type == AML_STRING) {    /* a path */
            aml_node *n = aml_find(c->scope, o->str.data);
            r = n ? node_value(c, n) : fail(c, "DerefOf a name not there");
        } else if (o->type == AML_REFERENCE) {
            r = aml_deref(o);
        } else
            r = aml_get(o);
        aml_put(o);
        return r;
    }
    case 0x86: {                        /* Notify */
        if (parse_target(c, &t, 0) < 0)
            return 0;
        if (operand_int(c, &a) == 0 && t.kind == T_NODE && notify_fn)
            notify_fn(aml_resolve(t.node), a);
        target_done(&t);
        return 0;
    }
    case 0x87: {                        /* SizeOf */
        if (parse_target(c, &t, 0) < 0)
            return 0;
        aml_obj *v = target_value(c, &t);
        target_done(&t);
        aml_obj *d = v ? aml_deref(v) : 0;
        aml_put(v);
        if (!d)
            return 0;
        uint64_t n = d->type == AML_STRING ? d->str.len : d->type == AML_BUFFER ? d->buf.len :
                     d->type == AML_PACKAGE ? d->pkg.n : ~0ULL;
        aml_put(d);
        return n == ~0ULL ? fail(c, "SizeOf something without a size") : aml_int(n);
    }
    case 0x88:
        return index_op(c);
    case 0x89:
        return match_op(c);
    case 0x8A: create_field_op(c, 32); return 0;
    case 0x8B: create_field_op(c, 16); return 0;
    case 0x8C: create_field_op(c, 8); return 0;
    case 0x8D: create_field_op(c, 1); return 0;
    case 0x8F: create_field_op(c, 64); return 0;
    case 0x8E: {                        /* ObjectType */
        int r = parse_target(c, &t, 0);
        if (r < 0)
            return 0;
        int type = AML_UNINIT;
        if (t.kind == T_NODE) {
            aml_node *n = aml_resolve(t.node);
            type = n->obj ? n->obj->type : AML_DEVICE;
        } else if (t.kind == T_DEBUG)
            type = AML_DEBUG;
        else {
            aml_obj *v = target_value(c, &t), *d = v ? aml_deref(v) : 0;
            type = d ? d->type : AML_UNINIT;
            if (d && d->type == AML_REFERENCE && d->ref.kind == AML_REF_NODE)
                type = aml_resolve(d->ref.node)->obj ? aml_resolve(d->ref.node)->obj->type : AML_DEVICE;
            aml_put(v);
            aml_put(d);
            c->status = c->status == ST_ERROR ? ST_ERROR : ST_OK;
        }
        target_done(&t);
        return aml_int(type > AML_DEBUG ? 0 : (uint64_t)type);
    }
    case 0x90:                          /* LAnd */
    case 0x91:                          /* LOr */
        if (operand_int(c, &a) < 0 || operand_int(c, &b) < 0)
            return 0;
        return aml_int((op == 0x90 ? a && b : a || b) ? ONES : 0);
    case 0x92:                          /* LNot (LNotEqual and the like are LNot of a comparison) */
        if (operand_int(c, &a) < 0)
            return 0;
        return aml_int(a ? 0 : ONES);
    case 0x93: return logic_cmp(c, 0);  /* LEqual */
    case 0x94: return logic_cmp(c, 1);  /* LGreater */
    case 0x95: return logic_cmp(c, 2);  /* LLess */
    case 0x96: case 0x97: case 0x98: case 0x9C:
        return to_text_op(c, op);
    case 0x99:
        return to_integer_op(c);
    case 0x9D: {                        /* CopyObject: no conversion */
        o = operand(c);
        if (!o)
            return 0;
        if (parse_target(c, &t, 0) < 0) {
            aml_put(o);
            return 0;
        }
        aml_obj *v = o->type == AML_REFERENCE ? aml_get(o) : copy_obj(o);
        if (t.kind == T_NODE) {
            aml_node *n = aml_resolve(t.node);
            aml_put(n->obj);
            n->obj = v;
        } else if (t.kind == T_LOCAL || t.kind == T_ARG) {
            aml_put(*t.slot);
            *t.slot = v;
        } else {
            store(c, &t, v);
            aml_put(v);
        }
        target_done(&t);
        return o;
    }
    case 0x9E:
        return mid_op(c);
    case 0x9F:                          /* Continue */
        c->status = ST_CONTINUE;
        return 0;
    case 0xA0: {                        /* If, and an Else after it */
        const uint8_t *end = pkg_end(c);
        if (!end || operand_int(c, &a) < 0)
            return 0;
        if (a) {
            exec_list(c, end);
            if (c->status == ST_ERROR)
                return 0;
            c->p = end;
            if (more(c, 1) && *c->p == 0xA1) {
                c->p++;
                const uint8_t *eend = pkg_end(c);
                if (eend)
                    c->p = eend;
            }
        } else {
            c->p = end;
            if (more(c, 1) && *c->p == 0xA1) {
                c->p++;
                const uint8_t *eend = pkg_end(c);
                if (eend) {
                    exec_list(c, eend);
                    if (c->status != ST_ERROR)
                        c->p = eend;
                }
            }
        }
        return 0;
    }
    case 0xA1: {                        /* an Else without its If: skipped */
        const uint8_t *end = pkg_end(c);
        if (end)
            c->p = end;
        return 0;
    }
    case 0xA2: {                        /* While */
        const uint8_t *end = pkg_end(c), *pred = c->p;
        uint64_t t0 = aml_os_ticks_100ns();
        if (!end)
            return 0;
        for (;;) {
            c->p = pred;
            if (operand_int(c, &a) < 0)
                return 0;
            if (!a)
                break;
            exec_list(c, end);
            if (c->status == ST_BREAK) {
                c->status = ST_OK;
                break;
            }
            if (c->status == ST_CONTINUE)
                c->status = ST_OK;
            if (c->status != ST_OK)
                return 0;
            if (aml_os_ticks_100ns() - t0 > MAX_LOOP_100NS)
                return fail(c, "a While loop that does not end");
        }
        c->p = end;
        return 0;
    }
    case 0xA3:                          /* Noop */
    case 0xCC:                          /* BreakPoint */
        return 0;
    case 0xA4:                          /* Return */
        o = operand(c);
        if (!o)
            return 0;
        aml_put(c->ret);
        c->ret = o;
        c->status = ST_RETURN;
        return 0;
    case 0xA5:                          /* Break */
        c->status = ST_BREAK;
        return 0;
    }

    if (is_name_start(op)) {            /* a name: its value, or a method's call */
        c->p--;
        struct name nm;
        if (parse_name(c, &nm) < 0)
            return 0;
        aml_node *n = aml_resolve(lookup(c->scope, &nm));
        if (!n) {
            char text[80], msg[100];
            name_text(&nm, text, sizeof text);
            memcpy(msg, "no object ", 10);
            memcpy(msg + 10, text, strlen(text) + 1);
            return fail(c, msg);
        }
        if (n->obj && n->obj->type == AML_METHOD)
            return call_by_name(c, n);
        return node_value(c, n);
    }
    c->p--;
    char msg[40] = "an unknown opcode xx";
    put_hex(msg + 18, op, 2);
    return fail(c, msg);
}

/* a TermList up to end: each term in turn, results dropped */
static void exec_list(struct ctx *c, const uint8_t *end)
{
    const uint8_t *saved = c->end;
    c->end = end;
    while (c->p < end && c->status == ST_OK) {
        aml_obj *o = eval(c);
        aml_put(o);
        if (c->status == ST_ERROR && !c->f) {
            /* a table's code: past the bad term to the end of its scope */
            c->status = ST_OK;
            c->p = end;
        }
    }
    c->end = saved;
}

/* the method's end: its locals, args and nodes go (a reference into the
   frame keeps the frame itself, its slots empty: Uninitialized) */
static void frame_done(struct frame *f)
{
    for (int i = 0; i < 8; i++) {
        aml_obj *o = f->local[i];
        f->local[i] = 0;
        aml_put(o);
    }
    for (int i = 0; i < 7; i++) {
        aml_obj *o = f->arg[i];
        f->arg[i] = 0;
        aml_put(o);
    }
    for (uint32_t i = f->ntemps; i-- > 0;)
        free_node(f->temps[i]);
    aml_os_free(f->temps);
    f->temps = 0, f->ntemps = 0;
    f->done = 1;
}

static void frame_free(void *fp)
{
    struct frame *f = fp;
    for (int i = 0; i < 8; i++)
        aml_put(f->local[i]);           /* (stored into through a reference after the end) */
    for (int i = 0; i < 7; i++)
        aml_put(f->arg[i]);
    aml_os_free(f);
}

static void frame_drop(void *fp)
{
    struct frame *f = fp;
    if (f && !--f->refs && f->done)
        frame_free(f);
}

static aml_obj *call(struct ctx *c, aml_node *m, aml_obj **args, int nargs)
{
    aml_obj *mo = m->obj;
    if (mo->method.native) {
        aml_obj *r = mo->method.native(args, nargs);
        return r ? r : aml_int(0);
    }
    if (depth_now >= MAX_DEPTH)
        return c ? fail(c, "methods nested too deep") : 0;
    struct frame *f = aml_os_alloc(sizeof *f);
    if (!f)
        return c ? fail(c, "out of memory") : 0;
    for (int i = 0; i < nargs && i < 7; i++)
        f->arg[i] = aml_get(args[i]);
    struct ctx mc;
    memset(&mc, 0, sizeof mc);
    mc.p = mo->method.code;
    mc.end = mo->method.end;
    mc.base = mo->method.code;
    mc.scope = m;
    mc.f = f;
    if (++depth_now > (int)aml_stats.max_depth)
        aml_stats.max_depth = (uint32_t)depth_now;
    exec_list(&mc, mo->method.end);
    depth_now--;
    aml_obj *r = 0;
    if (mc.status == ST_ERROR) {
        aml_put(mc.ret);
        if (c)
            c->status = ST_ERROR;       /* (the cause is logged already) */
    } else
        r = mc.ret ? mc.ret : aml_int(0);
    f->refs++;                          /* (the result may hold it too: settled below) */
    frame_done(f);
    frame_drop(f);
    return r;
}

/* ============================================================== the API */

static int aml_eval_1(aml_node *node, aml_obj **args, int nargs, aml_obj **out)
{
    *out = 0;
    node = aml_resolve(node);
    if (!node)
        return -2;
    aml_obj *o = node->obj;
    if (o && o->type == AML_METHOD) {
        *out = call(0, node, args, nargs);
        return *out ? 0 : -1;
    }
    if (!o) {
        *out = new_ref(AML_REF_NODE, node, 0, 0, 0);
        return *out ? 0 : -1;
    }
    *out = o->type == AML_FIELD_UNIT ? field_read(o) :
           o->type == AML_BUFFER_FIELD ? bfield_read(o) : aml_get(o);
    return *out ? 0 : -1;
}

/* (each entry from outside records where the stack stood: the budget's start) */
struct entry {
    aml_node *node;
    aml_obj **args, **out;
    int nargs;
    const struct acpi_header *h;
    aml_node **handle;
};

static long eval_entry(void *a)
{
    struct entry *e = a;
    aml_sp0 = (uintptr_t)__builtin_frame_address(0);
    return e->h ? load_table_1(e->h, e->handle) : aml_eval_1(e->node, e->args, e->nargs, e->out);
}

/* an entry from outside: on the AML stack, with the time budget; a nested
   one (a Load, a notify handler's evaluation) where it is */
static int enter(struct entry *e)
{
    if (aml_entered++) {
        int r = e->h ? load_table_1(e->h, e->handle) : aml_eval_1(e->node, e->args, e->nargs, e->out);
        aml_entered--;
        return r;
    }
    aml_deadline = aml_os_ticks_100ns() + MAX_EVAL_100NS;
#ifdef AML_OWN_STACK
    int r = (int)on_stack(aml_stack + sizeof aml_stack, eval_entry, e);
#else
    int r = (int)on_stack(0, eval_entry, e);
#endif
    aml_entered = 0, aml_sp0 = 0, aml_deadline = 0;
    return r;
}

int aml_eval(aml_node *node, aml_obj **args, int nargs, aml_obj **out)
{
    struct entry e = { node, args, out, nargs, 0, 0 };
    return enter(&e);
}

int aml_eval_path(aml_node *scope, const char *path, aml_obj **args, int nargs, aml_obj **out)
{
    aml_node *n = aml_find(scope ? scope : aml_root, path);
    if (!n) {
        *out = 0;
        return -2;
    }
    return aml_eval(n, args, nargs, out);
}

int aml_eval_int(aml_node *scope, const char *path, uint64_t *v)
{
    aml_obj *o;
    int r = aml_eval_path(scope, path, 0, 0, &o);
    if (r < 0)
        return r;
    r = aml_to_int(o, v);
    aml_put(o);
    return r;
}

uint32_t aml_sta(aml_node *dev)
{
    aml_node *n = aml_find(dev, "_STA");
    uint64_t v;
    if (!n || n->parent != dev)
        return 0x0F;
    if (aml_eval_int(dev, "_STA", &v) < 0)
        return 0;
    return (uint32_t)v;
}

int aml_add_native(const char *path, int nargs, aml_native_fn fn)
{
    const char *last = path;
    for (const char *p = path; *p; p++)
        if (*p == '.' || *p == '\\')
            last = p + 1;
    char parent[64];
    size_t k = (size_t)(last - path);
    if (k >= sizeof parent)
        return -1;
    memcpy(parent, path, k);
    if (k && parent[k - 1] == '.')
        k--;
    parent[k] = 0;
    aml_node *s = k ? aml_find(aml_root, parent) : aml_root;
    if (!s || !*last)
        return -1;
    uint8_t seg[4] = { '_', '_', '_', '_' };
    for (int i = 0; i < 4 && last[i]; i++)
        seg[i] = (uint8_t)last[i];
    aml_obj *m = aml_new(AML_METHOD);
    if (!m)
        return -1;
    m->method.flags = (uint8_t)(nargs & 7);
    m->method.native = fn;
    aml_node *n = child_of(s, seg_of(seg));
    if (n) {
        aml_put(n->obj);
        n->obj = m;
        return 0;
    }
    n = new_node(s, seg_of(seg));
    if (!n) {
        aml_put(m);
        return -1;
    }
    n->obj = m;
    return 0;
}

/* _OSI: the interfaces Rainyday answers yes to are Windows's, as firmware
   tests for them (and its Linux paths are the less tested ones) */
static aml_obj *osi(aml_obj **args, int nargs)
{
    static const char *const yes[] = {
        "Windows 2000", "Windows 2001", "Windows 2001 SP1", "Windows 2001.1",
        "Windows 2001 SP2", "Windows 2001.1 SP1", "Windows 2006", "Windows 2006.1",
        "Windows 2006 SP1", "Windows 2006 SP2", "Windows 2009", "Windows 2012",
        "Windows 2013", "Windows 2015", "Windows 2016", "Windows 2017",
        "Windows 2017.2", "Windows 2018", "Windows 2018.2", "Windows 2019",
        "Windows 2020", "Windows 2021", "Windows 2022",
        "Module Device", "Processor Device", "3.0 Thermal Model",
        "3.0 _SCP Extensions", "Extended Address Space Descriptor",
        "Processor Aggregator Device",
    };
    aml_obj *s = nargs ? aml_deref(args[0]) : 0;
    int r = 0;
    for (size_t i = 0; s && s->type == AML_STRING && i < sizeof yes / sizeof yes[0]; i++)
        if (strcmp(s->str.data, yes[i]) == 0)
            r = 1;
    aml_put(s);
    return aml_int(r ? ONES : 0);
}

int aml_init(void)
{
    if (aml_root)
        return 0;
    aml_root = new_node(0, seg_of((const uint8_t *)"\\___"));
    if (!aml_root)
        return -1;
    static const char *const scopes[] = { "_GPE", "_PR_", "_SB_", "_SI_", "_TZ_" };
    for (size_t i = 0; i < sizeof scopes / sizeof scopes[0]; i++) {
        aml_node *n = new_node(aml_root, seg_of((const uint8_t *)scopes[i]));
        if (n && (i == 2 || i == 3))
            n->obj = aml_new(AML_DEVICE);
    }
    aml_node *n = new_node(aml_root, seg_of((const uint8_t *)"_OS_"));
    if (n)
        n->obj = aml_string("Microsoft Windows NT", 20);
    if ((n = new_node(aml_root, seg_of((const uint8_t *)"_REV"))))
        n->obj = aml_int(2);
    if ((n = new_node(aml_root, seg_of((const uint8_t *)"_GL_"))))
        n->obj = aml_new(AML_MUTEX);
    return aml_add_native("\\_OSI", 1, osi);
}

static int load_table(const void *table, uint64_t max, aml_node **handle);

int aml_load_table(const void *table, aml_node **handle)
{
    return load_table(table, ~0ULL, handle);
}

/* max: the bytes there are (a Load from a buffer: its length; the header's
   own length is the table's word, 0032) */
static int load_table(const void *table, uint64_t max, aml_node **handle)
{
    const struct acpi_header *h = table;
    if (aml_init() < 0)
        return -1;
    if (h->length < sizeof *h || h->length > max)
        return -1;
    struct entry e = { 0, 0, 0, 0, h, handle };
    return enter(&e);
}

static int load_table_1(const struct acpi_header *h, aml_node **handle)
{
    const void *table = h;
    /* the bytes must stay: methods run from them. A table loaded from a
       buffer is copied. */
    uint8_t *copy = aml_os_alloc(h->length);
    if (!copy)
        return -1;
    memcpy(copy, table, h->length);
    h = (const struct acpi_header *)copy;
    if (memcmp(h->sig, "DSDT", 4) == 0)
        aml_int64 = h->revision >= 2;
    struct ctx c;
    memset(&c, 0, sizeof c);
    c.p = copy + sizeof *h;
    c.end = copy + h->length;
    c.base = copy;
    c.scope = aml_root;
    exec_list(&c, c.end);
    aml_stats.tables++;
    if (handle)
        *handle = aml_root;
    return 0;
}

/* _REG(space, 1): in every device that declares a region of the space */
struct reg_walk { int space; aml_node *last; };

static int reg_one(aml_node *n, void *arg)
{
    struct reg_walk *w = arg;
    aml_obj *o = n->obj;
    if (!o || o->type != AML_REGION || o->region.space != w->space)
        return 0;
    aml_node *dev = o->region.node;
    if (dev == w->last)
        return 0;
    w->last = dev;
    aml_node *reg = aml_find(dev, "_REG");
    if (!reg || reg->parent != dev)
        return 0;
    aml_obj *args[2] = { aml_int((uint64_t)w->space), aml_int(1) }, *r = 0;
    if (args[0] && args[1])
        aml_eval(reg, args, 2, &r);
    aml_put(r);
    aml_put(args[0]);
    aml_put(args[1]);
    return 0;
}

void aml_run_reg(int space)
{
    struct reg_walk w = { space, 0 };
    aml_walk(0, reg_one, &w);
}
