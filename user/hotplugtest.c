/* PCI hotplug as user space sees it (tools/hotplugtest.sh, ticket 0067):
   the add and remove uevents (NETLINK_KOBJECT_UEVENT, SUBSYSTEM=pci) of a
   function QEMU's device_add puts in a slot and device_del takes away
   (ACPI: the slot's Notify, then _EJ0), and its sysfs directory there
   while it is, with a memory BAR given an address. Twice in the same
   slot: the first time handed to the device gate (driver_override
   vfio-pci, drivers_probe), as a user-space driver's manager would, and
   let go of by the eject; the second time left driverless. */
#include <dirent.h>
#include <linux/netlink.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int fd;

/* the next pci event; its action in act, its slot in slot */
static int next(char *act, char *slot)
{
    char b[2048];
    for (;;) {
        ssize_t n = recv(fd, b, sizeof b - 1, 0);
        if (n <= 0)
            return -1;
        b[n] = 0;
        int pci = 0;
        *slot = 0;
        char *at = strchr(b, '@');
        if (!at)
            continue;
        snprintf(act, 16, "%.*s", (int)(at - b), b);
        for (char *p = b; p < b + n; p += strlen(p) + 1) {
            if (!strcmp(p, "SUBSYSTEM=pci"))
                pci = 1;
            if (!strncmp(p, "PCI_SLOT_NAME=", 14))
                snprintf(slot, 32, "%s", p + 14);
        }
        printf("hotplugtest: event %s", b);
        for (char *p = b + strlen(b) + 1; p < b + n; p += strlen(p) + 1)
            printf(" %s", p);
        printf("\n");
        if (pci && *slot)
            return 0;
    }
}

static int put(const char *path, const char *v)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    int ok = fputs(v, f) >= 0;
    return fclose(f) == 0 && ok ? 0 : -1;
}

static int has_driver(const char *slot, const char *drv)
{
    char p[128], b[256];
    snprintf(p, sizeof p, "/sys/bus/pci/devices/%s/uevent", slot);
    FILE *f = fopen(p, "r");
    int yes = 0;
    while (f && fgets(b, sizeof b, f))
        if (!strncmp(b, "DRIVER=", 7) && !strncmp(b + 7, drv, strlen(drv)))
            yes = 1;
    if (f)
        fclose(f);
    return yes;
}

static int readhex(const char *slot, const char *file, unsigned long *v)
{
    char p[128], b[64];
    snprintf(p, sizeof p, "/sys/bus/pci/devices/%s/%s", slot, file);
    FILE *f = fopen(p, "r");
    if (!f)
        return -1;
    int ok = fgets(b, sizeof b, f) != 0;
    fclose(f);
    *v = strtoul(b, 0, 16);
    return ok ? 0 : -1;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    fd = socket(AF_NETLINK, SOCK_DGRAM, NETLINK_KOBJECT_UEVENT);
    struct sockaddr_nl a = { .nl_family = AF_NETLINK, .nl_groups = 1 };
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        perror("hotplugtest: netlink");
        return 1;
    }
    char act[16], slot[32];
    /* the chipset's functions are never the gate's: the host bridge at 00:00.0
       (pc and q35) refused (the second audit's low list) */
    put("/sys/bus/pci/devices/0000:00:00.0/driver_override", "vfio-pci");
    put("/sys/bus/pci/drivers_probe", "0000:00:00.0");
    if (has_driver("0000:00:00.0", "vfio-pci")) {
        printf("hotplugtest: FAILED: the host bridge handed to the gate\n");
        return 1;
    }
    put("/sys/bus/pci/devices/0000:00:00.0/driver_override", "\n");
    printf("hotplugtest: ready\n");
    for (int round = 0; round < 2; round++) {
        if (next(act, slot) < 0 || strcmp(act, "add")) {
            printf("hotplugtest: FAILED: no add event\n");
            return 1;
        }
        unsigned long ven, dev, cfg[2] = { 0 };
        if (readhex(slot, "vendor", &ven) < 0 || readhex(slot, "device", &dev) < 0) {
            printf("hotplugtest: FAILED: %s not in sysfs\n", slot);
            return 1;
        }
        char p[128];
        snprintf(p, sizeof p, "/sys/bus/pci/devices/%s/config", slot);
        FILE *f = fopen(p, "r");
        unsigned char c[64] = { 0 };
        if (f) {
            if (fread(c, 1, sizeof c, f) != sizeof c)
                c[0] = c[1] = 0xFF;
            fclose(f);
        }
        memcpy(&cfg[0], c + 0x10, 4);
        printf("hotplugtest: added %s %04lx:%04lx, BAR0 %#lx\n", slot, ven, dev, cfg[0]);
        if ((cfg[0] & 1) == 0 && (cfg[0] & ~0xFUL) == 0) {
            printf("hotplugtest: FAILED: BAR0 has no address\n");
            return 1;
        }
        if (round == 0) {
            char p2[128];
            snprintf(p2, sizeof p2, "/sys/bus/pci/devices/%s/driver_override", slot);
            if (put(p2, "vfio-pci") < 0 || put("/sys/bus/pci/drivers_probe", slot) < 0 || !has_driver(slot, "vfio-pci")) {
                printf("hotplugtest: FAILED: %s not handed to the gate\n", slot);
                return 1;
            }
            printf("hotplugtest: %s handed to the gate (vfio-pci)\n", slot);
        }
        printf("hotplugtest: remove it\n");
        char gone[32];
        snprintf(gone, sizeof gone, "%s", slot);
        if (next(act, slot) < 0 || strcmp(act, "remove") || strcmp(slot, gone)) {
            printf("hotplugtest: FAILED: no remove event\n");
            return 1;
        }
        snprintf(p, sizeof p, "/sys/bus/pci/devices/%s", gone);
        if (opendir(p)) {
            printf("hotplugtest: FAILED: %s still in sysfs\n", gone);
            return 1;
        }

        printf("hotplugtest: removed %s\n", gone);
    }
    printf("hotplugtest: ok\n");
    return 0;
}
