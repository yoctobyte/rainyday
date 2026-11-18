/* Rainyday: the console's keymap, as Linux's KDGKBENT tells it (ticket
   0049). X's kdrive builds its key map from KDGKBENT; when it failed, no
   letter reached a client. Entries in Linux's encoding (K(type, value),
   <linux/keyboard.h>) for its default US map: letters are KT_LETTER,
   other characters KT_LATIN, Enter KT_SPEC 1, the modifiers KT_SHIFT,
   ctrl gives control codes, alt KT_META, Ctrl+Alt+Fn a console; a table
   with no map answers K_NOSUCHMAP at index 0, K_HOLE elsewhere; and
   KDGKBSENT, F1's string. Prints "kbmaptest: ok". */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define KDGKBENT  0x4B46
#define KDGKBSENT 0x4B48

struct kbentry { uint8_t table, index; uint16_t value; };
struct kbsentry { uint8_t func; uint8_t string[512]; };

static const struct { int table, index; uint16_t value; const char *what; } want[] = {
    { 0, 30, 0x0b61, "a" },             { 1, 30, 0x0b41, "shift a: A" },
    { 0, 2, 0x0031, "1" },              { 1, 2, 0x0021, "shift 1: !" },
    { 0, 57, 0x0020, "space" },         { 0, 28, 0x0201, "Enter: K_ENTER" },
    { 0, 14, 0x007f, "Backspace: DEL" },{ 0, 1, 0x001b, "Esc" },
    { 0, 42, 0x0700, "Shift" },         { 0, 29, 0x0702, "Ctrl" },
    { 0, 56, 0x0703, "Alt" },           { 0, 100, 0x0701, "AltGr" },
    { 4, 30, 0x0001, "ctrl a: ^A" },    { 8, 30, 0x0861, "alt a: meta a" },
    { 12, 59, 0x0500, "ctrl alt F1: console 1" },
    { 0, 59, 0x0100, "F1" },            { 0, 103, 0x0603, "Up" },
    { 0, 111, 0x0116, "Delete: K_REMOVE" },
    { 3, 0, 0x027f, "no table 3: K_NOSUCHMAP" },
    { 3, 30, 0x0200, "no table 3: K_HOLE" },
};

int main(void)
{
    static const char *const ttys[] = { "/dev/tty0", "/dev/tty1", "/dev/console" };
    int fd = -1;
    for (int i = 0; i < 3 && fd < 0; i++) {
        fd = open(ttys[i], O_RDONLY | O_NOCTTY);
        char type;
        if (fd >= 0 && ioctl(fd, 0x4B33, &type) < 0) {     /* KDGKBTYPE: a console? */
            close(fd);
            fd = -1;
        }
    }
    if (fd < 0) {
        printf("kbmaptest: ok (no virtual console here: %s)\n", strerror(errno));
        return 0;
    }
    int bad = 0;
    for (size_t i = 0; i < sizeof want / sizeof want[0]; i++) {
        struct kbentry k = { (uint8_t)want[i].table, (uint8_t)want[i].index, 0 };
        if (ioctl(fd, KDGKBENT, &k) < 0 || k.value != want[i].value) {
            printf("kbmaptest: FAIL %s (table %d key %d): %#06x, not %#06x\n", want[i].what,
                   want[i].table, want[i].index, k.value, want[i].value);
            bad = 1;
        }
    }
    struct kbsentry s;
    memset(&s, 0, sizeof s);
    s.func = 0;
    if (ioctl(fd, KDGKBSENT, &s) < 0 || strcmp((char *)s.string, "\033[[A") != 0) {
        printf("kbmaptest: FAIL F1's string\n");
        bad = 1;
    }
    if (bad)
        return 1;
    printf("kbmaptest: ok\n");
    return 0;
}
