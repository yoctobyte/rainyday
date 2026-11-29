/* Rainyday: kernel/lib/wpa.c on the host, for tools/wpatest.py. Lines:
   "psk PASS SSID" (hex both) -> the PMK; "start PMK AA SPA" -> "ok";
   "rx FRAME NONCE" -> "FLAGS REPLY TK GTK IDX TX RSC" (FLAGS -1 or 0:
   just that); "parse IE" -> "PROTO PAIRWISE GROUP AKM CAPS MGMT" or "-". */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../kernel/lib/wpa.h"

static int unhex(const char *s, uint8_t *o, size_t cap, size_t *n)
{
    size_t l = strlen(s);
    if (l == 1 && s[0] == '.') {
        *n = 0;
        return 0;
    }
    if (l % 2 || l / 2 > cap)
        return -1;
    for (size_t i = 0; i < l / 2; i++) {
        unsigned v;
        if (sscanf(s + 2 * i, "%2x", &v) != 1)
            return -1;
        o[i] = (uint8_t)v;
    }
    *n = l / 2;
    return 0;
}

static void hex(const uint8_t *p, size_t n)
{
    if (!n)
        printf(".");
    for (size_t i = 0; i < n; i++)
        printf("%02x", p[i]);
}

int main(void)
{
    static struct wpa_sta st;
    char line[8192];
    static uint8_t a[4][2048];
    size_t al[4];
    while (fgets(line, sizeof line, stdin)) {
        char *op = strtok(line, " \n"), *t;
        int n = 0;
        while (op && n < 4 && (t = strtok(0, " \n")))
            if (unhex(t, a[n], sizeof a[n] - 1, &al[n]) == 0)
                n++;
        if (!op)
            continue;
        if (!strcmp(op, "psk") && n == 2) {
            uint8_t pmk[32];
            a[0][al[0]] = 0;
            if (wpa_psk((char *)a[0], a[1], al[1], pmk) < 0)
                printf("-");
            else
                hex(pmk, 32);
        } else if (!strcmp(op, "start") && n == 3) {
            wpa_start(&st, a[0], a[1], a[2]);
            printf("ok");
        } else if (!strcmp(op, "rx") && n == 2) {
            uint8_t reply[256];
            size_t rl = 0;
            int f = wpa_rx(&st, a[0], al[0], a[1], reply, &rl);
            printf("%d", f);
            if (f > 0) {
                printf(" ");
                hex(reply, f & WPA_SEND ? rl : 0);
                printf(" ");
                hex(st.tk, 16);
                printf(" ");
                hex(st.gtk, st.gtk_len);
                printf(" %d %d ", st.gtk_idx, st.gtk_tx);
                hex(st.gtk_rsc, 6);
            }
        } else if (!strcmp(op, "parse") && n == 1) {
            struct wpa_ie_info i;
            if (wpa_parse_rsn(a[0], al[0], &i) < 0)
                printf("-");
            else
                printf("%d %d %d %d %d %d", i.proto, i.pairwise, i.group, i.key_mgmt, i.capabilities, i.mgmt_group);
        } else {
            printf("?");
        }
        printf("\n");
        fflush(stdout);
    }
    return 0;
}
