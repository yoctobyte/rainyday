/* Gibux Xtensa (ESP32-S3): PSRAM, the external RAM behind the cache (ticket
 * 0014). It is reached through the cache MMU, one 64 KB page per table
 * entry (bit 15: PSRAM rather than flash). The I- and D-bus share the
 * table, so a PSRAM page mapped at entry k is data at 0x3C000000 + k * 64K
 * and code at 0x42000000 + k * 64K: programs' code goes here and runs in
 * place, written through the data side, published to the instruction side
 * (psram_code_sync). The D-cache is write-back and does not snoop the
 * I-cache: published means written back, then invalidated.
 *
 * Found at boot, used when there: the pages are mapped from the top of the
 * table, and a write-and-read test says how much is there (probe()). Not yet:
 * the MSPI controller's set-up for the chip (octal on the test board, quad
 * on the SuperMini), which ESP-IDF's bootloader does not do for an app;
 * Espressif's QEMU needs none. Until it is here, a board finds no PSRAM.
 *
 * Kept from PSRAM: the kernel's own memory (DMA, and code touched while
 * flash is written, need SRAM); it holds programs' images.
 */
#include <stdint.h>
#include "asm/io.h"
#include "asm/layout.h"
#include "../../kprintf.h"
#include "../../lib/string.h"

#define MMU_TABLE       0x600C5000u     /* 512 entries, shared by both buses */
#define MMU_ENTRIES     512
#define MMU_INVALID     (1u << 14)
#define MMU_PSRAM       (1u << 15)
#define MMU_PAGE        0x10000u
#define DBUS_BASE       0x3C000000u
#define IBUS_BASE       0x42000000u
#define PSRAM_MAX_PAGES 128             /* 8 MB: the octal S3R8 */
#define FIRST_ENTRY     (MMU_ENTRIES - PSRAM_MAX_PAGES)
#define PSRAM_DBUS      (DBUS_BASE + FIRST_ENTRY * MMU_PAGE)    /* 0x3D800000 */
#define PG              4096u           /* the allocator's page */

void Cache_Invalidate_Addr(uint32_t addr, uint32_t size);      /* the ROM's (esp32s3.ld) */
void Cache_WriteBack_Addr(uint32_t addr, uint32_t size);

static uint32_t psram_bytes;
static uint8_t used[PSRAM_MAX_PAGES * (MMU_PAGE / PG) / 8];   /* a bit per 4 KB page */

static void map(int n)
{
    for (int i = 0; i < PSRAM_MAX_PAGES; i++)
        writel(i < n ? MMU_PSRAM | (uint32_t)i : MMU_INVALID, REG(MMU_TABLE + 4u * (FIRST_ENTRY + i)));
    Cache_Invalidate_Addr(PSRAM_DBUS, PSRAM_MAX_PAGES * MMU_PAGE);
}

int probe_rw32(uint32_t addr, uint32_t value);     /* entry.S: -1 if it faulted */

/* how many 64 KB pages there are: those that take a word without a bus
   error (Espressif's QEMU faults past the chip), then of those the ones
   that answer as themselves: each page's first word gets its own number,
   last to first, so a chip of half the size (which repeats itself on
   silicon) shows the upper half's numbers in its lower half */
static int probe(void)
{
    int n = 0;
    while (n < PSRAM_MAX_PAGES && probe_rw32(PSRAM_DBUS + (uint32_t)n * MMU_PAGE, 0) == 0)
        n++;
    volatile uint32_t *w[PSRAM_MAX_PAGES];
    for (int i = 0; i < n; i++)
        w[i] = (volatile uint32_t *)(unsigned long)(PSRAM_DBUS + (uint32_t)i * MMU_PAGE);
    for (int i = n - 1; i >= 0; i--)
        *w[i] = 0x5A5A0000u | (uint32_t)i;
    Cache_WriteBack_Addr(PSRAM_DBUS, (uint32_t)n * MMU_PAGE);
    Cache_Invalidate_Addr(PSRAM_DBUS, (uint32_t)n * MMU_PAGE);
    int k = 0;
    while (k < n && *w[k] == (0x5A5A0000u | (uint32_t)k))
        k++;
    int p = 1;                          /* a power of two, 1 MB at least, or none */
    while (p * 2 <= k)
        p *= 2;
    return k >= 16 ? p : 0;
}

void psram_init(void)
{
    map(PSRAM_MAX_PAGES);
    int n = probe();
    map(n);
    psram_bytes = (uint32_t)n * MMU_PAGE;
    if (n)
        kprintf("gibux: PSRAM: %u KiB at %#x (code at %#x)\n", psram_bytes >> 10, PSRAM_DBUS,
                PSRAM_DBUS - DBUS_BASE + IBUS_BASE);
    else
        kprintf("gibux: no PSRAM\n");
}

static int is_used(uint32_t i) { return used[i / 8] >> (i % 8) & 1; }

static void mark(uint32_t i, int on)
{
    if (on)
        used[i / 8] |= (uint8_t)(1u << (i % 8));
    else
        used[i / 8] &= (uint8_t)~(1u << (i % 8));
}

/* bytes of PSRAM in a row, zeroed, at its data address; 0: none */
uint32_t arch_bulk_alloc(uint32_t bytes)
{
    uint32_t n = (bytes + PG - 1) / PG, pages = psram_bytes / PG;
    for (uint32_t first = 0; first + n <= pages; first++) {
        uint32_t i = 0;
        while (i < n && !is_used(first + i))
            i++;
        if (i < n) {
            first += i;
            continue;
        }
        for (i = 0; i < n; i++)
            mark(first + i, 1);
        uint32_t va = PSRAM_DBUS + first * PG;
        memset((void *)(unsigned long)va, 0, n * PG);
        return va;
    }
    return 0;
}

/* 1: [va, va + bytes) was PSRAM, and is free again */
int arch_bulk_free(uint32_t va, uint32_t bytes)
{
    if (va < PSRAM_DBUS || va - PSRAM_DBUS >= psram_bytes)
        return 0;
    for (uint32_t i = (va - PSRAM_DBUS) / PG; i < (va - PSRAM_DBUS + bytes + PG - 1) / PG; i++)
        mark(i, 0);
    return 1;
}

uint32_t arch_bulk_free_bytes(void)
{
    uint32_t f = 0;
    for (uint32_t i = 0; i < psram_bytes / PG; i++)
        f += !is_used(i);
    return f * PG;
}

/* where code written at the data address va runs */
uint32_t arch_code_addr(uint32_t va)
{
    if (va >= PSRAM_DBUS && va - PSRAM_DBUS < psram_bytes)
        return va - DBUS_BASE + IBUS_BASE;
    return va + IRAM_DRAM_DELTA;        /* internal SRAM */
}

/* code written through the data side at va becomes what the instruction
   side runs. PSRAM: the D-cache's lines written back, the I-cache's for
   that address dropped. SRAM: no cache; the two views are one memory on
   silicon, two in Espressif's QEMU, so the words are copied across (on
   silicon onto themselves), in words: the instruction bus takes no less. */
void arch_code_sync(uint32_t va, uint32_t len)
{
    uint32_t lo = va & ~3u, hi = (va + len + 3) & ~3u;
    if (va >= PSRAM_DBUS && va - PSRAM_DBUS < psram_bytes) {
        Cache_WriteBack_Addr(lo, hi - lo);
        Cache_Invalidate_Addr(arch_code_addr(lo), hi - lo);
    } else {
        for (uint32_t a = lo; a < hi; a += 4)
            *(volatile uint32_t *)(unsigned long)(a + IRAM_DRAM_DELTA) = *(volatile uint32_t *)(unsigned long)a;
    }
    __asm__ volatile ("isync");
}
