/* Rainyday: the guest half of tools/sysrqcheck.sh (ticket 0062): all of
   SysRq allowed, a wait while the host presses keys and sends a BREAK,
   then the default mask (176: no t) and a wait again */
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>

static void mask(const char *m)
{
    int fd = open("/proc/sys/kernel/sysrq", O_WRONLY);
    (void)!write(fd, m, 3);
    close(fd);
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    mask("1\n\n");
    printf("sysrqwait: ready\n");
    sleep(8);
    mask("176");
    printf("sysrqwait: masked\n");
    sleep(5);
    printf("sysrqwait: done\n");
    return 0;
}
