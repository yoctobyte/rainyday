/* The host's colour chooser and message box (ticket 0122), for NOT's display helpers (not-x11, not-wl): BKM_FILEDIALOG
   kinds 3 (comdlg32's ChooseColor: the strings its title and the colour first shown, "#rrggbb") and 4 (user32's
   MessageBox: its caption and text; a[0] its MB_ style), run as the file chooser's programs are, in turn:
   $NOT_FILE_CHOOSER (the contract: "color" TITLE #RRGGBB, the colour on stdout; "message" CAPTION TEXT STYLE, the
   button's ID on stdout (IDOK 1 ... IDCONTINUE 11); exit 0 answered, 1 cancelled or closed, else not here), zenity,
   kdialog. The portal has neither (its PickColor picks from the screen). A message box closed: its Cancel button's
   answer when it has one (Windows' Escape), else its last (Windows has no close then). */
#ifndef NOT_HOSTDLG_H
#define NOT_HOSTDLG_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { HD_CUSTOM, HD_PORTAL, HD_ZENITY, HD_KDIALOG };

/* a message box's buttons by its style's MB_TYPEMASK: their IDs in Windows' order */
static int hd_buttons(uint32_t style, int id[3])
{
    static const int sets[7][4] = {
        { 1, 1 }, { 2, 1, 2 }, { 3, 3, 4, 5 }, { 3, 6, 7, 2 }, { 2, 6, 7 }, { 2, 4, 2 }, { 3, 2, 10, 11 },
    };
    uint32_t t = style & 0xF;
    const int *s = sets[t < 7 ? t : 0];
    for (int i = 0; i < s[0]; i++)
        id[i] = s[1 + i];
    return s[0];
}

static const char *hd_label(int id)
{
    switch (id) {
    case 1: return "OK";
    case 2: return "Cancel";
    case 3: return "Abort";
    case 4: return "Retry";
    case 5: return "Ignore";
    case 6: return "Yes";
    case 7: return "No";
    case 10: return "Try Again";
    case 11: return "Continue";
    }
    return "OK";
}

/* the answer when it is closed */
static int hd_closed(int n, const int *id)
{
    for (int i = 0; i < n; i++)
        if (id[i] == 2)
            return 2;
    return id[n - 1];
}

/* the arguments for program prog (HD_*) from av[na] on (a custom one's command already there); the new count, or
   0: this program does not do this kind. f: the request's strings (nf of them), style a[0] */
static int hostdlg_argv(int prog, int kind, const char *const *f, int nf, uint32_t style, char args[][1024], char **av,
                        int na)
{
    const char *s0 = nf > 0 ? f[0] : "", *s1 = nf > 1 ? f[1] : "";
    if (prog == HD_PORTAL || (kind != 3 && kind != 4))
        return 0;
    if (prog == HD_CUSTOM) {
        av[na++] = kind == 3 ? "color" : "message";
        av[na++] = (char *)s0, av[na++] = (char *)s1;
        if (kind == 4) {
            snprintf(args[40], sizeof args[40], "%u", (unsigned)style);
            av[na++] = args[40];
        }
        av[na] = 0;
        return na;
    }
    if (kind == 3) {
        const char *col = s1[0] == '#' ? s1 : "#000000";
        if (prog == HD_ZENITY) {
            av[na++] = "zenity", av[na++] = "--color-selection";
            snprintf(args[40], sizeof args[40], "--title=%s", s0[0] ? s0 : "Color");
            snprintf(args[41], sizeof args[41], "--color=%s", col);
            av[na++] = args[40], av[na++] = args[41];
        } else {
            av[na++] = "kdialog", av[na++] = "--getcolor", av[na++] = "--default", av[na++] = (char *)col;
            av[na++] = "--title", av[na++] = (char *)(s0[0] ? s0 : "Color");
        }
        av[na] = 0;
        return na;
    }
    int id[3], n = hd_buttons(style, id), cl = hd_closed(n, id);
    uint32_t icon = style & 0xF0;           /* (0x10 an error, 0x20 a question, 0x30 a warning, 0x40 information) */
    if (prog == HD_ZENITY) {
        av[na++] = "zenity";
        av[na++] = n == 1 ? (icon == 0x10 ? "--error" : icon == 0x30 ? "--warning" : "--info") : "--question";
        snprintf(args[40], sizeof args[40], "--title=%s", s0);
        snprintf(args[41], sizeof args[41], "--text=%s", s1);
        av[na++] = args[40], av[na++] = args[41], av[na++] = "--no-markup";
        snprintf(args[42], sizeof args[42], "--ok-label=%s", hd_label(id[0]));
        av[na++] = args[42];
        if (n > 1) {
            snprintf(args[43], sizeof args[43], "--cancel-label=%s", hd_label(cl));
            av[na++] = args[43];
            for (int i = 1, e = 44; i < n; i++)  /* (the others: extra buttons, their label on stdout) */
                if (id[i] != cl) {
                    snprintf(args[e], sizeof args[e], "--extra-button=%s", hd_label(id[i]));
                    av[na++] = args[e++];
                }
        }
        av[na] = 0;
        return na;
    }
    av[na++] = "kdialog", av[na++] = "--title", av[na++] = (char *)s0;   /* (kdialog: its exit 0, 1, 2 the buttons) */
    if (n == 1)
        av[na++] = icon == 0x10 ? "--error" : icon == 0x30 ? "--sorry" : "--msgbox", av[na++] = (char *)s1;
    else {
        int yes = id[0] == cl ? id[1] : id[0], no = -1;
        for (int i = 0; i < n; i++)
            if (id[i] != yes && id[i] != cl)
                no = id[i];
        if (n == 2) {
            av[na++] = icon == 0x30 ? "--warningyesno" : "--yesno", av[na++] = (char *)s1;
            av[na++] = "--yes-label", av[na++] = (char *)hd_label(yes);
            av[na++] = "--no-label", av[na++] = (char *)hd_label(cl);
        } else {
            av[na++] = icon == 0x30 ? "--warningyesnocancel" : "--yesnocancel", av[na++] = (char *)s1;
            av[na++] = "--yes-label", av[na++] = (char *)hd_label(yes);
            av[na++] = "--no-label", av[na++] = (char *)hd_label(no);
            av[na++] = "--cancel-label", av[na++] = (char *)hd_label(cl);
        }
    }
    av[na] = 0;
    return na;
}

/* a colour as the programs give it ("#rrggbb", "#rrrrggggbbbb", "rgb(r,g,b)", "rgba(r,g,b,a)") as "#rrggbb"; 0: none */
static int hd_colour(const char *s, char out[8])
{
    unsigned r, g, b;
    while (*s == ' ')
        s++;
    size_t k = strcspn(s, "\r\n ");
    if (s[0] == '#' && (k == 7 || k == 13)) {
        char h[5] = { 0 };
        int w = k == 7 ? 2 : 4;
        unsigned v[3];
        for (int i = 0; i < 3; i++) {
            memcpy(h, s + 1 + i * w, (size_t)w);
            h[w] = 0;
            char *e;
            v[i] = (unsigned)strtoul(h, &e, 16);
            if (*e)
                return 0;
            if (w == 4)
                v[i] >>= 8;
        }
        snprintf(out, 8, "#%02x%02x%02x", v[0] & 255, v[1] & 255, v[2] & 255);
        return 1;
    }
    if ((sscanf(s, "rgb(%u,%u,%u)", &r, &g, &b) == 3 || sscanf(s, "rgba(%u,%u,%u", &r, &g, &b) == 3) &&
        r < 256 && g < 256 && b < 256) {
        snprintf(out, 8, "#%02x%02x%02x", r, g, b);
        return 1;
    }
    return 0;
}

/* program prog's answer (its exit code, its stdout) as BKM_FILEDIALOG's: 0 answered (body the colour, *a0 the
   button), 1 cancelled; -1: it is not here (the next program) */
static int hostdlg_parse(int prog, int kind, int code, const char *out, uint32_t outlen, uint32_t style, char *body,
                         uint32_t *n, int32_t *a0)
{
    char o[256];
    snprintf(o, sizeof o, "%.*s", (int)(outlen < sizeof o - 1 ? outlen : sizeof o - 1), out);
    o[strcspn(o, "\r\n")] = 0;
    *n = 0, *a0 = 0;
    if (kind == 3) {
        if (code == 1)
            return 1;
        if (code != 0)
            return -1;
        char c[8];
        if (!hd_colour(o, c))
            return 1;                   /* (nothing it gave: as cancelled) */
        memcpy(body, c, 8);
        *n = 8;
        return 0;
    }
    int id[3], nb = hd_buttons(style, id), cl = hd_closed(nb, id);
    if (prog == HD_CUSTOM) {
        if (code != 0 && code != 1)
            return -1;
        int v = code == 0 ? atoi(o) : cl;
        *a0 = cl;
        for (int i = 0; i < nb; i++)
            if (id[i] == v)
                *a0 = v;
        return 0;
    }
    if (prog == HD_ZENITY) {
        if (code != 0 && code != 1)
            return -1;
        if (nb == 1 || code == 0) {
            *a0 = id[0];
            return 0;
        }
        *a0 = cl;                       /* (closed, or its cancel label) */
        for (int i = 0; i < nb; i++)
            if (o[0] && !strcmp(o, hd_label(id[i])))
                *a0 = id[i];
        return 0;
    }
    if (code < 0 || code > (nb == 1 ? 1 : nb - 1))
        return -1;                      /* (kdialog: 0, 1, 2 its buttons; anything else not here) */
    if (nb == 1) {
        *a0 = id[0];
        return 0;
    }
    int yes = id[0] == cl ? id[1] : id[0], no = -1;
    for (int i = 0; i < nb; i++)
        if (id[i] != yes && id[i] != cl)
            no = id[i];
    *a0 = code == 0 ? yes : nb == 2 ? cl : code == 1 ? no : cl;
    return 0;
}
#endif
