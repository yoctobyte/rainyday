/* NOT: the registry (ticket 0084). One tree of keys in NOT's memory,
   kept in text files in Wine's registry format (the format borrowed,
   not the code: Wine's files and tools read them, and a person can):
   $NOT_REG (default /var/lib/not)/machine.reg holds \Registry\Machine,
   user.reg \Registry\User. The first ones come from ReactOS's own hive
   sources (tools/ros-reg.py). A change is written back about a second
   later (reg_tick, from NOT's loop), or at once on NtFlushKey; volatile
   keys are never written.

   Names are kept as given (UTF-8 here) and found case-insensitively;
   subkeys are kept sorted (enumeration in name order, as NT's); value
   data is kept as NT has it (strings: UTF-16, as written). A handle
   holds its key's full path; a key deleted under a handle: the handle
   finds nothing (STATUS_KEY_DELETED). Not here (yet): security,
   symbolic links but NOT's own CurrentControlSet (to ControlSet00N, as Select's Current says), change
   notifications (accepted, never signaled), transactions. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "not.h"

#define STATUS_KEY_DELETED      0xC000017Cu
#define STATUS_CANNOT_DELETE    0xC0000121u
#define REG_OPTION_VOLATILE     1
#define REG_SZ 1
#define REG_EXPAND_SZ 2
#define REG_BINARY 3
#define REG_DWORD 4
#define REG_MULTI_SZ 7

struct rval {
    struct rval *next;
    char *name;                         /* "": the default value */
    uint32_t type, len;
    uint8_t *data;
};

struct rkey {
    struct rkey *next, *sub, *parent;   /* siblings (sorted), children, parent */
    char *name;
    struct rval *vals;                  /* in the order set */
    uint64_t mtime;                     /* NT time */
    int vol;                            /* volatile: not written out */
    struct rkey *link;                  /* a link (volatile, NOT's own): its target, walked to instead */
};

static struct rkey root = { .name = "REGISTRY" };
static int dirty;                       /* 1 machine, 2 user */
static uint64_t dirty_since;

static uint64_t nt_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 10000000 + (uint64_t)ts.tv_nsec / 100 + 116444736000000000ull;
}

/* ---- the tree ---- */

static struct rkey *child(struct rkey *k, const char *name, size_t n)
{
    for (struct rkey *s = k->sub; s; s = s->next)
        if (strlen(s->name) == n && !strncasecmp(s->name, name, n))
            return s;
    return 0;
}

static struct rkey *add_child(struct rkey *k, const char *name, size_t n, int vol)
{
    struct rkey *s = calloc(1, sizeof *s);
    if (!s || !(s->name = strndup(name, n))) {
        free(s);
        return 0;
    }
    s->parent = k;
    s->vol = vol || k->vol;
    s->mtime = nt_now();
    struct rkey **p = &k->sub;
    while (*p && strcasecmp((*p)->name, s->name) < 0)
        p = &(*p)->next;
    s->next = *p;
    *p = s;
    return s;
}

/* the hive (1 machine, 2 user) a key is in; 0: neither */
static int hive_of(struct rkey *k)
{
    while (k && k->parent != &root)
        k = k->parent;
    return !k ? 0 : !strcasecmp(k->name, "Machine") ? 1 : !strcasecmp(k->name, "User") ? 2 : 0;
}

static void changed(struct rkey *k)
{
    k->mtime = nt_now();
    if (k->vol)
        return;
    if (!dirty)
        dirty_since = k->mtime;
    dirty |= hive_of(k);
}

/* a path (\Registry\..., or from the root's children on) to its key;
   create: the last part made if missing (*made set), the parents must be there
   (all: every missing part made: loading) */
static struct rkey *walk(const char *path, int create, int vol, int *made)
{
    const char *p = path;
    struct rkey *k = &root;
    if (made)
        *made = 0;
    while (*p == '\\')
        p++;
    if (!strncasecmp(p, "Registry", 8) && (p[8] == '\\' || !p[8]))
        p += 8;
    else if (create != 2)
        return 0;                       /* (an NT path: \Registry first) */
    for (;;) {
        while (*p == '\\')
            p++;
        if (!*p)
            return k;
        const char *e = strchr(p, '\\');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        struct rkey *s = child(k, p, n);
        if (s && s->link)
            s = s->link;
        if (!s) {
            int last = !e || !e[strspn(e, "\\")];
            if (!create || (create == 1 && !last))
                return 0;
            if (k == &root && create == 1)
                return 0;               /* (no new hives) */
            s = add_child(k, p, n, vol);
            if (!s)
                return 0;
            if (made)
                *made = 1;
        }
        k = s;
        p += n;
    }
}

static struct rval *value(struct rkey *k, const char *name)
{
    for (struct rval *v = k->vals; v; v = v->next)
        if (!strcasecmp(v->name, name))
            return v;
    return 0;
}

static int set_value(struct rkey *k, const char *name, uint32_t type, const void *data, uint32_t len)
{
    struct rval *v = value(k, name);
    uint8_t *d = malloc(len ? len : 1);
    if (!d)
        return -1;
    memcpy(d, data, len);
    if (!v) {
        v = calloc(1, sizeof *v);
        if (!v || !(v->name = strdup(name))) {
            free(v);
            free(d);
            return -1;
        }
        struct rval **e = &k->vals;
        while (*e)
            e = &(*e)->next;
        *e = v;
    }
    free(v->data);
    v->data = d;
    v->len = len;
    v->type = type;
    return 0;
}

static void free_key(struct rkey *k)
{
    while (k->vals) {
        struct rval *v = k->vals;
        k->vals = v->next;
        free(v->name);
        free(v->data);
        free(v);
    }
    free(k->name);
    free(k);
}

/* ---- the files (Wine's format) ---- */

static const char *reg_dir(void)
{
    return getenv("NOT_REG") ? getenv("NOT_REG") : "/var/lib/not";
}

static void put_utf8(uint32_t ch, char **o)
{
    char *p = *o;
    if (ch < 0x80) *p++ = (char)ch;
    else if (ch < 0x800) { *p++ = (char)(0xC0 | ch >> 6); *p++ = (char)(0x80 | (ch & 0x3F)); }
    else { *p++ = (char)(0xE0 | ch >> 12); *p++ = (char)(0x80 | (ch >> 6 & 0x3F)); *p++ = (char)(0x80 | (ch & 0x3F)); }
    *o = p;
}

/* a quoted string at *s (after its quote) to UTF-16 (n16: units) or UTF-8; *s after the closing quote */
static int unquote(char **s, uint16_t *w, size_t max16, size_t *n16, char *u8, size_t max8)
{
    char *p = *s;
    size_t n = 0;
    char *o = u8;
    while (*p && *p != '"') {
        uint32_t ch;
        if (*p == '\\') {
            p++;
            switch (*p) {
            case 'n': ch = '\n'; p++; break;
            case 'r': ch = '\r'; p++; break;
            case 't': ch = '\t'; p++; break;
            case '0': ch = 0; p++; break;
            case 'x': {
                char *e;
                ch = (uint32_t)strtoul(p + 1, &e, 16);
                p = e;
                break;
            }
            default: ch = (unsigned char)*p++; break;
            }
        } else {                        /* (UTF-8 in the file too) */
            ch = (unsigned char)*p++;
            if (ch >= 0xC0) {
                int more = ch >= 0xF0 ? 3 : ch >= 0xE0 ? 2 : 1;
                ch &= 0x3F >> more;
                while (more-- && (*p & 0xC0) == 0x80)
                    ch = ch << 6 | ((unsigned char)*p++ & 0x3F);
            }
        }
        if (w) {
            if (n + 2 >= max16)
                return -1;
            if (ch >= 0x10000) {
                ch -= 0x10000;
                w[n++] = (uint16_t)(0xD800 | ch >> 10);
                w[n++] = (uint16_t)(0xDC00 | (ch & 0x3FF));
            } else {
                w[n++] = (uint16_t)ch;
            }
        } else {
            if ((size_t)(o - u8) + 4 >= max8)
                return -1;
            put_utf8(ch, &o);
        }
    }
    if (*p != '"')
        return -1;
    *s = p + 1;
    if (n16)
        *n16 = n;
    if (u8)
        *o = 0;
    return 0;
}

static void load_file(const char *file, const char *top)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", reg_dir(), file);
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "not: registry %s: %s (it starts empty)\n", path, strerror(errno));
        return;
    }
    char *line = 0, *buf = 0;
    size_t cap = 0, bcap = 0;
    ssize_t len;
    struct rkey *k = 0;
    int keys = 0, bad = 0;
    uint16_t *w = malloc(65536 * 2);
    uint8_t *data = malloc(262144);
    char *name = malloc(4096);
    while (w && data && name && (len = getline(&line, &cap, f)) >= 0) {
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = 0;
        /* a continued line: hex data ending in '\' */
        size_t blen = (size_t)len;
        if (blen + 1 > bcap) {
            bcap = blen + 4096;
            buf = realloc(buf, bcap);
        }
        strcpy(buf, line);
        while (blen && buf[blen - 1] == '\\' && (len = getline(&line, &cap, f)) >= 0) {
            buf[--blen] = 0;
            while (len && (line[len - 1] == '\n' || line[len - 1] == '\r'))
                line[--len] = 0;
            char *l = line + strspn(line, " \t");
            size_t ll = strlen(l);
            if (blen + ll + 1 > bcap) {
                bcap = blen + ll + 4096;
                buf = realloc(buf, bcap);
            }
            strcpy(buf + blen, l);
            blen += ll;
        }
        char *p = buf;
        if (*p == '[') {                /* [key\\path] time */
            char *e = p + 1, *o = name;
            while (*e && *e != ']' && o - name < 4000) {
                if (*e == '\\' && e[1] == '\\')
                    e++;
                *o++ = *e++;
            }
            *o = 0;
            char full[4200];
            snprintf(full, sizeof full, "\\Registry\\%s\\%s", top, name);
            k = walk(full, 2, 0, 0);
            keys++;
            continue;
        }
        if (!k || (*p != '"' && *p != '@'))
            continue;                   /* (comments, #arch, blank) */
        if (*p == '@') {
            name[0] = 0;
            p++;
        } else {
            p++;
            if (unquote(&p, 0, 0, 0, name, 4096)) {
                bad++;
                continue;
            }
        }
        if (*p++ != '=') {
            bad++;
            continue;
        }
        uint32_t type, dlen = 0;
        if (*p == '"' || !strncmp(p, "str(", 4)) {
            type = REG_SZ;
            if (*p == 's') {
                type = (uint32_t)strtoul(p + 4, &p, 16);
                p += 2;                 /* "):" */
            }
            if (*p++ != '"') {
                bad++;
                continue;
            }
            size_t n16;
            if (unquote(&p, w, 65536, &n16, 0, 0)) {
                bad++;
                continue;
            }
            w[n16++] = 0;
            dlen = (uint32_t)n16 * 2;
            memcpy(data, w, dlen);
        } else if (!strncmp(p, "dword:", 6)) {
            type = REG_DWORD;
            uint32_t d = (uint32_t)strtoul(p + 6, 0, 16);
            memcpy(data, &d, 4);
            dlen = 4;
        } else if (!strncmp(p, "hex", 3)) {
            type = REG_BINARY;
            p += 3;
            if (*p == '(')
                type = (uint32_t)strtoul(p + 1, &p, 16), p++;
            if (*p++ != ':') {
                bad++;
                continue;
            }
            while (*p && dlen < 262144) {
                char *e;
                unsigned long b = strtoul(p, &e, 16);
                if (e == p)
                    break;
                data[dlen++] = (uint8_t)b;
                p = e + (*e == ',');
            }
        } else {
            bad++;
            continue;
        }
        set_value(k, name, type, data, dlen);
    }
    free(line);
    free(buf);
    free(w);
    free(data);
    free(name);
    fclose(f);
    if (verbose || bad)
        fprintf(stderr, "not: registry %s: %d keys%s%d lines not understood\n", path, keys, bad ? ", " : " (", bad);
}

static void put_str(FILE *f, const char *s)     /* a name (UTF-8), escaped */
{
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '\\' || *p == '"')
            fprintf(f, "\\%c", *p);
        else if (*p == '\n')
            fputs("\\n", f);
        else
            fputc(*p, f);
    }
}

static void put_wstr(FILE *f, const uint16_t *w, size_t n)     /* UTF-16 data, escaped */
{
    for (size_t i = 0; i < n; i++) {
        uint16_t c = w[i];
        if (c == '\\' || c == '"')
            fprintf(f, "\\%c", c);
        else if (c == '\n')
            fputs("\\n", f);
        else if (c == '\r')
            fputs("\\r", f);
        else if (c == '\t')
            fputs("\\t", f);
        else if (c == 0)
            fputs("\\0", f);
        else if (c >= 0x20 && c < 0x7F)
            fputc(c, f);
        else
            fprintf(f, "\\x%04x", c);
    }
}

static void save_key(FILE *f, struct rkey *k, char *path, size_t at)
{
    if (k->vol)
        return;
    size_t here = at;
    if (at) {                           /* (the hive's own key: no line) */
        fputs("\n[", f);
        put_str(f, path);
        fprintf(f, "] %llu\n", (unsigned long long)((k->mtime - 116444736000000000ull) / 10000000));
    }
    for (struct rval *v = k->vals; v; v = v->next) {
        if (!*v->name)
            fputc('@', f);
        else {
            fputc('"', f);
            put_str(f, v->name);
            fputc('"', f);
        }
        fputc('=', f);
        const uint16_t *w = (const uint16_t *)v->data;
        size_t n = v->len / 2;
        int str = (v->type == REG_SZ || v->type == REG_EXPAND_SZ || v->type == REG_MULTI_SZ) &&
                  !(v->len & 1) && n && !w[n - 1];
        if (str) {
            int plain = v->type == REG_SZ;
            for (size_t i = 0; plain && i + 1 < n; i++)
                if (!w[i])
                    plain = 0;          /* (an inner null: kept, as str(1)) */
            if (plain)
                fputc('"', f);
            else
                fprintf(f, "str(%x):\"", v->type);
            put_wstr(f, w, n - 1);
            fputs("\"\n", f);
        } else if (v->type == REG_DWORD && v->len == 4) {
            uint32_t d;
            memcpy(&d, v->data, 4);
            fprintf(f, "dword:%08x\n", d);
        } else {
            if (v->type == REG_BINARY)
                fputs("hex:", f);
            else
                fprintf(f, "hex(%x):", v->type);
            for (uint32_t i = 0; i < v->len; i++)
                fprintf(f, "%02x%s", v->data[i], i + 1 < v->len ? (i % 24 == 23 ? ",\\\n  " : ",") : "");
            fputc('\n', f);
        }
    }
    for (struct rkey *s = k->sub; s; s = s->next) {
        size_t n = strlen(s->name);
        if (here + n + 2 >= 8192)
            continue;
        size_t a = here;
        if (a)
            path[a++] = '\\';
        memcpy(path + a, s->name, n + 1);
        save_key(f, s, path, a + n);
        path[here] = 0;
    }
}

static void save_hive(int which)
{
    struct rkey *h = walk(which == 1 ? "\\Registry\\Machine" : "\\Registry\\User", 0, 0, 0);
    const char *file = which == 1 ? "machine.reg" : "user.reg";
    char path[512], tmp[520];
    if (!h)
        return;
    mkdir(reg_dir(), 0755);
    snprintf(path, sizeof path, "%s/%s", reg_dir(), file);
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "w");
    if (!f) {
        fprintf(stderr, "not: registry %s: %s (not saved)\n", tmp, strerror(errno));
        return;
    }
    fprintf(f, "WINE REGISTRY Version 2\n;; All keys relative to \\\\Registry\\\\%s\n\n#arch=win64\n",
            which == 1 ? "Machine" : "User");
    char *kp = calloc(1, 8192);
    if (kp)
        save_key(f, h, kp, 0);
    free(kp);
    if (fclose(f) || rename(tmp, path))
        fprintf(stderr, "not: registry %s: not saved\n", path);
}

static void set_sz(const char *path, const char *name, const char *s)
{
    struct rkey *k = walk(path, 2, 0, 0);
    uint16_t w[256];
    size_t n = to_utf16(s, w, 255);
    w[n++] = 0;
    if (k)
        set_value(k, name, REG_SZ, w, (uint32_t)n * 2);
}

/* Windows' own folders, as a 64-bit Windows has them (HKLM ...\Windows\CurrentVersion), when a saved
   registry lacks them: Inno Setup (32-bit) stops at "Failed to get path of 64-bit Program Files directory"
   without ProgramFilesDir in the 64-bit view; the 32-bit names are there as well (ProgramFilesDir (x86)) */
static void shell_dirs(void)
{
    static const char *cv = "\\Registry\\Machine\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion";
    static const char *v[][2] = {
        { "ProgramFilesDir", "C:\\Program Files" },
        { "CommonFilesDir", "C:\\Program Files\\Common Files" },
        { "ProgramFilesDir (x86)", "C:\\Program Files (x86)" },
        { "CommonFilesDir (x86)", "C:\\Program Files (x86)\\Common Files" },
        { "ProgramW6432Dir", "C:\\Program Files" },
        { "CommonW6432Dir", "C:\\Program Files\\Common Files" },
    };
    struct rkey *k = walk(cv, 2, 0, 0);
    if (!k)
        return;
    for (size_t i = 0; i < sizeof v / sizeof v[0]; i++)
        if (!value(k, v[i][0]))
            set_sz(cv, v[i][0], v[i][1]);
}

/* the WinRT classes NOT has (combase's RoGetActivationFactory: ActivatableClassId\CLASS, DllPath), when a saved
   registry lacks them: Windows.UI.ViewManagement.UISettings, notext.dll's (Qt 6's theme colours; 0234) */
static void winrt_classes(void)
{
    static const char *cls[] = { "Windows.UI.ViewManagement.UISettings" };
    char p[256];
    for (size_t i = 0; i < sizeof cls / sizeof cls[0]; i++) {
        snprintf(p, sizeof p, "\\Registry\\Machine\\SOFTWARE\\Microsoft\\WindowsRuntime\\ActivatableClassId\\%s", cls[i]);
        struct rkey *k = walk(p, 2, 0, 0);
        if (k && !value(k, "DllPath"))
            set_sz(p, "DllPath", "notext.dll");
    }
}

/* the installed fonts, as Windows lists them (HKLM ...\Windows NT\CurrentVersion\Fonts: "NAME (TrueType)" = its
   file): the OpenType files of C:\ReactOS\Fonts, each start. DirectWrite (Wine's dwrite) builds its system font
   collection from this key alone, and it was empty: Qt 6's default font engine found no font at all (0236) */
static void fonts_key(void)
{
    static const char key[] = "\\Registry\\Machine\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts";
    const char *r = getenv("NOT_ROOT");
    char dir[512], name[300], file[300];
    snprintf(dir, sizeof dir, "%s/c/ReactOS/Fonts", r ? r : "/usr/lib/not");
    DIR *d = opendir(dir);
    struct dirent *e;
    struct rkey *k = walk(key, 2, 0, 0);
    while (k && d && (e = readdir(d))) {
        const char *x = strrchr(e->d_name, '.');
        size_t n = x ? (size_t)(x - e->d_name) : 0;
        if (!n || n > 200 || (strcasecmp(x, ".ttf") && strcasecmp(x, ".otf") && strcasecmp(x, ".ttc")))
            continue;
        snprintf(name, sizeof name, "%.*s (%s)", (int)n, e->d_name, strcasecmp(x, ".otf") ? "TrueType" : "OpenType");
        snprintf(file, sizeof file, "C:\\ReactOS\\Fonts\\%s", e->d_name);
        if (!value(k, name))
            set_sz(key, name, file);
    }
    if (d)
        closedir(d);
}

/* the machine's identity, from Linux, in volatile keys (never written:
   the host's, each start): its name (as NetBIOS: upper case, 15 at
   most) and DNS host and domain name */
static void identity(void)
{
    char host[256] = "RAINYDAY", nb[16], *dot;
    if (gethostname(host, sizeof host - 1) || !host[0])
        strcpy(host, "rainyday");
    host[sizeof host - 1] = 0;
    char domain[256] = "";
    if ((dot = strchr(host, '.'))) {
        snprintf(domain, sizeof domain, "%s", dot + 1);
        *dot = 0;
    }
    size_t i;
    for (i = 0; i < 15 && host[i]; i++)
        nb[i] = (char)(host[i] >= 'a' && host[i] <= 'z' ? host[i] - 32 : host[i]);
    nb[i] = 0;
    const char *cn = "\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\ComputerName";
    char p[256];
    for (int v = 0; v < 2; v++) {
        snprintf(p, sizeof p, "%s\\%s", cn, v ? "ActiveComputerName" : "ComputerName");
        struct rkey *k = walk(p, 2, 0, 0);
        if (k)
            k->vol = 1;
        set_sz(p, "ComputerName", nb);
    }
    const char *tcp = "\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters";
    struct rkey *t = walk(tcp, 2, 0, 0);
    if (t && !t->vals)
        t->vol = 1;                     /* (made here: the host's; a saved one keeps its other values) */
    set_sz(tcp, "Hostname", host);
    set_sz(tcp, "NV Hostname", host);
    set_sz(tcp, "Domain", domain);
}

/* the network adapters, as NT's setup leaves them for iphlpapi (ipconfig /all), from the host's (nt_ipinfo.c),
   volatile: Tcpip's Interfaces\<adapter> (no DHCP known; the name servers from resolv.conf), the connection's
   name (Linux's: eth0), the class key's description (the driver Linux uses) */
static void adapters(void)
{
    const struct ipinfo *s = ipinfo_get();
    int shown[IPINFO_MAXIF], ns = ipinfo_shown(s, shown), cls = 0;
    char dns[256] = "", l[256], p[320], d[40], v[160];
    FILE *rf = fopen("/etc/resolv.conf", "r");
    while (rf && fgets(l, sizeof l, rf)) {
        char a[64];
        if (sscanf(l, "nameserver %63s", a) == 1 && strchr(a, '.') && strlen(dns) + strlen(a) + 2 < sizeof dns)
            snprintf(dns + strlen(dns), sizeof dns - strlen(dns), "%s%s", dns[0] ? "," : "", a);
    }
    if (rf)
        fclose(rf);
    const char *ifs = "\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\Interfaces";
    walk(ifs, 2, 1, 0);
    /* (kept: route -p's; route print fails without it, as setup makes it) */
    walk("\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\PersistentRoutes", 2, 0, 0);
    for (int i = 0; i < ns; i++) {
        const struct ipif *f = &s->ifs[shown[i]];
        ipinfo_adapter(f, d);
        snprintf(p, sizeof p, "%s\\%s", ifs, d);
        struct rkey *k = walk(p, 2, 1, 0);
        uint32_t zero = 0;
        if (k)
            set_value(k, "EnableDHCP", REG_DWORD, &zero, 4);
        set_sz(p, "NameServer", dns);
        if (f->arptype == 772)
            continue;
        snprintf(p, sizeof p, "\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\Network\\"
                              "{4D36E972-E325-11CE-BFC1-08002BE10318}\\%s\\Connection", d);
        walk(p, 2, 1, 0);
        set_sz(p, "Name", f->name);
        char pnp[200];                  /* (its device: the device tree's, nt_pnp.c) */
        const char *dev = pnp_net_instance(f->name);
        snprintf(pnp, sizeof pnp, "%s", dev ? dev : "");
        set_sz(p, "PnpInstanceID", pnp);
        snprintf(p, sizeof p, "\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\Class\\"
                              "{4D36E972-E325-11CE-BFC1-08002bE10318}\\%04d", cls++);
        walk(p, 2, 1, 0);
        set_sz(p, "NetCfgInstanceId", d);
        char link[192], target[160] = "";
        snprintf(link, sizeof link, "/sys/class/net/%s/device/driver", f->name);
        ssize_t tn = readlink(link, target, sizeof target - 1);
        target[tn > 0 ? tn : 0] = 0;
        const char *drv = strrchr(target, '/');
        snprintf(v, sizeof v, "%s (Linux %s)", f->name, drv ? drv + 1 : f->arptype == 1 ? "Ethernet" : "network");
        set_sz(p, "DriverDesc", v);
        if (!strncmp(pnp, "ROOT\\LINUXNET\\", 14)) {     /* (a device of its own: described as the adapter;
                                                               a PCI or USB one keeps its name) */
            snprintf(p, sizeof p, "\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Enum\\%s", pnp);
            walk(p, 2, 1, 0);
            set_sz(p, "DeviceDesc", v);
        }
    }
}

/* HKLM\HARDWARE, as NT's kernel builds it at each boot (volatile): the processors from /proc/cpuinfo, the
   BIOS's and the machine's names from DMI (/sys/class/dmi/id), DEVICEMAP and RESOURCEMAP empty */
static void dmi(const char *file, char *out, size_t n)
{
    char p[96];
    out[0] = 0;
    snprintf(p, sizeof p, "/sys/class/dmi/id/%s", file);
    FILE *f = fopen(p, "r");
    if (!f)
        return;
    if (!fgets(out, (int)n, f))
        out[0] = 0;
    fclose(f);
    out[strcspn(out, "\n")] = 0;
}

static void hardware(void)
{
    const char *hw = "\\Registry\\Machine\\HARDWARE", *sys = "\\Registry\\Machine\\HARDWARE\\DESCRIPTION\\System";
    walk(hw, 2, 1, 0);
    walk("\\Registry\\Machine\\HARDWARE\\DEVICEMAP", 2, 1, 0);
    walk("\\Registry\\Machine\\HARDWARE\\RESOURCEMAP", 2, 1, 0);
    walk(sys, 2, 1, 0);
    set_sz(sys, "Identifier", "AT/AT COMPATIBLE");
    char p[160], v[128];
    static const char *const bios[][2] = {
        { "sys_vendor", "SystemManufacturer" }, { "product_name", "SystemProductName" },
        { "product_version", "SystemVersion" }, { "bios_vendor", "BIOSVendor" }, { "bios_version", "BIOSVersion" },
        { "bios_date", "BIOSReleaseDate" }, { "board_vendor", "BaseBoardManufacturer" }, { "board_name", "BaseBoardProduct" },
    };
    snprintf(p, sizeof p, "%s\\BIOS", sys);
    walk(p, 2, 1, 0);
    for (size_t i = 0; i < sizeof bios / sizeof bios[0]; i++) {
        dmi(bios[i][0], v, sizeof v);
        if (v[0])
            set_sz(p, bios[i][1], v);
    }
    dmi("bios_version", v, sizeof v);
    if (v[0])
        set_sz(sys, "SystemBiosVersion", v);
    dmi("bios_date", v, sizeof v);
    if (v[0])
        set_sz(sys, "SystemBiosDate", v);
    FILE *f = fopen("/proc/cpuinfo", "r");
    char line[256], vendor[64] = "", name[128] = "";
    int cpu = -1;
    unsigned family = 0, model = 0, stepping = 0, mhz = 0;
    for (int more = 1; more;) {
        more = f && fgets(line, sizeof line, f);
        char *c = more ? strchr(line, ':') : 0;
        const char *val = c ? c + 1 + strspn(c + 1, " \t") : "";
        if (c)
            line[strcspn(line, "\n")] = 0;     /* (val within line: its end trimmed too) */
        if (!more || !strncmp(line, "processor", 9)) {
            if (cpu >= 0) {             /* (the one before: its key) */
                snprintf(p, sizeof p, "%s\\CentralProcessor\\%d", sys, cpu);
                walk(p, 2, 1, 0);
                char id[96];
                snprintf(id, sizeof id, "%s Family %u Model %u Stepping %u",
                         !strcmp(vendor, "AuthenticAMD") ? "AMD64" : "Intel64", family, model, stepping);
                set_sz(p, "Identifier", id);
                set_sz(p, "VendorIdentifier", vendor);
                if (name[0])
                    set_sz(p, "ProcessorNameString", name);
                struct rkey *k = walk(p, 0, 0, 0);
                uint32_t d = mhz;
                if (k)
                    set_value(k, "~MHz", REG_DWORD, &d, 4);
            }
            if (more && c)
                cpu = atoi(val);
            continue;
        }
        if (!c)
            continue;
        if (!strncmp(line, "vendor_id", 9))
            snprintf(vendor, sizeof vendor, "%s", val);
        else if (!strncmp(line, "model name", 10))
            snprintf(name, sizeof name, "%s", val);
        else if (!strncmp(line, "cpu family", 10))
            family = (unsigned)atoi(val);
        else if (!strncmp(line, "model", 5))
            model = (unsigned)atoi(val);
        else if (!strncmp(line, "stepping", 8))
            stepping = (unsigned)atoi(val);
        else if (!strncmp(line, "cpu MHz", 7))
            mhz = (unsigned)atoi(val);
    }
    if (f)
        fclose(f);
}

/* SYSTEM\CurrentControlSet: a link to ControlSet00N (Select's Current); a tree loaded as CurrentControlSet
   (ReactOS's hive sources have it so) moved there first */
static void control_sets(void)
{
    struct rkey *sys = walk("\\Registry\\Machine\\SYSTEM", 0, 0, 0), *sel = walk("\\Registry\\Machine\\SYSTEM\\Select", 0, 0, 0);
    if (!sys)
        return;
    struct rval *cv = sel ? value(sel, "Current") : 0;
    uint32_t cur = cv && cv->type == REG_DWORD && cv->len == 4 ? *(uint32_t *)cv->data : 1;
    char name[16];
    snprintf(name, sizeof name, "ControlSet%03u", cur % 1000);
    struct rkey *ccs = child(sys, "CurrentControlSet", 17), *target = child(sys, name, strlen(name));
    if (ccs && !ccs->link && !target) {         /* (renamed: out of the list, back in at its place) */
        for (struct rkey **pp = &sys->sub; *pp; pp = &(*pp)->next)
            if (*pp == ccs) {
                *pp = ccs->next;
                break;
            }
        char *nm = strdup(name);
        if (!nm)
            return;
        free(ccs->name);
        ccs->name = nm;
        struct rkey **p = &sys->sub;
        while (*p && strcasecmp((*p)->name, nm) < 0)
            p = &(*p)->next;
        ccs->next = *p;
        *p = ccs;
        target = ccs;
        ccs = 0;
        dirty |= 1, dirty_since = nt_now();
    }
    if (!target)
        target = add_child(sys, name, strlen(name), 0);
    if (!ccs)
        ccs = add_child(sys, "CurrentControlSet", 17, 1);
    if (ccs && target && ccs != target)
        ccs->link = target;
}

/* the token's user (nt_token.c): \Registry\User\<SID> a link to .DEFAULT (HKCU stays where it was),
   <SID>_Classes to its Software\Classes; ProfileList\<SID> naming the Default profile (USERPROFILE's) */
static void user_keys(void)
{
    const char *sid = token_user_sid();
    struct rkey *users = walk("\\Registry\\User", 0, 0, 0);
    struct rkey *def = walk("\\Registry\\User\\.DEFAULT", 2, 0, 0);
    struct rkey *cls = walk("\\Registry\\User\\.DEFAULT\\Software\\Classes", 2, 0, 0);
    char name[128], path[256];
    if (users && def && !child(users, sid, strlen(sid))) {
        struct rkey *l = add_child(users, sid, strlen(sid), 1);
        if (l)
            l->link = def;
    }
    snprintf(name, sizeof name, "%s_Classes", sid);
    if (users && cls && !child(users, name, strlen(name))) {
        struct rkey *l = add_child(users, name, strlen(name), 1);
        if (l)
            l->link = cls;
    }
    snprintf(path, sizeof path, "\\Registry\\Machine\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList\\%s", sid);
    struct rkey *p = walk(path, 2, 1, 0);
    if (p) {
        uint16_t v[64];
        const char *img = "%SystemDrive%\\Users\\Default";
        size_t n = 0;
        for (; img[n] && n < 63; n++)
            v[n] = (uint16_t)img[n];
        v[n++] = 0;
        set_value(p, "ProfileImagePath", 2 /* REG_EXPAND_SZ */, v, (uint32_t)(2 * n));
        uint32_t flags = 0, state = 0;
        set_value(p, "Flags", REG_DWORD, &flags, 4);
        set_value(p, "State", REG_DWORD, &state, 4);
        uint8_t bin[28];
        size_t sl = 8 + 4 * 5;
        uint32_t sub[5] = { 21, 0, 0, 0, 0 };
        sscanf(sid, "S-1-5-21-%u-%u-%u-%u", &sub[1], &sub[2], &sub[3], &sub[4]);
        bin[0] = 1, bin[1] = 5;
        memset(bin + 2, 0, 5);
        bin[7] = 5;
        memcpy(bin + 8, sub, 20);
        set_value(p, "Sid", 3 /* REG_BINARY */, bin, (uint32_t)sl);
    }
}

/* no SAM database yet: SYSTEM\Setup's SetupType says setup is running till lsass has made it (samsrv makes
   its accounts only then: SamIInitialize), then 0 (NOT runs no setup of its own) */
static int sam_setup;

static void sam_setup_start(void)
{
    struct rkey *s = walk("\\Registry\\Machine\\SYSTEM\\Setup", 2, 0, 0);
    if (walk("\\Registry\\Machine\\SAM\\SAM\\Domains\\Account\\Users", 0, 0, 0) || !s)
        return;
    uint32_t one = 1;
    set_value(s, "SetupType", REG_DWORD, &one, 4);
    sam_setup = 1;
}

static void sam_setup_check(void)
{
    struct rkey *s;
    static uint64_t last;
    if (!sam_setup || not_mono() - last < 100000000ull)    /* (each 100 ms: two walks of the tree) */
        return;
    last = not_mono();
    if (!walk("\\Registry\\Machine\\SAM\\SAM\\Domains\\Account\\Users\\Names", 0, 0, 0) ||
        !(s = walk("\\Registry\\Machine\\SYSTEM\\Setup", 0, 0, 0)))
        return;
    uint32_t zero = 0;
    sam_setup = 0;
    set_value(s, "SetupType", REG_DWORD, &zero, 4);
    changed(s);
}

/* ---- the host's root certificates (0102: nt_certs.c): in the registry's Root stores, the machine's and the
   user's: ReactOS's crypt32 (the live CD's, older Wine code) takes the user's (its machine Root: Unix bundle files),
   newer ones the machine's. Their keys volatile: made anew from the host's at each start, so a root the host no
   longer trusts goes (and one a program adds lasts till NOT stops: the host's store is the one to change) ---- */

static void free_tree(struct rkey *k)
{
    while (k->sub) {
        struct rkey *s = k->sub;
        k->sub = s->next;
        free_tree(s);
    }
    free_key(k);
}

static void drop_key(const char *path)       /* (with its subkeys) */
{
    struct rkey *k = walk(path, 0, 0, 0), *par;
    if (!k || !(par = k->parent))
        return;
    for (struct rkey **p = &par->sub; *p; p = &(*p)->next)
        if (*p == k) {
            *p = k->next;
            break;
        }
    changed(par);
    free_tree(k);
}

static void root_add(const uint8_t *der, size_t n, const uint8_t sha[20], void *arg)
{
    char path[256];
    int l = snprintf(path, sizeof path, "%s\\", (const char *)arg);
    for (int i = 0; i < 20; i++)
        l += snprintf(path + l, sizeof path - (size_t)l, "%02X", sha[i]);
    struct rkey *k = walk(path, 2, 1, 0);
    uint8_t *b = malloc(n + 12);
    if (!k || !b) {
        free(b);
        return;
    }
    uint32_t h[3] = { 0x20, 1, (uint32_t)n };    /* (CERT_CERT_PROP_ID, 1, its length; then the certificate) */
    memcpy(b, h, 12);
    memcpy(b + 12, der, n);
    set_value(k, "Blob", 3, b, (uint32_t)(n + 12));
    free(b);
}

static void host_roots(void)
{
    static const char *sc[] = { "\\Registry\\Machine\\SOFTWARE\\Microsoft\\SystemCertificates",
                                "\\Registry\\User\\.DEFAULT\\Software\\Microsoft\\SystemCertificates" };
    int n = 0;
    for (int i = 0; i < 2; i++) {
        char root[160], auth[160];
        snprintf(root, sizeof root, "%s\\Root\\Certificates", sc[i]);
        snprintf(auth, sizeof auth, "%s\\AuthRoot\\Certificates", sc[i]);
        drop_key(root);
        drop_key(auth);                 /* (none of the host's: nothing kept from before) */
        walk(root, 2, 1, 0);
        walk(auth, 2, 1, 0);
        n = certs_each(root_add, root);
    }
    const char *f = certs_file();
    if (n < 0)
        fprintf(stderr, "not: no root certificates (%s): HTTPS trusts nobody\n", f ? f : "no bundle: NOT_CA_FILE");
    else
        fprintf(stderr, "not: %d root certificates from %s\n", n, f);
}

/* ---- the host's printers (0137): each CUPS destination (lpstat -e) a Windows printer, volatile, made anew at each
   start. Its port is a FIFO, NOT_PRINT_DIR/NAME (/run/not-print; Z:\run\not-print\NAME), that not-print reads each
   job from and hands to lp -d NAME. The pages are what NOT's printer DCs make (nt_print.c: PDF), which CUPS takes.
   NOT_PRINT_CUPS=0: none. The printers' settings are "File Printer"'s (machine.reg). ---- */

#define PRINTERS "\\Registry\\Machine\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Print\\Printers"
#define PORTS "\\Registry\\Machine\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Ports"

static void set_dword(struct rkey *k, const char *name, uint32_t v)
{
    set_value(k, name, REG_DWORD, &v, 4);
}

/* the user's default printer (HKCU ...\Windows, Device: "NAME,winspool,PORT"): the host's CUPS default when
   there is one; else File Printer (the PDF file) when it was a host's printer (its port in the FIFO dir, DOS),
   or ReactOS's own default, a printer on LPT1 (nowhere) */
static void default_printer(const char *dos, const char *name, const char *port)
{
    static const char *key = "\\Registry\\User\\.DEFAULT\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Windows";
    char now[300] = "", dev[600];
    struct rkey *k = walk(key, 0, 0, 0);
    struct rval *v = k ? value(k, "Device") : 0;
    if (v && v->type == REG_SZ)
        for (uint32_t i = 0; i + 1 < v->len && i / 2 < sizeof now - 1; i += 2)
            now[i / 2] = v->data[i + 1] ? '?' : (char)v->data[i];
    if (name[0])
        snprintf(dev, sizeof dev, "%s,winspool,%s", name, port);
    else {
        char *c = strstr(now, ",winspool,");
        if (now[0] && !(c && !strncasecmp(c + 10, dos, strlen(dos))) && strncasecmp(now, "Dummy Printer On LPT1,", 22))
            return;
        snprintf(dev, sizeof dev, "File Printer,winspool,C:\\print.prn");
    }
    if (strcmp(now, dev))
        set_sz(key, "Device", dev);
}

static void host_printers(void)
{
    const char *dir = getenv("NOT_PRINT_DIR") ? getenv("NOT_PRINT_DIR") : "/run/not-print";
    char dos[300], *q = dos;
    q += snprintf(dos, sizeof dos, "Z:");
    for (const char *p = dir; *p && q < dos + sizeof dos - 2; p++)
        *q++ = *p == '/' ? '\\' : *p;
    *q = 0;
    struct rkey *ports = walk(PORTS, 0, 0, 0);
    if (ports)                          /* (the ports of the last start's printers gone) */
        for (struct rval **v = &ports->vals; *v;) {
            if (!strncasecmp((*v)->name, dos, strlen(dos)) && (*v)->name[strlen(dos)] == '\\') {
                struct rval *d = *v;
                *v = d->next;
                free(d->name);
                free(d->data);
                free(d);
                changed(ports);
            } else
                v = &(*v)->next;
        }
    const char *cups = getenv("NOT_PRINT_CUPS");
    char deflt[128] = "", defport[400] = "";
    if ((cups && !strcmp(cups, "0")) || !ports) {
        default_printer(dos, "", "");
        return;
    }
    FILE *f = popen("lpstat -d 2>/dev/null", "r");   /* ("system default destination: NAME") */
    if (f) {
        char l[200];
        if (fgets(l, sizeof l, f) && strchr(l, ':'))
            sscanf(strchr(l, ':') + 1, " %127s", deflt);
        pclose(f);
    }
    f = popen("lpstat -e 2>/dev/null", "r");
    if (!f) {
        default_printer(dos, "", "");
        return;
    }
    struct rkey *model = walk(PRINTERS "\\File Printer", 0, 0, 0);
    struct rval *dm = model ? value(model, "Default DevMode") : 0;
    char name[128];
    int n = 0;
    mkdir(dir, 0755);
    while (fgets(name, sizeof name, f)) {
        name[strcspn(name, "\r\n")] = 0;
        int ok = name[0] != 0;
        for (char *c = name; *c; c++)   /* (CUPS's names: letters, digits, - _ . and no more) */
            ok &= (*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '_' || *c == '.';
        char fifo[400], port[400], key[300];
        snprintf(fifo, sizeof fifo, "%s/%s", dir, name);
        snprintf(port, sizeof port, "%s\\%s", dos, name);
        snprintf(key, sizeof key, PRINTERS "\\%s", name);
        if (!ok || !strcasecmp(name, "File Printer") || (mkfifo(fifo, 0600) && errno != EEXIST))
            continue;
        set_sz(PORTS, port, "");
        if (!strcmp(name, deflt))
            snprintf(defport, sizeof defport, "%s", port);
        drop_key(key);
        struct rkey *k = walk(key, 2, 1, 0);
        if (!k)
            continue;
        set_dword(k, "Attributes", 0);
        set_dword(k, "Status", 0);
        set_sz(key, "Datatype", "RAW");
        set_sz(key, "Description", "The host's printer (CUPS)");
        set_sz(key, "Location", "");
        set_sz(key, "Name", name);
        set_sz(key, "Port", port);
        set_sz(key, "Print Processor", "winprint");
        set_sz(key, "Printer Driver", "Dummy Printer Driver");
        if (dm)
            set_value(k, "Default DevMode", REG_BINARY, dm->data, dm->len);
        else {
            uint8_t zero[220] = { 0 };
            set_value(k, "Default DevMode", REG_BINARY, zero, sizeof zero);
        }
        n++;
    }
    pclose(f);
    default_printer(dos, defport[0] ? deflt : "", defport);
    if (n)
        fprintf(stderr, "not: %d printers from the host's CUPS\n", n);
}

/* for the device tree (nt_pnp.c): a value in a volatile key, made with its parents;
   a key dropped with its subkeys */
void reg_put(const char *path, const char *name, uint32_t type, const void *data, uint32_t len)
{
    struct rkey *k = walk(path, 2, 1, 0);
    if (k)
        set_value(k, name, type, data, len);
}

void reg_drop(const char *path)
{
    drop_key(path);
}

void reg_init(void)
{
    walk("\\Registry\\Machine", 2, 0, 0);
    walk("\\Registry\\User", 2, 0, 0);
    load_file("machine.reg", "Machine");
    load_file("user.reg", "User");
    control_sets();
    sam_setup_start();
    user_keys();
    identity();
    shell_dirs();
    winrt_classes();
    fonts_key();
    pnp_init();                         /* (before the adapters: their devices) */
    adapters();
    hardware();
    host_roots();
    host_printers();
    tz_registry();                      /* (the host's time zone, as a later kernel32 reads it: 0149) */
}

/* from NOT's loop: changes written about a second after the first */
void reg_tick(void)
{
    sam_setup_check();
    if (!dirty || nt_now() - dirty_since < 10000000)
        return;
    int d = dirty;
    dirty = 0;
    if (d & 1)
        save_hive(1);
    if (d & 2)
        save_hive(2);
}

/* ---- the calls ---- */

static struct rkey *key_of(struct call *c, uint64_t h, uint32_t *st)
{
    struct handle *x = handle_get(c->q.pid, h, H_KEY);
    struct rkey *k = x && x->name ? walk(x->name, 0, 0, 0) : 0;
    *st = !x ? STATUS_INVALID_HANDLE : k ? STATUS_SUCCESS : STATUS_KEY_DELETED;
    return k;
}

/* a key's full path, as its names are spelled */
static void path_of(struct rkey *k, char *buf, size_t n)
{
    char tmp[4096];
    tmp[0] = 0;
    for (; k && k != &root; k = k->parent) {
        char t[4096];
        snprintf(t, sizeof t, "\\%s%s", k->name, tmp);
        snprintf(tmp, sizeof tmp, "%s", t);
    }
    snprintf(buf, n, "\\REGISTRY%s", tmp);
}

static uint32_t new_handle(struct call *c, struct rkey *k, uint64_t out_p)
{
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_KEY, &h);
    if (!hv)
        return STATUS_INSUFFICIENT_RESOURCES;
    char p[4096];
    path_of(k, p, sizeof p);
    h->name = strdup(p);
    h->access = (uint32_t)arg(c, 1) & 0x02000000 ? 0xF003F : (uint32_t)arg(c, 1);  /* (MAXIMUM_ALLOWED: KEY_ALL_ACCESS) */
    return poke(c->q.pid, out_p, &hv, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS;
}

/* NtOpenKey(handle*, access, oa), NtOpenKeyEx(handle*, access, oa, options) */
void nt_open_key(struct call *c)
{
    char name[4096];
    uint64_t zero = 0;
    uint32_t st = read_oa_name(c, arg(c, 2), name, sizeof name);
    struct rkey *k = st ? 0 : walk(name, 0, 0, 0);
    if (!st && !k) {
        if (verbose)
            fprintf(stderr, "not:   key %s: none\n", name);
        st = STATUS_OBJECT_NAME_NOT_FOUND;
    }
    if (!st)
        st = new_handle(c, k, arg(c, 0));
    if (st)
        poke(c->q.pid, arg(c, 0), &zero, 8);
    done(c, st);
}

/* NtCreateKey(handle*, access, oa, title index, class, options, disposition*) */
void nt_create_key(struct call *c)
{
    char name[4096];
    int made;
    uint32_t st = read_oa_name(c, arg(c, 2), name, sizeof name);
    struct rkey *k = st ? 0 : walk(name, 1, (uint32_t)arg(c, 5) & REG_OPTION_VOLATILE, &made);
    if (!st && !k)
        st = STATUS_OBJECT_NAME_NOT_FOUND;      /* (a parent missing) */
    if (!st) {
        if (made) {
            changed(k);
            if (verbose)
                fprintf(stderr, "not:   key %s made\n", name);
        }
        st = new_handle(c, k, arg(c, 0));
        uint32_t disp = made ? 1 : 2;           /* REG_CREATED_NEW_KEY, REG_OPENED_EXISTING_KEY */
        if (!st && arg(c, 6))
            poke(c->q.pid, arg(c, 6), &disp, 4);
    }
    done(c, st);
}

/* a result: n bytes, of which the first `fixed` are the least a caller's buffer must hold */
static uint32_t answer(struct call *c, uint64_t buf, uint32_t len, uint64_t retlen, const void *data,
                       uint32_t n, uint32_t fixed)
{
    if (retlen && poke(c->q.pid, retlen, &n, 4))
        return STATUS_ACCESS_VIOLATION;
    if (len < fixed)
        return STATUS_BUFFER_TOO_SMALL;
    if (poke(c->q.pid, buf, data, len < n ? len : n))
        return STATUS_ACCESS_VIOLATION;
    return len < n ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
}

static uint32_t utf16_of(const char *s, uint16_t *w, size_t max)    /* bytes */
{
    return (uint32_t)to_utf16(s, w, max) * 2;
}

/* KEY_VALUE_*_INFORMATION of v, by class */
static uint32_t value_info(struct call *c, struct rval *v, uint32_t cls, uint64_t buf, uint32_t len, uint64_t retlen)
{
    uint16_t nm[1024];
    uint32_t nl = utf16_of(v->name, nm, 1024);
    uint32_t n, fixed;
    uint8_t *b = malloc(64 + nl + v->len);
    if (!b)
        return STATUS_NO_MEMORY;
    memset(b, 0, 64);
    switch (cls) {
    case 0:                             /* Basic: TitleIndex, Type, NameLength, Name */
        *(uint32_t *)(b + 4) = v->type;
        *(uint32_t *)(b + 8) = nl;
        memcpy(b + 12, nm, nl);
        n = 12 + nl;
        fixed = 12;
        break;
    case 1: {                           /* Full: TitleIndex, Type, DataOffset, DataLength, NameLength, Name, Data */
        uint32_t off = (20 + nl + 7) & ~7u;
        *(uint32_t *)(b + 4) = v->type;
        *(uint32_t *)(b + 8) = off;
        *(uint32_t *)(b + 12) = v->len;
        *(uint32_t *)(b + 16) = nl;
        memcpy(b + 20, nm, nl);
        memset(b + 20 + nl, 0, off - 20 - nl);
        memcpy(b + off, v->data, v->len);
        n = off + v->len;
        fixed = 20;
        break;
    }
    case 2:                             /* Partial: TitleIndex, Type, DataLength, Data */
        *(uint32_t *)(b + 4) = v->type;
        *(uint32_t *)(b + 8) = v->len;
        memcpy(b + 12, v->data, v->len);
        n = 12 + v->len;
        fixed = 12;
        break;
    case 3:                             /* PartialAlign64: Type, DataLength, Data */
        *(uint32_t *)b = v->type;
        *(uint32_t *)(b + 4) = v->len;
        memcpy(b + 8, v->data, v->len);
        n = 8 + v->len;
        fixed = 8;
        break;
    default:
        free(b);
        return STATUS_INVALID_PARAMETER;
    }
    uint32_t st = answer(c, buf, len, retlen, b, n, fixed);
    free(b);
    return st;
}

/* NtQueryValueKey(key, name*, class, info, length, retlen*) */
void nt_query_value_key(struct call *c)
{
    uint32_t st;
    struct rkey *k = key_of(c, arg(c, 0), &st);
    char name[1024];
    if (k && (st = read_ustr(c, arg(c, 1), name, sizeof name)))
        k = 0;
    struct rval *v = k ? value(k, name) : 0;
    if (k && !v) {
        if (verbose)
            fprintf(stderr, "not:   value \"%s\": none\n", name);
        st = STATUS_OBJECT_NAME_NOT_FOUND;
    }
    done(c, v ? value_info(c, v, (uint32_t)arg(c, 2), arg(c, 3), (uint32_t)arg(c, 4), arg(c, 5)) : st);
}

/* NtEnumerateValueKey(key, index, class, info, length, retlen*) */
void nt_enumerate_value_key(struct call *c)
{
    uint32_t st;
    struct rkey *k = key_of(c, arg(c, 0), &st);
    struct rval *v = k ? k->vals : 0;
    for (uint32_t i = (uint32_t)arg(c, 1); v && i; i--)
        v = v->next;
    if (k && !v)
        st = STATUS_NO_MORE_ENTRIES;
    done(c, v ? value_info(c, v, (uint32_t)arg(c, 2), arg(c, 3), (uint32_t)arg(c, 4), arg(c, 5)) : st);
}

/* NtSetValueKey(key, name*, title index, type, data, size) */
/* k is \REGISTRY\MACHINE\SECURITY\Policy\PolAcDmS: the account domain's SID (lsass's policy database) */
static int account_domain_key(const struct rkey *k)
{
    static const char *const up[] = { "PolAcDmS", "Policy", "SECURITY", "MACHINE", "REGISTRY" };
    for (int i = 0; i < 5; i++, k = k->parent)
        if (!k || strcasecmp(k->name, up[i]))
            return 0;
    return !k;
}

void nt_set_value_key(struct call *c)
{
    uint32_t st;
    struct rkey *k = key_of(c, arg(c, 0), &st);
    char name[1024];
    uint32_t n = (uint32_t)arg(c, 5);
    uint8_t *d = 0;
    if (k && (st = read_ustr(c, arg(c, 1), name, sizeof name)))
        k = 0;
    if (k && n > (1u << 20))
        st = STATUS_INSUFFICIENT_RESOURCES, k = 0;
    if (k && !(d = malloc(n ? n : 1)))
        st = STATUS_NO_MEMORY, k = 0;
    if (k && n && peek(c->q.pid, arg(c, 4), d, n))
        st = STATUS_ACCESS_VIOLATION, k = 0;
    if (k && !name[0] && n == 24 && d[0] == 1 && d[1] == 4 && account_domain_key(k))
        token_domain_sid(d);            /* (the one lsass makes at random when it sets its database up: the
                                           machine's instead, the one NOT's tokens carry and HKU is keyed by) */
    if (k) {
        st = set_value(k, name, (uint32_t)arg(c, 3), d, n) ? STATUS_NO_MEMORY : STATUS_SUCCESS;
        changed(k);
    }
    free(d);
    done(c, st);
}

/* NtDeleteValueKey(key, name*) */
void nt_delete_value_key(struct call *c)
{
    uint32_t st;
    struct rkey *k = key_of(c, arg(c, 0), &st);
    char name[1024];
    if (k && (st = read_ustr(c, arg(c, 1), name, sizeof name)))
        k = 0;
    if (k) {
        st = STATUS_OBJECT_NAME_NOT_FOUND;
        for (struct rval **p = &k->vals; *p; p = &(*p)->next)
            if (!strcasecmp((*p)->name, name)) {
                struct rval *v = *p;
                *p = v->next;
                free(v->name);
                free(v->data);
                free(v);
                changed(k);
                st = STATUS_SUCCESS;
                break;
            }
    }
    done(c, st);
}

/* NtDeleteKey(key): one without subkeys */
void nt_delete_key(struct call *c)
{
    uint32_t st;
    struct rkey *k = key_of(c, arg(c, 0), &st);
    if (k && (k->sub || k->parent == &root || k == &root))
        st = STATUS_CANNOT_DELETE, k = 0;
    if (k) {
        struct rkey *par = k->parent;
        for (struct rkey **p = &par->sub; *p; p = &(*p)->next)
            if (*p == k) {
                *p = k->next;
                break;
            }
        changed(par);
        free_key(k);
    }
    done(c, st);
}

/* KEY_*_INFORMATION of k, by class */
static uint32_t key_info(struct call *c, struct rkey *k, uint32_t cls, uint64_t buf, uint32_t len, uint64_t retlen)
{
    uint16_t nm[2048];
    uint8_t b[64 + 4096 * 2];
    uint32_t nl, n, fixed;
    uint32_t subs = 0, maxsub = 0, vals = 0, maxvn = 0, maxvd = 0;
    for (struct rkey *s = k->sub; s; s = s->next) {
        subs++;
        uint32_t l = utf16_of(s->name, nm, 2048);
        if (l > maxsub)
            maxsub = l;
    }
    for (struct rval *v = k->vals; v; v = v->next) {
        vals++;
        uint32_t l = utf16_of(v->name, nm, 2048);
        if (l > maxvn)
            maxvn = l;
        if (v->len > maxvd)
            maxvd = v->len;
    }
    memset(b, 0, 64);
    switch (cls) {
    case 0:                             /* Basic: LastWriteTime, TitleIndex, NameLength, Name */
        nl = utf16_of(k->name, nm, 2048);
        *(uint64_t *)b = k->mtime;
        *(uint32_t *)(b + 12) = nl;
        memcpy(b + 16, nm, nl);
        n = 16 + nl;
        fixed = 16;
        break;
    case 1:                             /* Node: LastWriteTime, TitleIndex, ClassOffset, ClassLength, NameLength, Name */
        nl = utf16_of(k->name, nm, 2048);
        *(uint64_t *)b = k->mtime;
        *(uint32_t *)(b + 12) = 0xFFFFFFFF;
        *(uint32_t *)(b + 20) = nl;
        memcpy(b + 24, nm, nl);
        n = 24 + nl;
        fixed = 24;
        break;
    case 2:                             /* Full: LastWriteTime, TitleIndex, ClassOffset, ClassLength, SubKeys,
                                           MaxNameLen, MaxClassLen, Values, MaxValueNameLen, MaxValueDataLen */
        *(uint64_t *)b = k->mtime;
        *(uint32_t *)(b + 12) = 0xFFFFFFFF;
        *(uint32_t *)(b + 20) = subs;
        *(uint32_t *)(b + 24) = maxsub;
        *(uint32_t *)(b + 32) = vals;
        *(uint32_t *)(b + 36) = maxvn;
        *(uint32_t *)(b + 40) = maxvd;
        n = fixed = 44;
        break;
    case 3: {                           /* Name: NameLength, Name (the full path) */
        char p[4096];
        path_of(k, p, sizeof p);
        nl = utf16_of(p, nm, 2048);
        *(uint32_t *)b = nl;
        memcpy(b + 4, nm, nl);
        n = 4 + nl;
        fixed = 4;
        break;
    }
    case 4:                             /* Cached: LastWriteTime, TitleIndex, SubKeys, MaxNameLen, Values,
                                           MaxValueNameLen, MaxValueDataLen, NameLength */
        *(uint64_t *)b = k->mtime;
        *(uint32_t *)(b + 12) = subs;
        *(uint32_t *)(b + 16) = maxsub;
        *(uint32_t *)(b + 20) = vals;
        *(uint32_t *)(b + 24) = maxvn;
        *(uint32_t *)(b + 28) = maxvd;
        *(uint32_t *)(b + 32) = utf16_of(k->name, nm, 2048);
        n = fixed = 40;
        break;
    default:
        fprintf(stderr, "not: key information class %u: not implemented\n", cls);
        return STATUS_INVALID_PARAMETER;
    }
    return answer(c, buf, len, retlen, b, n, fixed);
}

/* NtQueryKey(key, class, info, length, retlen*) */
void nt_query_key(struct call *c)
{
    uint32_t st;
    struct rkey *k = key_of(c, arg(c, 0), &st);
    done(c, k ? key_info(c, k, (uint32_t)arg(c, 1), arg(c, 2), (uint32_t)arg(c, 3), arg(c, 4)) : st);
}

/* NtEnumerateKey(key, index, class, info, length, retlen*) */
void nt_enumerate_key(struct call *c)
{
    uint32_t st;
    struct rkey *k = key_of(c, arg(c, 0), &st);
    struct rkey *s = k ? k->sub : 0;
    for (uint32_t i = (uint32_t)arg(c, 1); s && i; i--)
        s = s->next;
    if (k && !s)
        st = STATUS_NO_MORE_ENTRIES;
    done(c, s ? key_info(c, s, (uint32_t)arg(c, 2), arg(c, 3), (uint32_t)arg(c, 4), arg(c, 5)) : st);
}

/* NtFlushKey(key): written now */
void nt_flush_key(struct call *c)
{
    uint32_t st;
    struct rkey *k = key_of(c, arg(c, 0), &st);
    if (k) {
        int h = hive_of(k);
        if (dirty & h) {
            dirty &= ~h;
            save_hive(h);
        }
    }
    done(c, st);
}

/* NtNotifyChangeKey(key, event, apc, apc ctx, iosb, filter, subtree, buf, len, async),
   NtNotifyChangeMultipleKeys: accepted; never signaled (yet) */
void nt_notify_change_key(struct call *c)
{
    done(c, STATUS_PENDING);
}
