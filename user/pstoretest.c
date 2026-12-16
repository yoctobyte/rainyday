/* pstoretest (ticket 0148, tools/pstoretest.sh): the kernel's log kept in
   RAM across a warm reset (ramoops.mem_address=, mem_size= on the command
   line). First run: no log from before; a marker into the log, then a
   reboot. Second run: /sys/fs/pstore/console-ramoops-0 holds the first
   run's log, the marker in it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/reboot.h>
#include <sys/klog.h>
#include <dirent.h>
#include <sys/mount.h>
#include <sys/stat.h>

#define MARK "pstoretest: the first run's marker"

int main(void)
{
    static char buf[1 << 20];
    mkdir("/sys", 0755);
    mount("sysfs", "/sys", "sysfs", 0, 0);      /* (EBUSY: there already) */
    int fd = open("/sys/fs/pstore/console-ramoops-0", O_RDONLY);
    if (fd < 0) {
        int kn = klogctl(3, buf, sizeof buf - 1);   /* (SYSLOG_ACTION_READ_ALL) */
        buf[kn > 0 ? kn : 0] = 0;
        if (strstr(buf, "the run before's log")) {
            printf("pstoretest: FAIL the kernel kept a log from before, but /sys/fs/pstore/console-ramoops-0 is not there:");
            DIR *d = opendir("/sys/fs");
            for (struct dirent *e; d && (e = readdir(d)); )
                printf(" %s", e->d_name);
            printf("%s\n", d ? "" : " (no /sys/fs)");
            return 1;
        }
        int k = open("/dev/kmsg", O_WRONLY);
        if (k < 0 || write(k, MARK "\n", strlen(MARK) + 1) < 0) {
            printf("pstoretest: FAIL no /dev/kmsg\n");
            return 1;
        }
        /* 8 KiB of lines more: a log from before past kmalloc's small
           classes (2 KiB), so its copy is a large block (the NUC's panic,
           12-16: that copy made before vm_init lost its mapping) */
        for (int i = 0; i < 128; i++) {
            char l[80];
            int m = snprintf(l, sizeof l, "pstoretest: filler line %03d .........................................\n", i);
            if (write(k, l, (size_t)m) < 0)
                break;
        }
        printf("pstoretest: first run, marker written; rebooting\n");
        fflush(stdout);
        sync();
        reboot(RB_AUTOBOOT);
        printf("pstoretest: FAIL reboot\n");
        return 1;
    }
    long n = 0, r;
    while (n < (long)sizeof buf - 1 && (r = read(fd, buf + n, sizeof buf - 1 - n)) > 0)
        n += r;
    buf[n] = 0;
    char *m = strstr(buf, MARK);
    if (!m || !strstr(buf, "rainyday: starting /init")) {
        printf("pstoretest: FAIL the log from before (%ld bytes) lacks the marker or the boot's lines\n", n);
        return 1;
    }
    if (strstr(buf, "<6>") || strstr(buf, "<12>")) {
        printf("pstoretest: FAIL the log from before has '<p>' prefixes\n");
        return 1;
    }
    printf("pstoretest: the run before's log, %ld bytes, its marker found\n", n);
    printf("pstoretest: ok\n");
    return 0;
}
