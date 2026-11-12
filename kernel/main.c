/* Gibux kernel entry. */
#include <stdint.h>
#include "console.h"
#include "kprintf.h"
#include "panic.h"
#include "mm.h"
#include "multiboot.h"
#include "proc.h"
#include "arch/x86_64/io.h"
#include "arch/x86_64/trap.h"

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

/* The legacy 8259 PICs: mask every line until there are interrupt handlers. */
static void pic_disable(void)
{
    outb(0x21, 0xFF);
    outb(0xA1, 0xFF);
}

/* The module's command line, split on spaces, is the program's argv. */
static int split_args(char *s, char *argv[], int max)
{
    int n = 0;
    while (*s && n < max - 1) {
        while (*s == ' ')
            *s++ = 0;
        if (!*s)
            break;
        argv[n++] = s;
        while (*s && *s != ' ')
            s++;
    }
    argv[n] = 0;
    return n;
}

void kmain(uint64_t mbi_phys)
{
    console_init();
    kprintf("Hello from Gibux.\n");

    struct multiboot_info *mbi = P2V(mbi_phys);
    if (!(mbi->flags & MBI_FLAG_MMAP))
        panic("the loader gave no memory map");

    pic_disable();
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

    if (!mods) {
        kprintf("gibux: no program to run (give one with -initrd)\n");
        machine_halt(0x10);
    }
    static char *argv[16];
    char *cmdline = mods[0].string ? P2V(mods[0].string) : "init";
    split_args(cmdline, argv, 16);
    if (!argv[0])
        argv[0] = "init";
    proc_start_init(P2V(mods[0].mod_start), mods[0].mod_end - mods[0].mod_start, argv);
}
