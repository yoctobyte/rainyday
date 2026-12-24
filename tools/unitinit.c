/* An /init for tools/units.sh where no busybox runs (BARE=1; mips's P5600: OpenWrt's is
   MIPS16 code, which that CPU has not, and which QEMU 10 dies of): runs the
   programs that /tests lists, one after another, as units.sh's script does. */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void)
{
    char line[256];
    mount("tmpfs", "/tmp", "tmpfs", 0, 0);
    mkdir("/sys", 0755);
    mount("sysfs", "/sys", "sysfs", 0, 0);
    FILE *f = fopen("/tests", "re");
    if (chdir("/tmp") < 0 || !f)
        return 1;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        fflush(stdout);
        pid_t p = fork();
        if (p == 0) {
            char *argv[] = { line, 0 }, *envp[] = { "PATH=/bin:/sbin", "HOME=/", "TERM=linux", "SHLVL=1", "PWD=/tmp", 0 };
            execve(line, argv, envp);
            perror(line);
            _exit(127);
        }
        int st;
        while (waitpid(-1, &st, 0) != p)
            ;
        if (WIFSIGNALED(st))
            printf("%s: killed by signal %d\n", line, WTERMSIG(st));
    }
    printf("UNITS-DONE\n");
    fflush(stdout);
    return 0;
}
