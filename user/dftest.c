/* Rainyday: a double fault gets a stack of its own (ticket 0030). With
   selftest.probe=1, writing "doublefault" to /proc/sys/debug/probe makes
   the kernel push onto a non-canonical stack pointer: the fault cannot be
   delivered on that stack, which is a double fault. On its IST stack the
   kernel panics with "double fault" (tools/smashtest.sh looks for it);
   without one the machine would reset without a word. Not in the quick
   list (it ends the boot). */
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

int main(void)
{
    int fd = open("/proc/sys/debug/probe", O_WRONLY);
    if (fd < 0) {
        printf("dftest: no probe (boot with selftest.probe=1)\n");
        return 1;
    }
    printf("dftest: faulting\n");
    fflush(stdout);
    write(fd, "doublefault", 11);
    printf("dftest: FAIL the kernel came back\n");
    return 1;
}
