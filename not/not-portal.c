/* not-portal (ticket 0122): the host desktop's file chooser through the XDG desktop portal
   (org.freedesktop.portal.FileChooser), for NOT's display helpers (not-x11, not-wl). The owner's rule: dialogs
   are the host desktop's where they can be; the portal first, zenity and kdialog after it.
   The chooser contract (not-x11.c's $NOT_FILE_CHOOSER): argv[1] open, open-multiple, save or folder; then the
   title, the directory, the name proposed, then the filters, each "Name|*.txt *.log", the one shown first first.
   The paths chosen on stdout, one a line; exit 0 chosen, 1 cancelled, 3 no portal here (no session bus, no
   portal on it, or no FileChooser): the helper tries the next program. $NOT_PARENT_WINDOW (0x..., an X window):
   the dialog's owner, told to the portal as "x11:...".
   A D-Bus client of its own (dbusmini.h): it builds static, like the other helpers. */
#include <signal.h>
#include "dbusmini.h"

/* filters: "Name|*.txt *.log" -> (s a(us)): name, globs ("*.*" as "*") */
static void filter(struct dbw *w, const char *f)
{
    const char *bar = strchr(f, '|');
    char name[512];
    size_t k = bar ? (size_t)(bar - f) : strlen(f);
    if (k >= sizeof name)
        k = sizeof name - 1;
    memcpy(name, f, k);
    name[k] = 0;
    dbw_align(w, 8);
    dbw_str(w, name);
    size_t at = dbw_array_begin(w, 8);
    for (const char *p = bar ? bar + 1 : ""; *p;) {
        while (*p == ' ' || *p == ';')
            p++;
        size_t n = strcspn(p, " ;");
        if (!n)
            break;
        char g[256];
        snprintf(g, sizeof g, "%.*s", (int)(n < 255 ? n : 255), p);
        if (!strcmp(g, "*.*"))
            strcpy(g, "*");
        dbw_align(w, 8);
        dbw_u32(w, 0);                  /* (0: a glob) */
        dbw_str(w, g);
        p += n;
    }
    dbw_array_end(w, at, 8);
}

/* file:///a%20b -> /a b; 0: not a local file */
static int unuri(const char *u, char *out, size_t room)
{
    if (strncmp(u, "file://", 7))
        return 0;
    u += 7;
    if (*u != '/') {                    /* (file://host/...: only ours, "localhost") */
        if (strncmp(u, "localhost/", 10))
            return 0;
        u += 9;
    }
    size_t n = 0;
    for (; *u && n + 1 < room; u++) {
        if (*u == '%' && u[1] && u[2]) {
            char h[3] = { u[1], u[2], 0 };
            char *e;
            long v = strtol(h, &e, 16);
            if (!*e && v > 0) {
                out[n++] = (char)v;
                u += 2;
                continue;
            }
        }
        out[n++] = *u;
    }
    out[n] = 0;
    return n > 0;
}

int main(int argc, char **argv)
{
    if (argc < 5)
        return 3;
    const char *kind = argv[1], *title = argv[2], *dir = argv[3], *name = argv[4];
    int save = !strcmp(kind, "save"), multi = !strcmp(kind, "open-multiple"), folder = !strcmp(kind, "folder");
    if (!save && !multi && !folder && strcmp(kind, "open"))
        return 3;
    const char *off = getenv("NOT_PORTAL");
    if (off && !strcmp(off, "0"))
        return 3;
    struct dbus d;
    alarm(30);                          /* (a bus that never answers: as none; the dialog's own wait is not timed) */
    if (dbus_open(&d))
        return 3;
    char token[32], sender[128], expect[256];
    snprintf(token, sizeof token, "not%u", (unsigned)getpid());
    size_t k = 0;
    for (const char *p = d.name + (d.name[0] == ':'); *p && k + 1 < sizeof sender; p++)
        sender[k++] = *p == '.' ? '_' : *p;
    sender[k] = 0;
    snprintf(expect, sizeof expect, "/org/freedesktop/portal/desktop/request/%s/%s", sender, token);

    struct dbw w = { 0, 0, 0, 1 };      /* (the Response signal asked for first: it can come before the reply) */
    char rule[400];
    snprintf(rule, sizeof rule, "type='signal',interface='org.freedesktop.portal.Request',member='Response',"
             "path='%s'", expect);
    dbw_str(&w, rule);
    struct dbmsg m;
    if (dbus_call(&d, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "AddMatch", "s", &w,
                  &m) != 2)
        return 3;
    free(w.b);

    w = (struct dbw){ 0, 0, 0, 1 };
    char parent[192] = "";
    const char *pw = getenv("NOT_PARENT_WINDOW");
    if (pw && *pw)
        snprintf(parent, sizeof parent, "x11:%lx", strtoul(pw, 0, 0));
    if (pw && !strncmp(pw, "wayland:", 8))      /* (not-wl's: an xdg-foreign handle, as the portal takes it; 0123) */
        snprintf(parent, sizeof parent, "%s", pw);
    dbw_str(&w, parent);
    dbw_str(&w, title);
    size_t opts = dbw_array_begin(&w, 8);
    dbw_dict_key(&w, "handle_token", "s"), dbw_str(&w, token);
    dbw_dict_key(&w, "modal", "b"), dbw_bool(&w, 1);
    if (multi)
        dbw_dict_key(&w, "multiple", "b"), dbw_bool(&w, 1);
    if (folder)
        dbw_dict_key(&w, "directory", "b"), dbw_bool(&w, 1);
    if (save && *name)
        dbw_dict_key(&w, "current_name", "s"), dbw_str(&w, name);
    if (*dir)
        dbw_dict_key(&w, "current_folder", "ay"), dbw_ay(&w, dir);
    if (argc > 5 && !folder) {
        dbw_dict_key(&w, "filters", "a(sa(us))");
        size_t fa = dbw_array_begin(&w, 8);
        for (int i = 5; i < argc; i++)
            filter(&w, argv[i]);
        dbw_array_end(&w, fa, 8);
        dbw_dict_key(&w, "current_filter", "(sa(us))");
        filter(&w, argv[5]);
    }
    dbw_array_end(&w, opts, 8);
    if (!w.ok)
        return 3;
    int t = dbus_call(&d, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
                      "org.freedesktop.portal.FileChooser", save ? "SaveFile" : "OpenFile", "ssa{sv}", &w, &m);
    free(w.b);
    if (t != 2) {
        if (t == 3)
            fprintf(stderr, "not-portal: %s\n", m.error);
        return 3;                       /* (no portal, or no FileChooser in it) */
    }
    char handle[256];
    snprintf(handle, sizeof handle, "%s", dbr_str(&m.body));
    alarm(0);
    for (;;) {                          /* (an old portal's handle other than the one expected: its signal too) */
        if (dbus_read(&d, &m))
            return 3;
        if (m.type != 4 || strcmp(m.member, "Response") || (strcmp(m.path, expect) && strcmp(m.path, handle)))
            continue;
        if (strcmp(m.sig, "ua{sv}"))
            return 3;
        uint32_t code = dbr_u32(&m.body);
        if (code == 1)
            return 1;                   /* (cancelled) */
        if (code != 0)
            return 3;                   /* (2: ended another way: as no portal, the next one) */
        uint32_t len = dbr_u32(&m.body);
        dbr_align(&m.body, 8);
        size_t end = m.body.at + len;
        int n = 0;
        while (m.body.ok && m.body.at < end) {
            dbr_align(&m.body, 8);
            const char *key = dbr_str(&m.body), *vs = dbr_sig(&m.body);
            if (!strcmp(key, "uris") && !strcmp(vs, "as")) {
                uint32_t al = dbr_u32(&m.body);
                size_t aend = m.body.at + al;
                while (m.body.ok && m.body.at < aend) {
                    char path[4096];
                    if (unuri(dbr_str(&m.body), path, sizeof path))
                        printf("%s\n", path), n++;
                }
            } else if (!dbr_skip(&m.body, &vs))
                break;
        }
        dbus_close(&d);
        return n ? 0 : 1;               /* (chosen, but nothing local: as cancelled) */
    }
}
