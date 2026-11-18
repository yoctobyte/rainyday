/* Rainyday Xtensa (ESP32-S3): the user window, programs at fixed addresses
 * without an MMU in front of RAM (ticket 0014; asm/layout.h has the
 * numbers). The cache MMU, which puts flash and PSRAM in the address
 * space 64 KiB at a time, gives every process the same 128 entries
 * (256..383), filled for the one running: a program linked there
 * (ET_EXEC) runs its code in place from flash, the same pages for every
 * process running it, and has its data and bss at a fixed address, its
 * own PSRAM pages. Its stack and heap are ordinary blocks, as for any
 * program; only what its code names by address needs the window.
 *
 * The cache in front of flash and PSRAM is reached by the virtual
 * address, and does not see the table change: the same page seen at two
 * addresses (the kernel's view of PSRAM and the window) is two sets of
 * lines, and a line written back after its entry changed lands in the
 * wrong page. So before entries change, every dirty line is written
 * back, and after, the caches are invalidated: then no line is older than
 * the table. A window is loaded only when a process needing another one
 * runs (a process without one leaves it be).
 *
 * Entries are never made invalid again: one the running program does not
 * use keeps whatever it last showed (nothing is protected without an MMU
 * anyway, and a correct program does not reach there). Espressif's QEMU
 * needs that: it keeps one copy of each flash page, which an entry made
 * invalid fills with 0xdeadbeef for every entry showing that page, the
 * kernel's own view of the initramfs included (esp32s3_cache.c,
 * esp32s3_mmu_invalidate_page). The silicon's table is a plain lookup.
 */
#include <stdint.h>
#include "asm/io.h"
#include "asm/layout.h"
#include "../../mm.h"
#include "../../kmalloc.h"
#include "../../lib/string.h"
#include "../../window.h"

#define MMU_TABLE       0x600C5000u
#define MMU_INVALID     (1u << 14)
#define MMU_PSRAM       (1u << 15)
#define DBUS_BASE       0x3C000000u
#define IBUS_BASE       0x42000000u

/* the ROM's (esp32s3.ld) */
void Cache_Invalidate_ICache_All(void);
void Cache_Invalidate_DCache_All(void);
int Cache_WriteBack_All(void);
uint32_t Cache_Suspend_DCache_Autoload(void);
void Cache_Resume_DCache_Autoload(uint32_t autoload);

struct window {
    uint16_t ent[WIN_ENTRIES];          /* the table's values (MMU_INVALID: none) */
    uint32_t own[WIN_ENTRIES];          /* a PSRAM page of its own there: its kernel address */
};

static struct window *loaded;           /* what the table holds */

static inline volatile uint32_t *entry(uint32_t i)
{
    return (volatile uint32_t *)(unsigned long)(MMU_TABLE + 4u * i);
}

/* every dirty line to memory, the table's window entries to w's (those
   it uses; w 0: none changed), then no line kept: with interrupts held,
   so that nothing dirties a line in between */
IRAM static void reload(struct window *w)
{
    uint32_t ps;
    __asm__ volatile ("rsil %0, 15" : "=a"(ps));
    uint32_t al = Cache_Suspend_DCache_Autoload();
    Cache_WriteBack_All();
    for (uint32_t i = 0; w && i < WIN_ENTRIES; i++)
        if (w->ent[i] != MMU_INVALID && *entry(WIN_FIRST + i) != w->ent[i])
            *entry(WIN_FIRST + i) = w->ent[i];
    Cache_Invalidate_DCache_All();
    Cache_Invalidate_ICache_All();
    Cache_Resume_DCache_Autoload(al);
    __asm__ volatile ("wsr %0, ps; rsync; isync" : : "a"(ps));
}

struct window *window_new(void)
{
    struct window *w = kmalloc(sizeof *w);
    if (!w)
        return 0;
    for (uint32_t i = 0; i < WIN_ENTRIES; i++) {
        w->ent[i] = MMU_INVALID;
        w->own[i] = 0;
    }
    return w;
}

/* the window's entry for a program address (either view), or -1 */
int window_index(uint32_t va)
{
    if (va - WIN_DBUS < WIN_ENTRIES * WIN_PAGE)
        return (int)((va - WIN_DBUS) / WIN_PAGE);
    if (va - WIN_IBUS < WIN_ENTRIES * WIN_PAGE)
        return (int)((va - WIN_IBUS) / WIN_PAGE);
    return -1;
}

/* entry i shows the flash (or PSRAM) page the kernel sees at kva (64
   KiB-aligned): 0, or -1 if kva is not such a page or i is taken */
int window_map_kernel_page(struct window *w, int i, uint32_t kva)
{
    if ((kva & (WIN_PAGE - 1)) || kva - DBUS_BASE >= 0x2000000u || w->ent[i] != MMU_INVALID)
        return -1;
    uint32_t v = *entry((kva - DBUS_BASE) / WIN_PAGE);
    if (v & MMU_INVALID)
        return -1;
    w->ent[i] = (uint16_t)v;
    return 0;
}

/* entry i gets a PSRAM page of its own, zeroed: its kernel address (for
   filling it before the window is loaded), or 0 */
uint32_t window_map_new_page(struct window *w, int i)
{
    if (w->ent[i] != MMU_INVALID)
        return w->own[i];               /* (two segments sharing a page) */
    uint32_t kva = arch_bulk_alloc_aligned(WIN_PAGE, WIN_PAGE);
    if (!kva)
        return 0;
    w->ent[i] = (uint16_t)*entry((kva - DBUS_BASE) / WIN_PAGE);
    w->own[i] = kva;
    return kva;
}

/* the running process's window (0: it has none; the loaded one stays) */
void window_switch(struct window *w)
{
    if (w && w != loaded) {
        reload(w);
        loaded = w;
    }
}

void window_free(struct window *w)
{
    if (!w)
        return;
    if (w == loaded) {
        reload(0);
        loaded = 0;
    } else {                            /* (its pages' lines, through the kernel's view too) */
        uint32_t ps;
        __asm__ volatile ("rsil %0, 15" : "=a"(ps));
        uint32_t al = Cache_Suspend_DCache_Autoload();
        Cache_WriteBack_All();
        Cache_Invalidate_DCache_All();
        Cache_Resume_DCache_Autoload(al);
        __asm__ volatile ("wsr %0, ps; rsync" : : "a"(ps));
    }
    for (uint32_t i = 0; i < WIN_ENTRIES; i++)
        if (w->own[i])
            arch_bulk_free(w->own[i], WIN_PAGE);
    kfree(w);
}
