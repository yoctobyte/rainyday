/* not/hostdlg.h on the host (ticket 0122): the colour and message box programs' arguments and answers, without
   running them. cc -Inot tools/hostdlg-test.c && ./a.out */
#include "hostdlg.h"

static int fails;
static void check(const char *what, int ok)
{
    printf("hostdlg-test: %s%s\n", ok ? "" : "FAIL ", what);
    fails += !ok;
}

static void joined(char **av, int n, char *o, size_t room)
{
    size_t k = 0;
    o[0] = 0;
    for (int i = 0; i < n && k + 2 < room; i++)
        k += (size_t)snprintf(o + k, room - k, "%s%s", i ? "|" : "", av[i]);
}

int main(void)
{
    static char args[64][1024];
    char *av[80], line[2048], body[8];
    const char *f[2] = { "Cap", "Text" };
    uint32_t n;
    int32_t a0;
    char c[8];
    check("colour #rrggbb", hd_colour("#A0b1C2\n", c) && !strcmp(c, "#a0b1c2"));
    check("colour #rrrrggggbbbb (zenity 3)", hd_colour("#ffff80000000", c) && !strcmp(c, "#ff8000"));
    check("colour rgb() (zenity 4)", hd_colour("rgb(16,32,48)", c) && !strcmp(c, "#102030"));
    check("colour rgba()", hd_colour("rgba(1,2,3,0.5)", c) && !strcmp(c, "#010203"));
    check("colour: junk refused", !hd_colour("blue", c) && !hd_colour("#12", c));
    int k = hostdlg_argv(HD_ZENITY, 4, f, 2, 3 /* MB_YESNOCANCEL */, args, av, 0);
    joined(av, k, line, sizeof line);
    check("zenity yes/no/cancel: OK Yes, Cancel Cancel, extra No",
          !strcmp(line, "zenity|--question|--title=Cap|--text=Text|--no-markup|--ok-label=Yes|--cancel-label=Cancel|--extra-button=No"));
    check("zenity: OK pressed IDYES", hostdlg_parse(HD_ZENITY, 4, 0, "", 0, 3, body, &n, &a0) == 0 && a0 == 6);
    check("zenity: the extra No IDNO", hostdlg_parse(HD_ZENITY, 4, 1, "No\n", 3, 3, body, &n, &a0) == 0 && a0 == 7);
    check("zenity: closed IDCANCEL", hostdlg_parse(HD_ZENITY, 4, 1, "", 0, 3, body, &n, &a0) == 0 && a0 == 2);
    check("zenity: not there", hostdlg_parse(HD_ZENITY, 4, 127, "", 0, 3, body, &n, &a0) < 0);
    k = hostdlg_argv(HD_ZENITY, 4, f, 2, 0x30 /* MB_OK | MB_ICONWARNING */, args, av, 0);
    joined(av, k, line, sizeof line);
    check("zenity OK warning: --warning", !strcmp(line, "zenity|--warning|--title=Cap|--text=Text|--no-markup|--ok-label=OK"));
    k = hostdlg_argv(HD_KDIALOG, 4, f, 2, 6 /* MB_CANCELTRYCONTINUE */, args, av, 0);
    joined(av, k, line, sizeof line);
    check("kdialog cancel/try again/continue: yes Try Again, no Continue, cancel Cancel",
          !strcmp(line, "kdialog|--title|Cap|--yesnocancel|Text|--yes-label|Try Again|--no-label|Continue|--cancel-label|Cancel"));
    check("kdialog: 0 IDTRYAGAIN, 1 IDCONTINUE, 2 IDCANCEL",
          hostdlg_parse(HD_KDIALOG, 4, 0, "", 0, 6, body, &n, &a0) == 0 && a0 == 10 &&
          hostdlg_parse(HD_KDIALOG, 4, 1, "", 0, 6, body, &n, &a0) == 0 && a0 == 11 &&
          hostdlg_parse(HD_KDIALOG, 4, 2, "", 0, 6, body, &n, &a0) == 0 && a0 == 2);
    k = hostdlg_argv(HD_KDIALOG, 4, f, 2, 4 /* MB_YESNO */, args, av, 0);
    joined(av, k, line, sizeof line);
    check("kdialog yes/no", !strcmp(line, "kdialog|--title|Cap|--yesno|Text|--yes-label|Yes|--no-label|No"));
    check("kdialog yes/no: 1 IDNO, 2 not there", hostdlg_parse(HD_KDIALOG, 4, 1, "", 0, 4, body, &n, &a0) == 0 &&
          a0 == 7 && hostdlg_parse(HD_KDIALOG, 4, 2, "", 0, 4, body, &n, &a0) < 0);
    const char *fc[2] = { "", "#102030" };
    k = hostdlg_argv(HD_KDIALOG, 3, fc, 2, 0, args, av, 0);
    joined(av, k, line, sizeof line);
    check("kdialog colour", !strcmp(line, "kdialog|--getcolor|--default|#102030|--title|Color"));
    check("zenity colour answered rgb()", hostdlg_parse(HD_ZENITY, 3, 0, "rgb(1,2,3)\n", 11, 0, body, &n, &a0) == 0 &&
          !strcmp(body, "#010203") && n == 8);
    check("colour cancelled", hostdlg_parse(HD_KDIALOG, 3, 1, "", 0, 0, body, &n, &a0) == 1);
    check("the portal: neither", !hostdlg_argv(HD_PORTAL, 3, fc, 2, 0, args, av, 0) &&
          !hostdlg_argv(HD_PORTAL, 4, f, 2, 0, args, av, 0));
    printf("hostdlg-test: %s\n", fails ? "FAILED" : "PASS");
    return fails != 0;
}
