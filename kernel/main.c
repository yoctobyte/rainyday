/* Rainyday kernel entry. */
#include "pstore.h"
#include "config.h"
#include <stdint.h>
#include "random.h"
#include "console.h"
#include "kprintf.h"
#include "kmalloc.h"
#include "acpi/acpi.h"
#include "panic.h"
#include "mm.h"
#include "multiboot.h"
#include "proc.h"
#include "vdso.h"
#include "invariants.h"
#include "fs.h"
#include "dev/blk.h"
#include "power.h"
#include "ktest.h"
#include "dev/virtio.h"
#include "dev/fb.h"
#include "dev/input.h"
#include "dev/dri.h"
#include "dev/usbfs.h"
#include "rulsw.h"
#include "ntsync.h"
#include "kvm.h"
#include "dev/vfio.h"
#include "dev/vfio_platform.h"
#include "dev/iommu.h"
#include "dev/pci.h"
#include "lib/string.h"
#include "tty.h"
#include "net/net.h"
#include "asm/setup.h"
#include "uaccess.h"
#include "asm/smp.h"
#include "asm/rtc.h"
#include "asm/clock.h"
#include "asm/cpu.h"

int ahci_stats;                         /* ahci.stats=1: each disk's command times logged (dev/ahci.c) */

extern uint64_t boot_epoch;            /* syscall.c */
extern const char *trace_name;         /* syscall.c: trace=NAME (or all) its failed calls on the console, trace=+NAME every call */

extern char _end[];                     /* the linker: end of the kernel's .bss */

/* panic=N: restart N seconds after a panic (a negative N: at once), as
   Linux; 0, the default: stay halted */
int opt_panic;                          /* panic=, kernel.panic: seconds to the restart (0 never, <0 at once) */

void panic(const char *msg)
{
    kprintf("\nrainyday: panic: %s\n", msg);
    machine_stop_others();
    if (opt_panic) {
        int s = opt_panic < 0 ? 0 : opt_panic;
        kprintf("rainyday: restarting in %d seconds (panic=)\n", s);
        for (uint64_t until = clock_ns() + (uint64_t)s * 1000000000ULL; clock_ns() < until; )
            cpu_relax();
        machine_restart();
    }
    machine_halt(0x7F);
}

/* The kernel command line (QEMU: -append):
     [cwd=DIR] [export=FILE] [root=/dev/vda [ro|rw]] [init=PATH] -- PROGRAM ARG...
   Words before "--" are settings; the rest is the first program's argv, its
   path looked up from DIR (default /). Without "--" or init= the program is
   /init, or with root= the first of /sbin/init, /etc/init, /bin/init, /bin/sh.
   root=: mount the disk's ext2 filesystem as "/" (no initramfs needed).
   export=FILE: at shutdown, send FILE's bytes out of the second serial line. */
static char *opt_cwd = "/";
static char *opt_export;
static char *opt_root;
static int opt_ro;
static char *init_argv[32] = { "/init", 0 };
static int init_given;

static char *next_word(char **s)
{
    while (**s == ' ')
        *(*s)++ = 0;
    if (!**s)
        return 0;
    char *w = *s;
    while (**s && **s != ' ')
        (*s)++;
    if (**s)
        *(*s)++ = 0;
    return w;
}

/* a word NAME.PARAM[=...]: for a module on Linux, for userland here (it
   reads /proc/cmdline); not the kernel's to complain about */
static int dotted(const char *w)
{
    for (; *w && *w != '='; w++)
        if (*w == '.')
            return 1;
    return 0;
}

/* the values of the parameters that are secrets (wifi.psk=), starred
   where anyone may read the command line again: /proc/cmdline, the log.
   The kernel's own copy, parsed, keeps them */
static void hide_secrets(char *c)
{
    static const char *const secret[] = { "wifi.psk=" };
    for (char *w = c; *w;) {
        while (*w == ' ')
            w++;
        for (unsigned i = 0; i < sizeof secret / sizeof secret[0]; i++) {
            size_t l = strlen(secret[i]);
            if (strncmp(w, secret[i], l) == 0)
                for (char *v = w + l; *v && *v != ' '; v++)
                    *v = '*';
        }
        while (*w && *w != ' ')
            w++;
    }
}

static void parse_cmdline(char *s)
{
    char *w;                            /* (the loader's reader leaves the arguments only) */
    while ((w = next_word(&s))) {
        if (strcmp(w, "--") == 0) {
            int n = 0;
            while (n < 31 && (w = next_word(&s)))
                init_argv[n++] = w;
            if (n) {
                init_argv[n] = 0;
                init_given = 1;
            }
            return;
        }
        if (memcmp(w, "cwd=", 4) == 0)
            opt_cwd = w + 4;
        else if (memcmp(w, "export=", 7) == 0)
            opt_export = w + 7;
        else if (memcmp(w, "trace=", 6) == 0)
            trace_name = w + 6;
        else if (memcmp(w, "root=", 5) == 0)
            opt_root = w + 5;
        else if (memcmp(w, "resume=", 7) == 0)
            pm_set_resume(w + 7);
        else if (memcmp(w, "resume_offset=", 14) == 0) {
            uint64_t v = 0;
            for (const char *c = w + 14; *c >= '0' && *c <= '9'; c++)
                v = v * 10 + (uint64_t)(*c - '0');
            pm_set_resume_offset(v);
        }
        else if (memcmp(w, "ktest=", 6) == 0)
            ktest_param(w + 6);
        else if (memcmp(w, "ip=", 3) == 0)
            net_ip_param(w + 3);
        else if (strcmp(w, "ro") == 0)
            opt_ro = 1;
        else if (strcmp(w, "rw") == 0)
            opt_ro = 0;
        else if (memcmp(w, "init=", 5) == 0) {
            init_argv[0] = w + 5;
            init_given = 1;
        } else if (memcmp(w, "virtio_mmio.device=", 19) == 0) {
            if (virtio_mmio_param(w + 19) < 0)
                kprintf("rainyday: cannot use '%s'\n", w);
        } else if (memcmp(w, "vfio-pci.ids=", 13) == 0) {
            if (pci_reserve_ids(w + 13) < 0)
                kprintf("rainyday: cannot use '%s'\n", w);
        } else if (memcmp(w, "vfio.enable_unsafe_noiommu_mode=", 32) == 0) {
            int pci = vfio_noiommu_param(w + 32), plat = vfio_plat_noiommu_param(w + 32);
            if (pci < 0 && plat < 0)
                kprintf("rainyday: cannot use '%s'\n", w);
        } else if (strcmp(w, "kmalloc.poison=1") == 0) {
            kmalloc_poison_on();
        } else if (strcmp(w, "vdso.fast=0") == 0) {
            vdso_slow = 1;
        } else if (strcmp(w, "vdso=0") == 0) {
            vdso_off = 1;
        } else if (strcmp(w, "uaccess.strict=1") == 0) {
            uaccess_strict = 1;
        } else if (strcmp(w, "selftest.probe=1") == 0) {
            selftest_probe = 1;
        } else if (strcmp(w, "ahci.stats=1") == 0) {
            ahci_stats = 1;
        } else if (strcmp(w, "vma.check=1") == 0) {
            vma_check = 1;
        } else if (memcmp(w, "panic=", 6) == 0) {
            const char *v = w + 6;
            int neg = *v == '-', n = 0;
            for (v += neg; *v >= '0' && *v <= '9' && n < 100000; v++)
                n = n * 10 + (*v - '0');
            if (*v)
                kprintf("rainyday: cannot use '%s' (seconds)\n", w);
            else
                opt_panic = neg ? -1 : n;
        } else if (strcmp(w, "zerowatch") == 0) {
            zero_watch_on = 1;
        } else if (memcmp(w, "invariants=", 11) == 0) {
            if (invariants_param(w + 11) < 0)
                kprintf("rainyday: cannot use '%s' (a number; the unit INVARIANTS left out?)\n", w);
        } else if (arch_param(w)) {
        } else if (memcmp(w, "vfio.check_bar=", 15) == 0) {
            if (vfio_check_bar_param(w + 15) < 0)
                kprintf("rainyday: cannot use '%s'\n", w);
        } else if (memcmp(w, "intel_iommu=", 12) == 0 || memcmp(w, "iommu=", 6) == 0) {
            if (iommu_param(w + (w[1] == 'o' ? 6 : 12)) < 0)
                kprintf("rainyday: cannot use '%s'\n", w);
        } else if (memcmp(w, "rainyday.console=", 17) == 0) {
            if (console_param(w + 17) < 0)
                kprintf("rainyday: cannot use '%s'\n", w);
        } else if (memcmp(w, "rainyday.logtty=", 16) == 0) {
            if (logtty_param(w + 16) < 0)
                kprintf("rainyday: cannot use '%s'\n", w);
        } else if (memcmp(w, "nilix.console=", 14) == 0) {      /* (the name before 2026-11-18) */
            if (console_param(w + 14) < 0)
                kprintf("rainyday: cannot use '%s'\n", w);
        } else if (strcmp(w, "acpi=noaml") == 0)
            acpi_aml_disable();
        else if (strcmp(w, "pci=off") == 0)
            pci_disable();
        else if (memcmp(w, "rootfstype=", 11) == 0 || strcmp(w, "quiet") == 0)
            ;
        else if (dotted(w))
            ;                           /* (another's, as Linux's module.param: userland's rainyday.run) */
        else
            kprintf("rainyday: ignoring '%s' on the command line\n", w);
    }
}

static void export_file(const char *path)
{
    struct inode *dir, *ip;
    if (fs_lookup(fs_root_path(), opt_cwd, &dir) < 0 || fs_lookup(fs_ipath(dir), path, &ip) < 0 ||
        (ip->mode & S_IFMT) != S_IFREG) {
        kprintf("rainyday: export: %s: no such file\n", path);
        return;
    }
    export_init();
    char buf[512];
    for (uint64_t off = 0; off < ip->size; ) {
        long n = fs_read(ip, off, buf, sizeof buf);
        if (n <= 0)
            break;
        export_write(buf, (unsigned long)n);
        off += (uint64_t)n;
    }
    kprintf("rainyday: exported %s (%llu bytes)\n", path, ip->size);
}

/* the device nodes, in devtmpfs */
static void make_dev(void)
{
    static const struct { const char *name; uint32_t mode, rdev; } nodes[] = {
        { "console", S_IFCHR | 0600, DEV_CONSOLE },
        { "tty",     S_IFCHR | 0666, DEV_TTY },
        { "ttyS0",   S_IFCHR | 0660, DEV_TTYS0 },

        { "null",    S_IFCHR | 0666, DEV_NULL },
        { "zero",    S_IFCHR | 0666, DEV_ZERO },
        { "random",  S_IFCHR | 0666, DEV_RANDOM },
        { "kmsg",    S_IFCHR | 0644, DEV_KMSG },
        { "full",    S_IFCHR | 0666, DEV_FULL },   /* (bwrap --dev wants it) */
        { "urandom", S_IFCHR | 0666, DEV_URANDOM },
        { "ptmx",    S_IFCHR | 0666, DEV_PTMX },
        { "tty-host", S_IFCHR | 0600, DEV_TTYHOST },
        { "rtc0",    S_IFCHR | 0600, DEV_RTC },
        { "loop-control", S_IFCHR | 0660, DEV_LOOP_CONTROL },
        { "fuse",    S_IFCHR | 0666, DEV_FUSE },
        { "autofs",  S_IFCHR | 0644, DEV_AUTOFS },
    };
    struct inode *ip, *dev = mount_devroot();
    for (unsigned i = 0; i < sizeof nodes / sizeof nodes[0]; i++)
        fs_mknod(fs_ipath(dev), nodes[i].name, nodes[i].mode, nodes[i].rdev);
    fs_symlink(fs_ipath(dev), "rtc", "rtc0");
    for (int n = 0; n <= NCONS; n++) {   /* the consoles: tty0 (the screen's), tty1..N */
        char name[8];
        ksnprintf(name, sizeof name, "tty%d", n);
        fs_mknod(fs_ipath(dev), name, S_IFCHR | 0620, DEV(4, n));
    }
    for (int k = 1; k < NSERIAL; k++)    /* the serial ports found besides ttyS0 */
        if (console_serial_present(k)) {
            char name[8];
            ksnprintf(name, sizeof name, "ttyS%d", k);
            fs_mknod(fs_ipath(dev), name, S_IFCHR | 0660, DEV(4, 64 + k));
        }
#ifdef ARCH_TTY_NAME                    /* (asm/layout.h: what Linux calls the first one there, as inittabs do) */
    fs_mknod(fs_ipath(dev), ARCH_TTY_NAME, S_IFCHR | 0660, DEV_TTYS0);
#endif
    if (fb_present())
        fs_mknod(fs_ipath(dev), "fb0", S_IFCHR | 0660, DEV_FB0);
    input_make_nodes();                 /* input/eventN, uinput */
    tun_make_node();                    /* net/tun */
    dri_make_nodes();                   /* dri-host (cardN: when a server registers) */
    rulsw_make_node();                  /* /dev/rulsw (NOT opens it) */
    ntsync_make_node();                 /* /dev/ntsync (CONFIG_NTSYNC: Wine's, NOT's waits) */
    kvm_make_node();                    /* /dev/kvm (CONFIG_KVM, VT-x: QEMU, libvirt) */
    usbfs_make_nodes();                 /* usb-host (bus/usb/BBB/DDD: when rumpusb tells of a device) */
    if (fs_lookup(fs_ipath(dev), "console", &ip) == 0)
        file_console_node(ip);          /* what fstat and /proc/self/fd show */
}

/* root=: the first of Linux's init candidates the disk has */
static char *first_init(void)
{
    static char *const candidates[] = { "/sbin/init", "/etc/init", "/bin/init", "/bin/sh" };
    struct inode *ip;
    for (unsigned i = 0; i < sizeof candidates / sizeof candidates[0]; i++)
        if (fs_lookup(fs_root_path(), candidates[i], &ip) == 0 && (ip->mode & S_IFMT) == S_IFREG)
            return candidates[i];
    return candidates[0];
}

/* QEMU exits with 33 when the first program exits 0, 35 otherwise. */
/* the disks written and flushed: the other CPUs stopped, the NVMe
   controllers told, no device's DMA, the IOMMU off */
static void devices_down(void)
{
    machine_stop_others();
    nvme_shutdown();
    pci_dma_off_all();
    iommu_shutdown();
}

void kernel_restart(void)
{
    mount_shutdown();
    devices_down();
    machine_restart();
    machine_halt(0x11);
}

void kernel_shutdown(int status)
{
    mount_shutdown();
    if (opt_export)
        export_file(opt_export);
    devices_down();
    machine_halt(status == 0 ? 0x10 : 0x11);
}

/* the boot CPU's stack (boot.S): painted at the start, so how deep it
   went can be told; its lowest 4 KiB are a guard, never to be reached */
extern uint8_t boot_stack[], boot_stack_top[];
#define STACK_PAINT 0x5Au
#define STACK_GUARD 4096

/* free memory, in MiB (a PC) or KiB (a microcontroller) */
static void print_free(const char *when)
{
    uint64_t b = frames_free() * PAGE_SIZE;
    if (b >= (16ULL << 20))
        kprintf("rainyday: %llu MiB free%s\n", b >> 20, when);
    else
        kprintf("rainyday: %llu KiB free%s\n", b >> 10, when);
}

static void boot_stack_paint(void)
{
    uint8_t here;
    uint8_t *end = (uint8_t *)((uintptr_t)&here - 256);  /* (well below what is in use now) */
    for (uint8_t *p = boot_stack; p < end; p++)
        *p = STACK_PAINT;
}

void boot_stack_check(void)
{
    uint8_t *p = boot_stack;
    while (p < boot_stack_top && *p == STACK_PAINT)
        p++;
    uint64_t used = (uint64_t)(boot_stack_top - p), size = (uint64_t)(boot_stack_top - boot_stack);
    kprintf("rainyday: boot stack: %llu of %llu KiB used\n", (used + 1023) / 1024, size / 1024);
    if (p < boot_stack + STACK_GUARD)
        panic("the boot stack reached its guard");
}

void kmain(uint64_t info_phys, uint64_t magic)
{
    arch_hib_mark();                    /* (the kernel as loaded: before anything in it changes) */
    boot_stack_paint();
    console_init();
    tty_init();
    kprintf("Hello from the Rainyday Kernel.\n");
    kprintf("rainyday: built by %s\n", RAINYDAY_TOOLCHAIN);

    /* the loader's information, before free memory (where the loader may
       have put it) is handed out */
    if (boot_read((uint32_t)magic, info_phys) < 0)
        panic("the loader gave no memory map");
    arch_init_early();
    bkl_lock();                         /* the boot CPU runs the kernel */

    /* free memory: past the kernel image, around the modules */
#ifdef ARCH_KERNEL_DELTA
    if ((uint64_t)(unsigned long)_end - KERNEL_VMA > (64ull << 20))
        panic("the kernel image is past its 64 MiB window (boot.S KIMAGE_PTS)");
    if (kernel_delta)
        kprintf("rainyday: the image at %#llx (where the loader put it)\n",
                (unsigned long long)(kernel_delta + ARCH_IMAGE_OFFSET));
#endif
    pstore_reserve(boot.cmdline);       /* (ramoops.*: an area the allocator leaves alone, ticket 0148) */
#ifdef ARCH_IMAGE_TAKEN_OUT             /* (boot_read left it out of boot.mmap: what is below it is used too) */
    pmm_init(0);
#else
    pmm_init(image_phys(_end));         /* (and not the modules; below a relocated image: left alone) */
#endif
    uvm_init();
    pstore_init();                      /* (the last run's log out of it; this run's into it; after uvm_init:
                                           a copy over 2 KiB is a vmalloc block, whose slot vm_init sets up) */
    print_free("");

    static char cmdline[sizeof boot.cmdline];
    memcpy(cmdline, boot.cmdline, sizeof cmdline);
    hide_secrets(boot.cmdline);         /* (what /proc/cmdline and the log show: no passphrase) */
    if (cmdline[0]) {
        kprintf("rainyday: command line: %s\n", boot.cmdline);
        parse_cmdline(cmdline);
    }

    fs_init();
    if (!boot.nmods && !opt_root) {
        kprintf("rainyday: no initramfs (give one with -initrd)\n");
        machine_halt(0x11);
    }
    if (boot.nmods) {
        for (int i = 0; i < boot.nmods; i++) {  /* each module in turn: a later file replaces an earlier */
            int r = initramfs_load(P2V(boot.mods[i].start), boot.mods[i].end - boot.mods[i].start);
            if (r < 0) {
                kprintf("rainyday: the initramfs (module %d) is damaged (error %d)\n", i, -r);
                machine_halt(0x11);
            }
        }
        for (int i = 0; i < boot.nmods; i++)
            pmm_release(boot.mods[i].start, boot.mods[i].end);
    }
    mount_init();
    make_dev();
    procfs_init();
    print_free(" after the initramfs");

    boot_epoch = rtc_epoch();
    arch_init_clock();
    vdso_init();                        /* (the clock's base set) */
    random_init();                      /* the clocks run: their jitter seeds it */
    arch_init_devices();
    iommu_irq_init();                   /* interrupt remapping (VT-d), before the PCI drivers */
    acpi_aml_init();                    /* the firmware's namespace: PCI routing, the power button */
    iommu_open();                       /* (it may be a PCI function: after the routing is known) */
    virtio_blk_init();
    virtio_input_init();
    ahci_init();
    nvme_init();
    sdhci_init();
    iommu_init();                       /* the drivers' devices pass through, gated ones are confined */
    vfio_init();                        /* what the drivers above were kept from */
    vfio_make_nodes();
    vfio_plat_init();
    loop_init();
    nbd_init();
    blk_scan_all();                     /* partitions; the nodes in /dev */
    pm_try_resume();                    /* an image on the resume disk: taken back (no return) */
    if (opt_root && mount_root(opt_root, opt_ro) < 0)
        panic("cannot mount the root filesystem");
    net_init();
    sysfs_init();                       /* after the devices are found */
    pciehp_init();                      /* PCIe ports' hotplug slots (their cards told to sysfs) */
    if (opt_root && !init_given)
        init_argv[0] = first_init();
    proc_start_init(init_argv[0], init_argv, opt_cwd);
    arch_start_threads();
    ktest_start();                      /* (ktest=: the kernel's self-tests) */
    scheduler();
}
