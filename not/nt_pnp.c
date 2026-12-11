/* The device tree: the host's devices (Linux's sysfs) as NT's Plug and Play
   sees them, read only. Built once at start into volatile keys under
   SYSTEM\CurrentControlSet\Enum, where umpnpmgr (the PlugPlay service) and
   setupapi read a device's ID, class and name. The kernel's part,
   NtPlugPlayControl, answers from the same tree: a device's parent, child
   and sibling, its status and depth.

   The tree: HTREE\ROOT\0 at the top, then the computer, the PCI functions,
   the USB devices under their controller (or hub), the disks under theirs.
   Each found by its sysfs directory: a device's parent is the nearest
   one above it there. Every device is shown as working (started, with its
   driver): the host's drivers are what serves it.

   Names: from the host's pci.ids when it has one, else by class. */
#define _GNU_SOURCE
#include "not.h"
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define STATUS_NO_SUCH_DEVICE   0xC000000Eu
#define STATUS_NOT_SUPPORTED    0xC00000BBu
#define REG_SZ 1
#define REG_DWORD 4
#define REG_MULTI_SZ 7

#define DN_ROOT_ENUMERATED  0x00000001u
#define DN_DRIVER_LOADED    0x00000002u
#define DN_STARTED          0x00000008u
#define DN_NT_ENUMERATOR    0x00800000u
#define DN_NT_DRIVER        0x01000000u

#define MAXDEV 256

struct dev {
    char id[200];               /* the device instance ID: ENUMERATOR\DEVICE\INSTANCE */
    char sys[PATH_MAX];         /* its sysfs directory (resolved); "" for none */
    int parent, child, sibling; /* (indices; -1 none) */
    int depth;
};

static struct dev devs[MAXDEV];
static int ndev;

static const char *const enum_key = "\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Enum";

/* the setup classes used: GUID, name (the keys are machine.reg's) */
static const struct { const char *name, *guid; } classes[] = {
    { "Computer", "{4D36E966-E325-11CE-BFC1-08002BE10318}" },
    { "System", "{4D36E97D-E325-11CE-BFC1-08002BE10318}" },
    { "Display", "{4D36E968-E325-11CE-BFC1-08002BE10318}" },
    { "Net", "{4D36E972-E325-11CE-BFC1-08002BE10318}" },
    { "HDC", "{4D36E96A-E325-11CE-BFC1-08002BE10318}" },
    { "SCSIAdapter", "{4D36E97B-E325-11CE-BFC1-08002BE10318}" },
    { "MEDIA", "{4D36E96C-E325-11CE-BFC1-08002BE10318}" },
    { "USB", "{36FC9E60-C465-11CF-8056-444553540000}" },
    { "HIDClass", "{745A17A0-74D3-11D0-B6FE-00A0C90F57DA}" },
    { "DiskDrive", "{4D36E967-E325-11CE-BFC1-08002BE10318}" },
    { "CDROM", "{4D36E965-E325-11CE-BFC1-08002BE10318}" },
    { "Keyboard", "{4D36E96B-E325-11CE-BFC1-08002BE10318}" },
    { "Mouse", "{4D36E96F-E325-11CE-BFC1-08002BE10318}" },
};

static int read_line(const char *dir, const char *file, char *buf, size_t n)
{
    char p[PATH_MAX + 64];
    snprintf(p, sizeof p, "%s/%s", dir, file);
    FILE *f = fopen(p, "r");
    buf[0] = 0;
    if (!f)
        return -1;
    if (!fgets(buf, (int)n, f))
        buf[0] = 0;
    fclose(f);
    size_t l = strcspn(buf, "\n");
    while (l && buf[l - 1] == ' ')
        l--;
    buf[l] = 0;
    return buf[0] ? 0 : -1;
}

static unsigned read_hex(const char *dir, const char *file)
{
    char b[32];
    return read_line(dir, file, b, sizeof b) ? 0 : (unsigned)strtoul(b, 0, 16);
}

/* an ID's part: no backslashes, no spaces (as Windows' IDs) */
static void id_part(char *s)
{
    for (; *s; s++)
        if (*s == '\\' || *s == ' ' || *s == ',' || (unsigned char)*s < 0x20 || (unsigned char)*s > 0x7E)
            *s = '_';
}

/* a device added under the nearest one above its sysfs directory */
static int add(const char *id, const char *sys)
{
    if (ndev >= MAXDEV)
        return -1;
    for (int i = 0; i < ndev; i++)
        if (!strcasecmp(devs[i].id, id))
            return -1;                  /* (an ID twice: the first kept) */
    struct dev *d = &devs[ndev];
    snprintf(d->id, sizeof d->id, "%s", id);
    d->sys[0] = 0;
    if (sys && !realpath(sys, d->sys))
        d->sys[0] = 0;
    d->child = d->sibling = -1;
    int par = 0, best = 0;
    if (ndev && d->sys[0])
        for (int i = 1; i < ndev; i++) {
            size_t l = strlen(devs[i].sys);
            if (l > (size_t)best && !strncmp(devs[i].sys, d->sys, l) && d->sys[l] == '/') {
                par = i;
                best = (int)l;
            }
        }
    d->parent = ndev ? par : -1;
    d->depth = ndev ? devs[par].depth + 1 : 0;
    if (ndev) {                         /* (last among its parent's children) */
        int *e = &devs[par].child;
        while (*e >= 0)
            e = &devs[*e].sibling;
        *e = ndev;
    }
    return ndev++;
}

/* its registry key's values */
static void put_sz(int i, const char *name, const char *s)
{
    char p[300];
    uint16_t w[512];
    snprintf(p, sizeof p, "%s\\%s", enum_key, devs[i].id);
    size_t n = to_utf16(s, w, 511);
    w[n++] = 0;
    reg_put(p, name, REG_SZ, w, (uint32_t)n * 2);
}

static void put_multi(int i, const char *name, const char *const *s, int count)
{
    char p[300];
    uint16_t w[2048];
    size_t n = 0;
    for (int k = 0; k < count && n < 1500; k++) {
        n += to_utf16(s[k], w + n, 2040 - n);
        w[n++] = 0;
    }
    w[n++] = 0;
    snprintf(p, sizeof p, "%s\\%s", enum_key, devs[i].id);
    reg_put(p, name, REG_MULTI_SZ, w, (uint32_t)n * 2);
}

static void put_dword(int i, const char *name, uint32_t v)
{
    char p[300];
    snprintf(p, sizeof p, "%s\\%s", enum_key, devs[i].id);
    reg_put(p, name, REG_DWORD, &v, 4);
}

static void describe(int i, const char *cls, const char *desc, const char *mfg, const char *loc)
{
    const char *guid = "";
    for (size_t k = 0; k < sizeof classes / sizeof classes[0]; k++)
        if (!strcmp(classes[k].name, cls))
            guid = classes[k].guid;
    put_sz(i, "DeviceDesc", desc);
    put_sz(i, "Class", cls);
    put_sz(i, "ClassGUID", guid);
    put_sz(i, "Mfg", mfg && *mfg ? mfg : "(Standard system devices)");
    if (loc && *loc)
        put_sz(i, "LocationInformation", loc);
    put_dword(i, "ConfigFlags", 0);
    put_dword(i, "Capabilities", 0);
}

/* ---- names from pci.ids ---- */

static FILE *pci_ids(void)
{
    static const char *const at[] = { "/usr/share/hwdata/pci.ids", "/usr/share/misc/pci.ids", "/usr/share/pci.ids" };
    for (size_t i = 0; i < sizeof at / sizeof at[0]; i++) {
        FILE *f = fopen(at[i], "r");
        if (f)
            return f;
    }
    return 0;
}

static void pci_names(FILE *f, unsigned ven, unsigned dev, char *vname, size_t vn, char *dname, size_t dn)
{
    char line[512];
    int in = 0;
    if (!f)
        return;
    rewind(f);
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (line[0] == 'C' && line[1] == ' ')
            break;                      /* (the class list: no more vendors) */
        if (line[0] != '\t' && line[0] != '#' && line[0]) {
            if (in)
                break;
            if (strtoul(line, 0, 16) == ven && strlen(line) > 6) {
                snprintf(vname, vn, "%.*s", (int)vn - 1, line + 6);
                in = 1;
            }
        } else if (in && line[0] == '\t' && line[1] != '\t' && strtoul(line + 1, 0, 16) == dev && strlen(line) > 7) {
            snprintf(dname, dn, "%.*s", (int)dn - 1, line + 7);
            break;
        }
    }
}

/* ---- the buses ---- */

static const char *pci_class(unsigned cc, const char **what)
{
    unsigned base = cc >> 16, sub = (cc >> 8) & 0xFF;
    *what = "PCI device";
    switch (base) {
    case 0x01:
        *what = sub == 0x08 ? "NVM Express controller" : sub == 0x06 ? "SATA AHCI controller"
              : sub == 0x01 ? "IDE controller" : "Storage controller";
        return sub == 0x01 || sub == 0x06 ? "HDC" : "SCSIAdapter";
    case 0x02:
        *what = "Network controller";
        return "Net";
    case 0x03:
        *what = "Display controller";
        return "Display";
    case 0x04:
        *what = "Multimedia controller";
        return "MEDIA";
    case 0x06:
        *what = sub == 0x00 ? "PCI host bridge" : sub == 0x01 ? "PCI to ISA bridge" : sub == 0x04 ? "PCI to PCI bridge" : "Bridge";
        return "System";
    case 0x0C:
        if (sub == 0x03) {
            unsigned pi = cc & 0xFF;
            *what = pi == 0x30 ? "USB xHCI controller" : pi == 0x20 ? "USB EHCI controller"
                  : pi == 0x10 ? "USB OHCI controller" : pi == 0x00 ? "USB UHCI controller" : "USB controller";
            return "USB";
        }
        *what = sub == 0x05 ? "SMBus controller" : "Serial bus controller";
        return "System";
    case 0x08:
        *what = "System peripheral";
        return "System";
    }
    return "System";
}

static void pci(void)
{
    DIR *d = opendir("/sys/bus/pci/devices");
    FILE *ids = pci_ids();
    struct dirent *e;
    char *names[MAXDEV];
    int n = 0;
    while (d && (e = readdir(d)) && n < MAXDEV)
        if (e->d_name[0] != '.')
            names[n++] = strdup(e->d_name);
    if (d)
        closedir(d);
    for (int a = 0; a < n; a++)                 /* (in slot order: the tree the same each start) */
        for (int b = a + 1; b < n; b++)
            if (names[a] && names[b] && strcmp(names[a], names[b]) > 0) {
                char *t = names[a];
                names[a] = names[b];
                names[b] = t;
            }
    for (int k = 0; k < n; k++) {
        if (!names[k])
            continue;
        char dir[PATH_MAX];
        snprintf(dir, sizeof dir, "/sys/bus/pci/devices/%s", names[k]);
        unsigned ven = read_hex(dir, "vendor"), dev = read_hex(dir, "device"), cc = read_hex(dir, "class");
        unsigned sv = read_hex(dir, "subsystem_vendor"), sd = read_hex(dir, "subsystem_device"), rev = read_hex(dir, "revision");
        unsigned dom = 0, bus = 0, slot = 0, fn = 0;
        sscanf(names[k], "%x:%x:%x.%x", &dom, &bus, &slot, &fn);
        char id[200], hw[4][96], cp[3][64], loc[64], vname[128] = "", dname[160] = "", desc[300];
        snprintf(id, sizeof id, "PCI\\VEN_%04X&DEV_%04X&SUBSYS_%04X%04X&REV_%02X\\3&267A616A&%X&%02X",
                 ven, dev, sd, sv, rev, bus, slot << 3 | fn);
        int i = add(id, dir);
        free(names[k]);
        if (i < 0)
            continue;
        snprintf(hw[0], sizeof hw[0], "PCI\\VEN_%04X&DEV_%04X&SUBSYS_%04X%04X&REV_%02X", ven, dev, sd, sv, rev);
        snprintf(hw[1], sizeof hw[1], "PCI\\VEN_%04X&DEV_%04X&SUBSYS_%04X%04X", ven, dev, sd, sv);
        snprintf(hw[2], sizeof hw[2], "PCI\\VEN_%04X&DEV_%04X&CC_%06X", ven, dev, cc);
        snprintf(hw[3], sizeof hw[3], "PCI\\VEN_%04X&DEV_%04X", ven, dev);
        snprintf(cp[0], sizeof cp[0], "PCI\\VEN_%04X&CC_%06X", ven, cc);
        snprintf(cp[1], sizeof cp[1], "PCI\\CC_%06X", cc);
        snprintf(cp[2], sizeof cp[2], "PCI\\CC_%04X", cc >> 8);
        const char *h[4] = { hw[0], hw[1], hw[2], hw[3] }, *c[3] = { cp[0], cp[1], cp[2] };
        put_multi(i, "HardwareID", h, 4);
        put_multi(i, "CompatibleIDs", c, 3);
        const char *what, *cls = pci_class(cc, &what);
        pci_names(ids, ven, dev, vname, sizeof vname, dname, sizeof dname);
        if (dname[0])
            snprintf(desc, sizeof desc, "%s", dname);
        else
            snprintf(desc, sizeof desc, "%s (%04x:%04x)", what, ven, dev);
        if (!vname[0])
            snprintf(vname, sizeof vname, "PCI vendor %04x", ven);
        snprintf(loc, sizeof loc, "PCI bus %u, device %u, function %u", bus, slot, fn);
        describe(i, cls, desc, vname, loc);
    }
    if (ids)
        fclose(ids);
}

static void usb(void)
{
    DIR *d = opendir("/sys/bus/usb/devices");
    struct dirent *e;
    char *names[MAXDEV];
    int n = 0;
    while (d && (e = readdir(d)) && n < MAXDEV)
        if (e->d_name[0] != '.' && !strchr(e->d_name, ':'))    /* (devices, not interfaces) */
            names[n++] = strdup(e->d_name);
    if (d)
        closedir(d);
    /* parents first: by the sysfs path's length, then name */
    for (int a = 0; a < n; a++)
        for (int b = a + 1; b < n; b++)
            if (names[a] && names[b] && (strlen(names[a]) > strlen(names[b]) ||
                (strlen(names[a]) == strlen(names[b]) && strcmp(names[a], names[b]) > 0))) {
                char *t = names[a];
                names[a] = names[b];
                names[b] = t;
            }
    for (int k = 0; k < n; k++) {
        if (!names[k])
            continue;
        char dir[PATH_MAX], id[200], hw[2][64], inst[64], prod[128], mfg[128], desc[200], loc[64], ifc[16];
        snprintf(dir, sizeof dir, "/sys/bus/usb/devices/%s", names[k]);
        unsigned vid = read_hex(dir, "idVendor"), pid = read_hex(dir, "idProduct"), dc = read_hex(dir, "bDeviceClass");
        snprintf(ifc, sizeof ifc, "%s:1.0", names[k]);
        char idir[PATH_MAX + 32];
        snprintf(idir, sizeof idir, "%s/%s", dir, ifc);
        unsigned ic = read_hex(idir, "bInterfaceClass");
        int root = !strncmp(names[k], "usb", 3);
        snprintf(inst, sizeof inst, "%s", names[k]);
        id_part(inst);
        if (root)
            snprintf(id, sizeof id, "USB\\ROOT_HUB\\%s", inst);
        else
            snprintf(id, sizeof id, "USB\\VID_%04X&PID_%04X\\%s", vid, pid, inst);
        snprintf(loc, sizeof loc, "Port %s", names[k]);
        free(names[k]);
        int i = add(id, dir);
        if (i < 0)
            continue;
        snprintf(hw[0], sizeof hw[0], root ? "USB\\ROOT_HUB" : "USB\\VID_%04X&PID_%04X", vid, pid);
        snprintf(hw[1], sizeof hw[1], "USB\\Class_%02X", dc ? dc : ic);
        const char *h[2] = { hw[0], hw[1] };
        put_multi(i, "HardwareID", h, 2);
        read_line(dir, "product", prod, sizeof prod);
        read_line(dir, "manufacturer", mfg, sizeof mfg);
        const char *cls = "USB";
        if (root)
            snprintf(desc, sizeof desc, "USB Root Hub");
        else if (dc == 0x09)
            snprintf(desc, sizeof desc, "%s", prod[0] ? prod : "Generic USB Hub");
        else if (ic == 0x03) {
            cls = "HIDClass";
            snprintf(desc, sizeof desc, "%s", prod[0] ? prod : "USB Input Device");
        } else if (ic == 0x01) {
            cls = "MEDIA";
            snprintf(desc, sizeof desc, "%s", prod[0] ? prod : "USB Audio Device");
        } else if (ic == 0x08)
            snprintf(desc, sizeof desc, "%s", prod[0] ? prod : "USB Mass Storage Device");
        else
            snprintf(desc, sizeof desc, "%s", prod[0] ? prod : "USB Device");
        if (!mfg[0])
            snprintf(mfg, sizeof mfg, root ? "(Standard USB Host Controller)" : "USB vendor %04x", vid);
        describe(i, cls, desc, mfg, root ? "" : loc);
    }
}

static void disks(void)
{
    DIR *d = opendir("/sys/class/block");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        const char *nm = e->d_name;
        if (nm[0] == '.' || !strncmp(nm, "loop", 4) || !strncmp(nm, "ram", 3) || !strncmp(nm, "zram", 4) ||
            !strncmp(nm, "dm-", 3) || !strncmp(nm, "md", 2) || !strncmp(nm, "nbd", 3))
            continue;
        char dir[PATH_MAX], sys[PATH_MAX + 16], buf[64], model[96] = "", vendor[64] = "", id[200], inst[64], desc[160];
        snprintf(dir, sizeof dir, "/sys/class/block/%s", nm);
        if (!read_line(dir, "partition", buf, sizeof buf))
            continue;                   /* (partitions: the volumes' business, not the device tree's) */
        int cd = !strncmp(nm, "sr", 2);
        snprintf(sys, sizeof sys, "%s/device", dir);
        read_line(sys, "model", model, sizeof model);
        read_line(sys, "vendor", vendor, sizeof vendor);
        char *real = realpath(dir, 0);
        snprintf(inst, sizeof inst, "%.63s", nm);
        id_part(inst);
        char prod[96];
        snprintf(prod, sizeof prod, "%s", model[0] ? model : "Generic");
        id_part(prod);
        snprintf(id, sizeof id, "STORAGE\\%s&Prod_%s\\%s", cd ? "CdRom" : "Disk", prod, inst);
        int i = add(id, real ? real : dir);
        free(real);
        if (i < 0)
            continue;
        snprintf(buf, sizeof buf, cd ? "GenCdRom" : "GenDisk");
        const char *h[1] = { buf };
        put_multi(i, "HardwareID", h, 1);
        if (model[0])
            snprintf(desc, sizeof desc, "%s%s%s", vendor, vendor[0] ? " " : "", model);
        else
            snprintf(desc, sizeof desc, "%s (%.64s)", cd ? "CD-ROM drive" : "Disk drive", nm);
        describe(i, cd ? "CDROM" : "DiskDrive", desc, cd ? "(Standard CD-ROM drives)" : "(Standard disk drives)", "");
    }
    if (d)
        closedir(d);
}

/* the network interfaces: each its device's node (a PCI or USB one, by sysfs), or, with none (virtual:
   Rainyday's, a tap, a bridge), its own, ROOT\LINUXNET\NAME; NOT's adapters (nt_reg.c) name it as theirs */
static struct { char name[32]; int node; } nets[32];
static int nnet;

static void net(void)
{
    DIR *d = opendir("/sys/class/net");
    struct dirent *e;
    while (d && (e = readdir(d)) && nnet < 32) {
        if (e->d_name[0] == '.' || !strcmp(e->d_name, "lo") || strlen(e->d_name) >= sizeof nets[0].name)
            continue;
        char p[PATH_MAX], real[PATH_MAX];
        int node = -1;
        snprintf(p, sizeof p, "/sys/class/net/%s/device", e->d_name);
        if (realpath(p, real))
            for (int i = 1; i < ndev; i++)
                if (!strcmp(devs[i].sys, real))
                    node = i;
        if (node < 0) {
            char id[200], inst[40];
            snprintf(inst, sizeof inst, "%s", e->d_name);
            id_part(inst);
            snprintf(id, sizeof id, "ROOT\\LINUXNET\\%s", inst);
            if ((node = add(id, 0)) < 0)
                continue;
            char desc[64];
            snprintf(desc, sizeof desc, "%s (Linux network)", e->d_name);
            describe(node, "Net", desc, "(the host's network)", "");
        }
        snprintf(nets[nnet].name, sizeof nets[nnet].name, "%s", e->d_name);
        nets[nnet++].node = node;
    }
    if (d)
        closedir(d);
}

const char *pnp_net_instance(const char *ifname)
{
    for (int i = 0; i < nnet; i++)
        if (!strcmp(nets[i].name, ifname))
            return devs[nets[i].node].id;
    return 0;
}

void pnp_init(void)
{
    static const char *const ours[] = { "ROOT", "PCI", "USB", "STORAGE" };
    char p[200];
    for (size_t k = 0; k < sizeof ours / sizeof ours[0]; k++) {
        snprintf(p, sizeof p, "%s\\%s", enum_key, ours[k]);
        reg_drop(p);                    /* (the host's only: nothing kept from before) */
    }
    ndev = nnet = 0;
    add("HTREE\\ROOT\\0", 0);
    int i = add("ROOT\\ACPI_HAL\\0000", 0);
    if (i >= 0) {
        const char *h[1] = { "acpiapic" };
        put_multi(i, "HardwareID", h, 1);
        describe(i, "Computer", "ACPI x64-based PC", "(Standard computers)", "");
    }
    /* NOT's own input: the keyboard and mouse of the host's desktop */
    if ((i = add("ROOT\\NOT_KEYBOARD\\0000", 0)) >= 0)
        describe(i, "Keyboard", "Keyboard (the host's desktop)", "(Standard keyboards)", "");
    if ((i = add("ROOT\\NOT_MOUSE\\0000", 0)) >= 0)
        describe(i, "Mouse", "Mouse (the host's desktop)", "(Standard mice)", "");
    pci();
    usb();
    disks();
    net();
    fprintf(stderr, "not: device tree: %d devices from the host\n", ndev - 1);
}

/* ---- NtPlugPlayControl ---- */

static int find(struct call *c, uint64_t ustr)
{
    char id[600];
    if (read_ustr(c, ustr, id, sizeof id))
        return -2;
    for (int i = 0; i < ndev; i++)
        if (!strcasecmp(devs[i].id, id))
            return i;
    return -1;
}

static uint32_t status_of(int i)
{
    uint32_t s = DN_NT_ENUMERATOR | DN_NT_DRIVER | DN_DRIVER_LOADED | DN_STARTED;
    if (!strncasecmp(devs[i].id, "ROOT\\", 5) || !strncasecmp(devs[i].id, "HTREE\\", 6))
        s |= DN_ROOT_ENUMERATED;
    return s;
}

/* NtPlugPlayControl(class, data, length) */
void nt_plug_play_control(struct call *c)
{
    uint32_t cls = (uint32_t)arg(c, 0), len = (uint32_t)arg(c, 2);
    uint64_t data = arg(c, 1);
    int i;
    switch (cls) {
    case 12: {                          /* PlugPlayControlGetRelatedDevice */
        struct { uint8_t target[16]; uint32_t rel, pad; uint64_t buf; uint32_t max, pad2; } r;
        if (len != sizeof r) {
            done(c, STATUS_INVALID_PARAMETER);
            return;
        }
        if (peek(c->q.pid, data, &r, sizeof r)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
        if ((i = find(c, data)) < 0) {
            done(c, i == -2 ? STATUS_INVALID_PARAMETER : STATUS_NO_SUCH_DEVICE);
            return;
        }
        int j = r.rel == 1 ? devs[i].parent : r.rel == 2 ? devs[i].child : r.rel == 3 ? devs[i].sibling : -2;
        if (j == -2) {
            done(c, STATUS_INVALID_PARAMETER);
            return;
        }
        if (j < 0) {
            done(c, STATUS_NO_SUCH_DEVICE);
            return;
        }
        uint16_t w[256];
        size_t n = to_utf16(devs[j].id, w, 255);
        w[n] = 0;
        if (n + 1 > r.max) {            /* (the room: in characters, as umpnpmgr gives it) */
            done(c, STATUS_BUFFER_TOO_SMALL);
            return;
        }
        uint32_t bytes = (uint32_t)n * 2;
        if (poke(c->q.pid, r.buf, w, (n + 1) * 2) || poke(c->q.pid, data + 32, &bytes, 4)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
        done(c, STATUS_SUCCESS);
        return;
    }
    case 14: {                          /* PlugPlayControlDeviceStatus */
        struct { uint8_t inst[16]; uint32_t op, status, problem, pad; } s;
        if (len != sizeof s) {
            done(c, STATUS_INVALID_PARAMETER);
            return;
        }
        if (peek(c->q.pid, data, &s, sizeof s)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
        if ((i = find(c, data)) < 0) {
            done(c, i == -2 ? STATUS_INVALID_PARAMETER : STATUS_NO_SUCH_DEVICE);
            return;
        }
        if (s.op == 0) {                /* PNP_GET_DEVICE_STATUS */
            uint32_t v[2] = { status_of(i), 0 };
            done(c, poke(c->q.pid, data + 20, v, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
            return;
        }
        done(c, s.op <= 2 ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER);   /* (set, clear: the host's devices are as they are) */
        return;
    }
    case 15: {                          /* PlugPlayControlGetDeviceDepth */
        if (len != 24) {
            done(c, STATUS_INVALID_PARAMETER);
            return;
        }
        if ((i = find(c, data)) < 0) {
            done(c, i == -2 ? STATUS_INVALID_PARAMETER : STATUS_NO_SUCH_DEVICE);
            return;
        }
        uint32_t depth = (uint32_t)devs[i].depth;
        done(c, poke(c->q.pid, data + 16, &depth, 4) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
        return;
    }
    case 9: {                           /* PlugPlayControlGetInterfaceDeviceList: none registered */
        struct { uint8_t inst[16]; uint64_t guid; uint32_t flags, pad; uint64_t buf; uint32_t size, pad2; } l;
        if (len != sizeof l) {
            done(c, STATUS_INVALID_PARAMETER);
            return;
        }
        if (peek(c->q.pid, data, &l, sizeof l)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
        uint16_t z = 0;
        uint32_t size = 2;
        if (l.buf && l.size >= 2 && poke(c->q.pid, l.buf, &z, 2)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
        done(c, poke(c->q.pid, data + 40, &size, 4) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
        return;
    }
    case 10:                            /* PlugPlayControlProperty: the registry's values are all there are */
        done(c, STATUS_OBJECT_NAME_NOT_FOUND);
        return;
    }
    done(c, STATUS_NOT_SUPPORTED);      /* (enumerate, start, remove, eject...: not on the host's devices) */
}

/* NtGetPlugPlayEvent(handle, context, buffer, length): the host's devices
   do not come and go here (yet): umpnpmgr's event thread waits for ever */
void nt_get_plug_play_event(struct call *c)
{
    wait_forever(c);
}
