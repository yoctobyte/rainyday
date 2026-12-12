/* The host desktop's look for a display helper (not-x11, not-wl; ticket 0117): its colour scheme and accent colour
   from the desktop portal's org.freedesktop.appearance, its text scaling from org.gnome.desktop.interface's
   text-scaling-factor (both through the portal's Settings, asked with gdbus: one "gdbus call" each at start, then a
   "gdbus monitor" child for the changes), and an X server's Xft.dpi (not-x11 sets look_xft_dpi). Told NOT as
   BKM_SETTINGS (nt_hostset.c). No gdbus or no portal: nothing told, NOT keeps its own look. */
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>
#include "backend_proto.h"

extern char **environ;

static int look_fd = -1;                /* the monitor's output (poll it; look_read when readable) */
static pid_t look_pid;
static char look_buf[2048];
static size_t look_n;
static int look_scheme = -1;            /* 1 dark, 0 light, -1 no preference */
static int32_t look_accent = -1;        /* 0xRRGGBB; -1 none */
static int look_scale_dpi;              /* (text-scaling-factor's) */
static int look_xft_dpi;                /* (an X server's Xft.dpi: ahead of the scaling factor) */

/* a program's output (its first 4 KiB), the program waited for; 0 if it could not run */
static char *look_run(char *const argv[])
{
    int p[2];
    if (pipe(p) < 0)
        return 0;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, p[1], 1);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addclose(&fa, p[0]);
    pid_t pid;
    int r = posix_spawnp(&pid, argv[0], &fa, 0, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(p[1]);
    if (r) {
        close(p[0]);
        return 0;
    }
    char *out = calloc(1, 4096);
    size_t n = 0;
    ssize_t k;
    while (out && n < 4095 && (k = read(p[0], out + n, 4095 - n)) > 0)
        n += (size_t)k;
    close(p[0]);
    waitpid(pid, 0, 0);
    return out;
}

/* a value as gdbus prints it ("<uint32 1>", "<(0.2, 0.5, 0.9)>", "<1.25>", nested "<<...>>" from Read) into the
   key's setting; 1 if it changed */
static int look_value(const char *key, const char *v)
{
    while (*v && *v != '<' && *v != '(')
        v++;
    while (*v == '<' || *v == '(' || *v == ' ')
        v++;
    if (!strcmp(key, "color-scheme")) {
        const char *u = strstr(v, "uint32 ");
        int s = u ? atoi(u + 7) : -1, d = s == 1 ? 1 : s == 2 ? 0 : -1;
        if (d == look_scheme)
            return 0;
        look_scheme = d;
        return 1;
    }
    if (!strcmp(key, "accent-color")) {
        double r = -1, g = -1, b = -1;
        int32_t a = -1;
        if (sscanf(v, "%lf, %lf, %lf", &r, &g, &b) == 3 && r >= 0 && r <= 1 && g >= 0 && g <= 1 && b >= 0 && b <= 1)
            a = (int32_t)((int)(r * 255 + .5) << 16 | (int)(g * 255 + .5) << 8 | (int)(b * 255 + .5));
        if (a == look_accent)
            return 0;
        look_accent = a;
        return 1;
    }
    if (!strcmp(key, "text-scaling-factor")) {
        double f = 0;
        int d = sscanf(v, "%lf", &f) == 1 && f >= 0.5 && f <= 4 ? (int)(96 * f + .5) : 0;
        if (d == look_scale_dpi)
            return 0;
        look_scale_dpi = d;
        return 1;
    }
    return 0;
}

static void look_tell(int sock)
{
    char body[256];
    int n = 0;
    if (look_scheme >= 0)
        n += snprintf(body + n, sizeof body - (size_t)n, "scheme=%s\n", look_scheme ? "dark" : "light");
    if (look_accent >= 0)
        n += snprintf(body + n, sizeof body - (size_t)n, "accent=%06X\n", (unsigned)look_accent);
    else
        n += snprintf(body + n, sizeof body - (size_t)n, "accent=none\n");
    int dpi = look_xft_dpi ? look_xft_dpi : look_scale_dpi;
    if (dpi)
        n += snprintf(body + n, sizeof body - (size_t)n, "dpi=%d\n", dpi);
    struct bkmsg m = { BKM_SETTINGS, (uint32_t)n, 0, 0, { 0, 0, 0, 0 }, 0, 0 };
    struct iovec v[2] = { { &m, sizeof m }, { body, (size_t)n } };
    struct msghdr h = { 0, 0, v, 2, 0, 0, 0 };
    (void)!sendmsg(sock, &h, MSG_NOSIGNAL);
}

static const char *const look_keys[][2] = {
    { "org.freedesktop.appearance", "color-scheme" },
    { "org.freedesktop.appearance", "accent-color" },
    { "org.gnome.desktop.interface", "text-scaling-factor" },
};

/* at start: each setting asked, told NOT, the monitor started (NOT_HOST_LOOK=0: none of it) */
static void look_start(int sock)
{
    const char *off = getenv("NOT_HOST_LOOK");
    if (off && !strcmp(off, "0"))
        return;
    for (size_t i = 0; i < sizeof look_keys / sizeof look_keys[0]; i++) {
        char *av[] = { "gdbus", "call", "--session", "--timeout", "2", "--dest", "org.freedesktop.portal.Desktop",
                       "--object-path", "/org/freedesktop/portal/desktop", "--method",
                       "org.freedesktop.portal.Settings.ReadOne", (char *)look_keys[i][0], (char *)look_keys[i][1], 0 };
        char *out = look_run(av);
        if (!out)
            return;                     /* (no gdbus) */
        if (!*out) {                    /* (an older portal: Read, the value in one more variant) */
            free(out);
            av[10] = "org.freedesktop.portal.Settings.Read";
            out = look_run(av);
        }
        if (out && *out)
            look_value(look_keys[i][1], out);
        free(out);
    }
    look_tell(sock);
    int p[2];
    if (pipe(p) < 0)
        return;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, p[1], 1);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addclose(&fa, p[0]);
    char *av[] = { "gdbus", "monitor", "--session", "--dest", "org.freedesktop.portal.Desktop", "--object-path",
                   "/org/freedesktop/portal/desktop", 0 };
    int r = posix_spawnp(&look_pid, "gdbus", &fa, 0, av, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(p[1]);
    if (r) {
        close(p[0]);
        return;
    }
    look_fd = p[0];
}

/* the monitor's output readable: its SettingChanged lines ("... SettingChanged ('NS', 'KEY', <VALUE>)") */
static void look_read(int sock)
{
    ssize_t k = read(look_fd, look_buf + look_n, sizeof look_buf - 1 - look_n);
    if (k <= 0) {                       /* (the monitor ended: no more changes) */
        close(look_fd);
        look_fd = -1;
        if (look_pid > 0)
            waitpid(look_pid, 0, WNOHANG);
        return;
    }
    look_n += (size_t)k;
    look_buf[look_n] = 0;
    int changed = 0;
    char *nl;
    while ((nl = strchr(look_buf, '\n'))) {
        *nl = 0;
        const char *s = strstr(look_buf, "SettingChanged (");
        if (s)
            for (size_t i = 0; i < sizeof look_keys / sizeof look_keys[0]; i++) {
                char want[128];
                snprintf(want, sizeof want, "'%s', '%s',", look_keys[i][0], look_keys[i][1]);
                const char *at = strstr(s, want);
                if (at)
                    changed |= look_value(look_keys[i][1], at + strlen(want));
            }
        size_t used = (size_t)(nl + 1 - look_buf);
        memmove(look_buf, nl + 1, look_n - used + 1);
        look_n -= used;
    }
    if (look_n >= sizeof look_buf - 1)
        look_n = 0;                     /* (a line too long: dropped) */
    if (changed)
        look_tell(sock);
}

/* the helper ends: the monitor too */
static void look_stop(void)
{
    if (look_pid > 0) {
        kill(look_pid, SIGTERM);
        waitpid(look_pid, 0, 0);
        look_pid = 0;
    }
}
