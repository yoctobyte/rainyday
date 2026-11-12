/* Gibux kernel entry. */
#include <stdint.h>
#include "console.h"
#include "kprintf.h"
#include "panic.h"
#include "mm.h"
#include "multiboot.h"
#include "proc.h"
#include "fs.h"
#include "lib/string.h"
#include "tty.h"
#include "net/net.h"
#include "arch/x86_64/io.h"
#include "arch/x86_64/trap.h"
#include "arch/x86_64/irq.h"

extern uint64_t boot_epoch;            /* syscall.c */
extern const char *trace_name;         /* syscall.c */

extern char _end[];                     /* the linker: end of the kernel's .bss */

/* QEMU's isa-debug-exit device (-device isa-debug-exit,iobase=0xf4): writing
   v makes QEMU exit with status (v << 1) | 1. */
#define QEMU_EXIT_PORT 0xF4

void machine_halt(int code)
{
    outb(QEMU_EXIT_PORT, (uint8_t)code);
    for (;;)
        cpu_halt();
}

void panic(const char *msg)
{
    kprintf("\ngibux: panic: %s\n", msg);
    machine_halt(0x7F);
}

/* The kernel command line (QEMU: -append):
     [cwd=DIR] [export=FILE] -- PROGRAM ARG...
   Words before "--" are settings; the rest is the first program's argv, its
   path looked up from DIR (default /). Without "--" the program is /init.
   export=FILE: at shutdown, send FILE's bytes out of the second serial line. */
static char *opt_cwd = "/";
static char *opt_export;
static char *init_argv[32] = { "/init", 0 };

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

static void parse_cmdline(char *s)
{
    char *w = next_word(&s);            /* the loader puts the kernel's own path first */
    while ((w = next_word(&s))) {
        if (strcmp(w, "--") == 0) {
            int n = 0;
            while (n < 31 && (w = next_word(&s)))
                init_argv[n++] = w;
            if (n)
                init_argv[n] = 0;
            return;
        }
        if (memcmp(w, "cwd=", 4) == 0)
            opt_cwd = w + 4;
        else if (memcmp(w, "export=", 7) == 0)
            opt_export = w + 7;
        else if (memcmp(w, "trace=", 6) == 0)
            trace_name = w + 6;
        else
            kprintf("gibux: ignoring '%s' on the command line\n", w);
    }
}

static void export_file(const char *path)
{
    struct inode *dir, *ip;
    if (fs_lookup(fs_root(), opt_cwd, &dir) < 0 || fs_lookup(dir, path, &ip) < 0 ||
        (ip->mode & S_IFMT) != S_IFREG) {
        kprintf("gibux: export: %s: no such file\n", path);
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
    kprintf("gibux: exported %s (%lu bytes)\n", path, ip->size);
}

/* /dev, whatever the initramfs brought */
static void make_dev(void)
{
    static const struct { const char *name; uint32_t mode, rdev; } nodes[] = {
        { "/dev/console", S_IFCHR | 0600, DEV_CONSOLE },
        { "/dev/tty",     S_IFCHR | 0666, DEV_TTY },
        { "/dev/ttyS0",   S_IFCHR | 0660, DEV_TTYS0 },
        { "/dev/null",    S_IFCHR | 0666, DEV_NULL },
        { "/dev/zero",    S_IFCHR | 0666, DEV_ZERO },
        { "/dev/random",  S_IFCHR | 0666, DEV_RANDOM },
        { "/dev/urandom", S_IFCHR | 0666, DEV_URANDOM },
        { "/dev/ptmx",    S_IFCHR | 0666, DEV_PTMX },
    };
    struct inode *ip;
    fs_create(fs_root(), "/dev", S_IFDIR | 0755, &ip);
    fs_create(fs_root(), "/tmp", S_IFDIR | 01777, &ip);
    fs_create(fs_root(), "/dev/pts", S_IFDIR | 0755, &ip);
    for (unsigned i = 0; i < sizeof nodes / sizeof nodes[0]; i++)
        fs_mknod(fs_root(), nodes[i].name, nodes[i].mode, nodes[i].rdev);
    if (fs_lookup(fs_root(), "/dev/console", &ip) == 0)
        file_console()->inode = ip;     /* what fstat and /proc/self/fd show */
}

/* QEMU exits with 33 when the first program exits 0, 35 otherwise. */
void kernel_shutdown(int status)
{
    if (opt_export)
        export_file(opt_export);
    machine_halt(status == 0 ? 0x10 : 0x11);
}

void kmain(uint64_t mbi_phys)
{
    console_init();
    tty_init();
    kprintf("Hello from Gibux.\n");

    struct multiboot_info *mbi = P2V(mbi_phys);
    if (!(mbi->flags & MBI_FLAG_MMAP))
        panic("the loader gave no memory map");

    cpu_init();

    /* free memory starts past the kernel image and the modules */
    uint64_t first_free = (uint64_t)_end - KERNEL_VMA;
    struct multiboot_module *mods = 0;
    if ((mbi->flags & MBI_FLAG_MODS) && mbi->mods_count) {
        mods = P2V(mbi->mods_addr);
        for (uint32_t i = 0; i < mbi->mods_count; i++)
            if (mods[i].mod_end > first_free)
                first_free = mods[i].mod_end;
    }
    pmm_init(mbi, first_free);
    vm_init();
    kprintf("gibux: %lu MiB free\n", frames_free() * PAGE_SIZE >> 20);

    if ((mbi->flags & MBI_FLAG_CMDLINE) && mbi->cmdline)
        parse_cmdline(P2V(mbi->cmdline));

    fs_init();
    if (!mods) {
        kprintf("gibux: no initramfs (give one with -initrd)\n");
        machine_halt(0x11);
    }
    int r = initramfs_load(P2V(mods[0].mod_start), mods[0].mod_end - mods[0].mod_start);
    if (r < 0) {
        kprintf("gibux: the initramfs is damaged (error %d)\n", -r);
        machine_halt(0x11);
    }
    for (uint32_t i = 0; i < mbi->mods_count; i++)
        pmm_release(mods[i].mod_start, mods[i].mod_end);
    make_dev();
    procfs_init();
    kprintf("gibux: %lu MiB free after the initramfs\n", frames_free() * PAGE_SIZE >> 20);

    boot_epoch = rtc_epoch();
    irq_init();
    net_init();
    proc_start_init(init_argv[0], init_argv, opt_cwd);
    scheduler();
}
