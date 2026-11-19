/* Rainyday: the kernel's stack protector stops a stack overflow (ticket
   0030). With selftest.probe=1, writing "smash" to /proc/sys/debug/probe
   makes the kernel overflow a buffer on its own stack: in a build with the
   protector that is a panic ("stack smashed"), which tools/smashtest.sh
   looks for on the console. A build without it says ENODEV. Not in the
   quick list (it ends the boot). */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

int main(void)
{
    int fd = open("/proc/sys/debug/probe", O_WRONLY);
    if (fd < 0) {
        printf("smashtest: no probe (boot with selftest.probe=1)\n");
        return 1;
    }
    printf("smashtest: smashing\n");
    fflush(stdout);
    if (write(fd, "smash", 5) < 0 && errno == ENODEV) {
        printf("smashtest: ok (no stack protector in this build)\n");
        return 0;
    }
    printf("smashtest: FAIL the kernel returned from a smashed stack\n");
    return 1;
}
