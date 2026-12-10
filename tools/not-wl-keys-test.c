/* not-wl's keyboard (ticket 0084, the host's layouts) on the host, without a compositor: not-wl.c's own code
   given keymaps as a compositor sends them (XKB's text: xkbcomp's, the form libxkbcommon writes), its layouts
   told NOT (BKM_LAYOUT: names, variants, the group) and the characters keys type in each group, shifted, with
   AltGr, Caps Lock. Run by tools/not-wl-keys-test.sh (needs xkbcomp and xkeyboard-config's data).
     not-wl-keys-test */
#define main not_wl_main
#include "../not/not-wl.c"
#undef main

static int fails, peer;

static void ok(const char *what, int good)
{
    printf("not-wl-keys-test: %s%s\n", good ? "" : "FAIL ", what);
    fails += !good;
}

/* a keymap compiled from its symbols' include line, given to not-wl as the compositor's */
static int load(const char *symbols)
{
    char km[64] = "/tmp/not-wl-keys.XXXXXX", cmd[512];
    int fd = mkstemp(km);
    if (fd < 0)
        return 0;
    dprintf(fd, "xkb_keymap { xkb_keycodes { include \"evdev+aliases(qwerty)\" }; xkb_types { include \"complete\" };"
                " xkb_compat { include \"complete\" }; xkb_symbols { include \"%s\" }; };\n", symbols);
    close(fd);
    snprintf(cmd, sizeof cmd, "xkbcomp -w0 -xkb %s %s.xkb", km, km);
    int r = system(cmd);
    unlink(km);
    strcat(km, ".xkb");
    FILE *f = r ? 0 : fopen(km, "r");
    static char t[1 << 20];
    size_t n = f ? fread(t, 1, sizeof t - 1, f) : 0;
    if (f)
        fclose(f);
    unlink(km);
    t[n] = 0;
    if (!n)
        return 0;
    kmap_read(t, n);
    return 1;
}

static uint8_t km[64 * 20];             /* (the BKM_KEYMAP told before it) */
static uint32_t kmn;

/* the keymap's key at scan code sc: VK, the characters at levels 0 and 2 (AltGr); 0: not in it */
static int km_key(uint32_t sc, uint32_t *vk, uint32_t *c0, uint32_t *c2)
{
    for (uint32_t at = 0; at + 20 <= kmn; at += 20)
        if (km[at] == sc) {
            *vk = km[at + 1];
            memcpy(c0, km + at + 4, 4);
            memcpy(c2, km + at + 12, 4);
            return 1;
        }
    return 0;
}

/* the BKM_LAYOUT told (its BKM_KEYMAP first, kept): its body, its group */
static int told(const char *want, int group)
{
    struct bkmsg m;
    char b[256] = "";
    struct pollfd p = { peer, POLLIN, 0 };
    for (;;) {
        if (poll(&p, 1, 1000) != 1 || recv(peer, &m, sizeof m, MSG_WAITALL) != (ssize_t)sizeof m)
            return 0;
        if (m.type != BKM_KEYMAP)
            break;
        if (m.len > sizeof km || recv(peer, km, m.len, MSG_WAITALL) != (ssize_t)m.len)
            return 0;
        kmn = m.len;
    }
    if (m.type != BKM_LAYOUT || m.len >= sizeof b || recv(peer, b, m.len, MSG_WAITALL) != (ssize_t)m.len)
        return 0;
    if (strcmp(b, want) || m.kind != group)
        printf("not-wl-keys-test: (told \"%s\" group %d)\n", b, m.kind);
    return !strcmp(b, want) && m.kind == group;
}

int main(void)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv))
        return 1;
    sock = sv[0], peer = sv[1], greeted = 1;
    if (!load("pc+us+de(nodeadkeys):2+inet(evdev)")) {
        printf("not-wl-keys-test: FAIL no keymap (xkbcomp?)\n");
        return 1;
    }
    ok("layouts told (us,de; de's variant)", told("us,de\n,nodeadkeys", 0));
    ok("first group: US y", char_of(21) == 'y');
    uint32_t kv, k0, k2;
    ok("its keymap told: y at 0x15 (VK_Y)", km_key(0x15, &kv, &k0, &k2) && kv == 'Y' && k0 == 'y');
    kgroup = 1;
    layout_tell();                      /* (as the modifiers event's group switch does) */
    ok("German's told on the switch", told("us,de\n,nodeadkeys", 1));
    ok("German's keymap: z at 0x15 (VK_Z), @ with AltGr on Q",
       km_key(0x15, &kv, &k0, &k2) && kv == 'Z' && k0 == 'z' && km_key(0x10, &kv, &k0, &k2) && k2 == '@');
    ok("second group: German z on US y's key", char_of(21) == 'z');
    ok("German u diaeresis", char_of(26) == 0xFC);
    mods = 1;
    ok("shifted: U diaeresis", char_of(26) == 0xDC);
    mods = 0x80;
    ok("AltGr: German @ on Q", char_of(16) == '@');
    mods = 0;
    locked = 2;
    ok("Caps Lock: U diaeresis", char_of(26) == 0xDC);
    locked = 0;
    ok("a key only the first group has: its", char_of(1) == 27);
    kgroup = 0;
    if (!load("pc+ru+inet(evdev)+group(alt_shift_toggle)")) {
        printf("not-wl-keys-test: FAIL no Russian keymap\n");
        return 1;
    }
    ok("Russian told (an option's file skipped)", told("ru\n", 0));
    ok("Cyrillic short i on Q's key", char_of(16) == 0x439);
    ok("Russian's keymap: short i at 0x10, VK_Q", km_key(0x10, &kv, &k0, &k2) && kv == 'Q' && k0 == 0x439);
    mods = 1;
    ok("its capital", char_of(16) == 0x419);
    mods = 0;
    locked = 2;
    ok("Caps Lock: its capital", char_of(16) == 0x419);
    printf("not-wl-keys-test: %s\n", fails ? "FAILED" : "PASS");
    return fails != 0;
}
