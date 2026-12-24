/* Rainyday: the guest half of tools/serialrxtest.sh: lines that arrive on
   the serial console in one burst (a test typing a command, 170 bytes in one
   write) come back in order, cooked and echoed as a getty leaves the line.
   Reported 12-24: neighbouring characters swapped, at 4 CPUs. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <termios.h>

#define PAT "abcdefghijklmnopqrstuvwxyz0123456789"

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    int fd = open("/dev/ttyS0", O_RDWR | O_NOCTTY);
    if (fd < 0) {
        printf("serialrxtest: FAIL no /dev/ttyS0\n");
        return 1;
    }
    struct termios t;
    tcgetattr(fd, &t);
    t.c_lflag |= ICANON | ECHO;
    t.c_iflag |= ICRNL;
    tcsetattr(fd, TCSANOW, &t);
    tcflush(fd, TCIFLUSH);
    char want[256];
    snprintf(want, sizeof want, "%s%s%s%s%s\n", PAT, PAT, PAT, PAT, "xyz");
    printf("serialrxtest: ready\n");
    int bad = 0;
    for (int i = 0; i < 5; i++) {
        char buf[512];
        ssize_t n = read(fd, buf, sizeof buf - 1);
        if (n < 0)
            n = 0;
        buf[n] = 0;
        if (strcmp(buf, want)) {
            printf("serialrxtest: line %d FAIL: %zd bytes: %s", i, n, buf);
            bad++;
        } else
            printf("serialrxtest: line %d ok\n", i);
    }
    printf(bad ? "serialrxtest: FAILED\n" : "serialrxtest: ok\n");
    return bad != 0;
}
