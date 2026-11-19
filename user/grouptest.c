/* Rainyday: isolation groups (ticket 0036). The IOMMU tells devices apart
   only as finely as the bus lets it: everything behind a PCI bridge (which
   puts its own requester id on their DMA) is one group, and so are devices
   that reach each other without ACS on the way up, and the functions of a
   multifunction device without ACS. The kernel lays the groups out as
   Linux does (/sys/kernel/iommu_groups/N/devices, each function's
   iommu_group link), and a gated device (driver vfio-pci) that shares its
   group is not confined by the IOMMU: its group node (/dev/vfio/N) opens
   only with CAP_SYS_RAWIO, as without an IOMMU.
     grouptest [-i] [GROUPS]
   prints the groups ("N:BB:DD.F,BB:DD.F N:..." in group order) and, given
   GROUPS, wants exactly those. As root, each gated device's node is opened
   without CAP_SYS_RAWIO: refused (EPERM) when its group holds others; with
   -i (interrupt remapping on, so a device alone is confined) opened when
   alone. Without an IOMMU the directory is there and empty. Prints
   "grouptest: ok". */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAXG 64
#define MAXD 32

static int fails;
static void fail(const char *what) { printf("grouptest: FAIL %s\n", what); fails++; }

static struct { int n, ndev; char dev[MAXD][13]; } groups[MAXG];
static int ngroups;

static int by_num(const void *a, const void *b)
{
    return *(const int *)a - *(const int *)b;
}

static int by_name(const void *a, const void *b)
{
    return strcmp(a, b);
}

/* a gated device's node opened without CAP_SYS_RAWIO, in a child: 0 or errno */
static int open_unprivileged(const char *path)
{
    pid_t pid = fork();
    if (pid == 0) {
        struct __user_cap_header_struct h = { _LINUX_CAPABILITY_VERSION_3, 0 };
        struct __user_cap_data_struct d[2];
        if (syscall(SYS_capget, &h, d) != 0)
            _exit(100);
        d[0].effective &= ~(1u << CAP_SYS_RAWIO);
        d[0].permitted &= ~(1u << CAP_SYS_RAWIO);
        if (syscall(SYS_capset, &h, d) != 0)
            _exit(101);
        int fd = open(path, O_RDWR);
        _exit(fd >= 0 ? 0 : errno);
    }
    int st;
    if (pid < 0 || waitpid(pid, &st, 0) != pid || !WIFEXITED(st))
        return -1;
    return WEXITSTATUS(st);
}

/* is the function's driver vfio-pci (Linux: its driver link; Rainyday:
   DRIVER= in its uevent) */
static int gated(const char *slot)
{
    char p[300], t[300];
    snprintf(p, sizeof p, "/sys/bus/pci/devices/%s/driver", slot);
    ssize_t n = readlink(p, t, sizeof t - 1);
    if (n > 0) {
        t[n] = 0;
        return strstr(t, "/vfio-pci") != 0;
    }
    snprintf(p, sizeof p, "/sys/bus/pci/devices/%s/uevent", slot);
    FILE *f = fopen(p, "r");
    int r = 0;
    while (f && fgets(t, sizeof t, f))
        r |= strcmp(t, "DRIVER=vfio-pci\n") == 0;
    if (f)
        fclose(f);
    return r;
}

int main(int argc, char **argv)
{
    int ir = argc > 1 && strcmp(argv[1], "-i") == 0;
    const char *want = argc > 1 + ir ? argv[1 + ir] : 0;
    DIR *d = opendir("/sys/kernel/iommu_groups");
    if (!d && access("/sys/kernel", F_OK) != 0) {     /* (sysfs not mounted yet: a bare initrd) */
        mkdir("/sys", 0755);
        mount("sysfs", "/sys", "sysfs", 0, 0);
        d = opendir("/sys/kernel/iommu_groups");
    }
    if (!d) {
        fail("no /sys/kernel/iommu_groups");
        return 1;
    }
    int nums[MAXG];
    struct dirent *e;
    while ((e = readdir(d)))
        if (e->d_name[0] >= '0' && e->d_name[0] <= '9' && ngroups < MAXG)
            nums[ngroups++] = atoi(e->d_name);
    closedir(d);
    qsort(nums, (size_t)ngroups, sizeof nums[0], by_num);
    char got[4096] = "";
    size_t at = 0;
    for (int g = 0; g < ngroups; g++) {
        char p[64];
        groups[g].n = nums[g];
        snprintf(p, sizeof p, "/sys/kernel/iommu_groups/%d/devices", nums[g]);
        DIR *dd = opendir(p);
        while (dd && (e = readdir(dd)))
            if (e->d_name[0] != '.' && groups[g].ndev < MAXD)
                snprintf(groups[g].dev[groups[g].ndev++], 13, "%.12s", e->d_name);
        if (dd)
            closedir(dd);
        if (!groups[g].ndev)
            fail("a group with no devices");
        qsort(groups[g].dev, (size_t)groups[g].ndev, sizeof groups[g].dev[0], by_name);
        at += (size_t)snprintf(got + at, sizeof got - at, "%s%d:", g ? " " : "", nums[g]);
        for (int k = 0; k < groups[g].ndev && at < sizeof got; k++)
            at += (size_t)snprintf(got + at, sizeof got - at, "%s%s", k ? "," : "", groups[g].dev[k] + 5);
        /* each function's link names its group */
        for (int k = 0; k < groups[g].ndev; k++) {
            char l[300], t[300], w[32];
            snprintf(l, sizeof l, "/sys/bus/pci/devices/%s/iommu_group", groups[g].dev[k]);
            ssize_t n = readlink(l, t, sizeof t - 1);
            snprintf(w, sizeof w, "/iommu_groups/%d", nums[g]);
            if (n <= 0 || (t[n] = 0, strlen(t) < strlen(w) || strcmp(t + strlen(t) - strlen(w), w) != 0)) {
                snprintf(l, sizeof l, "%s: its iommu_group link is not group %d", groups[g].dev[k], nums[g]);
                fail(l);
            }
        }
    }
    if (at >= sizeof got)
        at = sizeof got - 1;
    printf("grouptest: groups %s\n", ngroups ? got : "(none)");
    if (want && strcmp(want, got) != 0) {
        printf("grouptest: FAIL wanted %s\n", want);
        fails++;
    }
    /* a gated device: alone, or only for a trusted driver */
    int gates = 0;
    for (int g = 0; g < ngroups; g++)
        for (int k = 0; k < groups[g].ndev; k++) {
            if (!gated(groups[g].dev[k]))
                continue;
            gates++;
            char node[64], why[160];
            snprintf(node, sizeof node, "/dev/vfio/%d", groups[g].n);
            if (access(node, F_OK) != 0) {
                snprintf(why, sizeof why, "%s: no %s", groups[g].dev[k], node);
                fail(why);
                continue;
            }
            if (geteuid() != 0)
                continue;
            int r = open_unprivileged(node);
            int shared = groups[g].ndev > 1;
            printf("grouptest: %s gated, %s group %d: without CAP_SYS_RAWIO %s\n", groups[g].dev[k] + 5,
                   shared ? "in shared" : "alone in", groups[g].n, r == 0 ? "opened" : strerror(r));
            if (shared && r != EPERM) {
                snprintf(why, sizeof why, "%s shares group %d but opened without CAP_SYS_RAWIO", groups[g].dev[k],
                         groups[g].n);
                fail(why);
            }
            if (!shared && ir && r != 0) {
                snprintf(why, sizeof why, "%s alone in group %d (remapping on) refused", groups[g].dev[k],
                         groups[g].n);
                fail(why);
            }
        }
    if (gates)
        printf("grouptest: %d gated device%s checked%s\n", gates, gates > 1 ? "s" : "",
               geteuid() ? " (not root: nodes not opened)" : "");
    if (!fails)
        printf("grouptest: ok\n");
    return fails != 0;
}
