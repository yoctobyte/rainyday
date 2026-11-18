/* Rainyday Xtensa (ESP32-S3): PSRAM, the external RAM behind the cache (ticket
 * 0014). It is reached through the cache MMU, one 64 KB page per table
 * entry (bit 15: PSRAM rather than flash). The I- and D-bus share the
 * table, so a PSRAM page mapped at entry k is data at 0x3C000000 + k * 64K
 * and code at 0x42000000 + k * 64K: programs' code goes here and runs in
 * place, written through the data side, published to the instruction side
 * (psram_code_sync). The D-cache is write-back and does not snoop the
 * I-cache: published means written back, then invalidated.
 *
 * Found at boot, used when there. First the chip: the MSPI controller is
 * set up for an octal PSRAM (the ESP32-S3R8 of the test board) at 40 MHz,
 * and the chip's mode registers say who made it and how big it is
 * (octal_init: ESP-IDF v6.0.1's esp_psram_impl_octal.c, Apache-2.0, as
 * transcribed and proven on the board by pxx2; ESP-IDF slows the flash's
 * SPI0 too while it talks to the mode registers, this slows only SPI1).
 * Then the memory: the pages are mapped from the top of the table, and a
 * write-and-read test says how much answers (probe()), which is what
 * decides (Espressif's QEMU has PSRAM without any set-up). Not yet: a quad
 * chip (the SuperMini's), which is found as none.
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

/* the ROM's (esp32s3.ld) */
void Cache_Invalidate_Addr(uint32_t addr, uint32_t size);
int rom_Cache_WriteBack_Addr(uint32_t addr, uint32_t size);
uint32_t Cache_Suspend_DCache_Autoload(void);
void Cache_Resume_DCache_Autoload(uint32_t autoload);
void Cache_Resume_DCache(uint32_t autoload);
void esp_rom_opiflash_pin_config(void);
void esp_rom_spi_set_dtr_swap_mode(int spi, _Bool wr_swap, _Bool rd_swap);
void esp_rom_opiflash_exec_cmd(int spi_num, int mode, uint32_t cmd, int cmd_bit_len, uint32_t addr,
                               int addr_bit_len, int dummy_bits, uint8_t *mosi_data, int mosi_bit_len,
                               uint8_t *miso_data, int miso_bit_len, uint32_t cs_mask, _Bool is_write_erase);

/* the D-cache's lines over [addr, addr + size) to memory. The ROM's own
   wants whole lines and the autoload (prefetch) held, as ESP-IDF's patch
   of it does: so whole lines, autoload suspended */
IRAM static void Cache_WriteBack_Addr(uint32_t addr, uint32_t size)
{
    uint32_t lo = addr & ~31u, hi = (addr + size + 31) & ~31u;
    uint32_t al = Cache_Suspend_DCache_Autoload();
    rom_Cache_WriteBack_Addr(lo, hi - lo);
    Cache_Resume_DCache_Autoload(al);
}

/* ---- the chip: an octal PSRAM (APS6408L-like), octal DTR, 40 MHz ---- */

#define SPI1_CLOCK          0x60002014u /* SPI_MEM_CLOCK_REG(1) */
#define SPI1_DDR            0x600020E0u
#define SPI1_CACHE_FCTRL    0x6000203Cu
#define SPI0_SRAM_CLK       0x60003050u
#define SPI0_CACHE_SCTRL    0x60003040u
#define SPI0_SRAM_CMD       0x60003044u
#define SPI0_SRAM_DRD_CMD   0x60003048u
#define SPI0_SRAM_DWR_CMD   0x6000304Cu
#define SPI0_SMEM_AC        0x600030DCu
#define SPI0_SMEM_DDR       0x600030E4u
#define SPI0_DATE           0x600033FCu
#define SYSCON_ACE0_ATTR    0x60026058u
#define IO_MUX_GPIO(n)      (0x60009004u + 4u * (n))
#define FUN_DRV_M           0x00000C00u
#define FUN_DRV_S           10
#define MCU_SEL_M           0x00007000u
#define MCU_SEL_S           12

#define OPI_DTR         7               /* the ROM's ESP_ROM_SPIFLASH_OPI_DTR_MODE */
#define CS1             (1u << 1)       /* the PSRAM's chip select */
#define SYNC_READ       0x0000
#define SYNC_WRITE      0x8080
#define REG_READ        0x4040
#define REG_WRITE       0xC0C0
#define RD_DUMMY        (2 * (10 - 1))
#define RD_REG_DUMMY    (2 * (5 - 1))
#define WR_DUMMY        (2 * (5 - 1))

IRAM static void setb(uint32_t a, uint32_t m) { writel(readl(REG(a)) | m, REG(a)); }
IRAM static void clrb(uint32_t a, uint32_t m) { writel(readl(REG(a)) & ~m, REG(a)); }
IRAM static void field(uint32_t a, uint32_t mask, int shift, uint32_t v)
{
    writel((readl(REG(a)) & ~mask) | ((v << shift) & mask), REG(a));
}

IRAM static uint16_t mr_read16(uint32_t addr)
{
    uint16_t v = 0;
    esp_rom_opiflash_exec_cmd(1, OPI_DTR, REG_READ, 16, addr, 32, RD_REG_DUMMY, 0, 0, (uint8_t *)&v, 16, CS1, 0);
    return v;
}

static uint32_t mrs;                    /* MR0..MR3, for the message */

/* the chip's size in bytes once the controller reaches it; 0: no octal
   PSRAM answered (SPI1 put back as it was)

   LICENCE: octal_init (to the end of this function) is transcribed from
   ESP-IDF v6.0.1, components/esp_psram/esp32s3/esp_psram_impl_octal.c,
   SPDX-FileCopyrightText: 2019-2025 Espressif Systems (Shanghai) CO LTD,
   SPDX-License-Identifier: Apache-2.0. It stays under the Apache License
   2.0 (http://www.apache.org/licenses/LICENSE-2.0); the rest of this file
   is MIT, as Rainyday is (NOTICE). */
IRAM static uint32_t octal_init(void)
{
    uint32_t spi1_clock = readl(REG(SPI1_CLOCK));
    static const uint8_t pins[] = { 27, 28, 31, 32, 33, 34, 35, 36, 37 };

    /* the pins: the octal data lines D4..D7 (GPIO 33..36) and DQS (37),
       drive strength 3 on the MSPI pins; CS1 is GPIO 26 */
    esp_rom_opiflash_pin_config();
    setb(SPI0_DATE, 0x10);              /* SPICLK_PAD_DRV_CTL_EN */
    field(SPI0_DATE, 0x3, 0, 3);        /* SMEM_SPICLK_FUN_DRV */
    field(SPI0_DATE, 0xC, 2, 3);        /* FMEM_SPICLK_FUN_DRV */
    for (unsigned i = 0; i < sizeof pins; i++)
        field(IO_MUX_GPIO(pins[i]), FUN_DRV_M, FUN_DRV_S, 3);
    field(IO_MUX_GPIO(26), MCU_SEL_M, MCU_SEL_S, 0);
    field(IO_MUX_GPIO(26), FUN_DRV_M, FUN_DRV_S, 3);

    /* chip-select timing (SPI0 and SPI1 share it); no ECC */
    setb(SPI0_SMEM_AC, 0x3);            /* CS_HOLD | CS_SETUP */
    field(SPI0_SMEM_AC, 0x00000F80, 7, 3);
    field(SPI0_SMEM_AC, 0x0000007C, 2, 3);
    field(SPI0_SMEM_AC, 0x7E000000, 25, 2);
    clrb(SYSCON_ACE0_ATTR, 1u << 8);

    /* SPI1 at 80/4 = 20 MHz for the mode registers */
    writel((3u << 16) | (1u << 8) | 3u, REG(SPI1_CLOCK));
    setb(SPI1_DDR, 0x2);                /* FMEM_VAR_DUMMY */
    esp_rom_spi_set_dtr_swap_mode(1, 0, 0);

    /* MR0: fixed latency, read latency 2, drive 0 (MR1 kept) */
    uint16_t mr01 = mr_read16(0);
    mr01 = (uint16_t)((mr01 & 0xFF00) | ((mr01 & ~0x3F) & 0xFF) | (2 << 2) | (1 << 5));
    esp_rom_opiflash_exec_cmd(1, OPI_DTR, REG_WRITE, 16, 0, 32, 0, (uint8_t *)&mr01, 16, 0, 0, CS1, 0);

    /* there? a word written and read back */
    uint32_t ref = 0x5A6B7C8D, got = 0;
    esp_rom_opiflash_exec_cmd(1, OPI_DTR, SYNC_WRITE, 16, 0, 32, WR_DUMMY, (uint8_t *)&ref, 32, 0, 0, CS1, 0);
    esp_rom_opiflash_exec_cmd(1, OPI_DTR, SYNC_READ, 16, 0, 32, RD_DUMMY, 0, 0, (uint8_t *)&got, 32, CS1, 0);
    if (got != ref) {
        writel(spi1_clock, REG(SPI1_CLOCK));
        return 0;
    }
    mrs = mr_read16(0) | (uint32_t)mr_read16(2) << 16;
    uint32_t density = (mrs >> 16) & 7;

    /* SPI1 back to the flash's ways; then SPI0, the cache's path: the
       PSRAM at 80/2 = 40 MHz, its commands, dummies and DTR */
    writel(spi1_clock, REG(SPI1_CLOCK));
    clrb(SPI1_CACHE_FCTRL, 0x2);        /* USR_CMD_4BYTE off: a quad flash */
    writel((1u << 16) | 1u, REG(SPI0_SRAM_CLK));
    setb(SPI0_CACHE_SCTRL, 0x00100000); /* SRAM_USR_WCMD */
    field(SPI0_SRAM_DWR_CMD, 0xF0000000, 28, 16 - 1);
    field(SPI0_SRAM_DWR_CMD, 0x0000FFFF, 0, SYNC_WRITE);
    setb(SPI0_CACHE_SCTRL, 0x00000020); /* SRAM_USR_RCMD */
    field(SPI0_SRAM_DRD_CMD, 0xF0000000, 28, 16 - 1);
    field(SPI0_SRAM_DRD_CMD, 0x0000FFFF, 0, SYNC_READ);
    field(SPI0_CACHE_SCTRL, 0x000FC000, 14, 32 - 1);   /* SRAM_ADDR_BITLEN */
    setb(SPI0_CACHE_SCTRL, 0x00000001); /* USR_SCMD_4BYTE */
    setb(SPI0_CACHE_SCTRL, 0x00000018); /* read and write dummies */
    field(SPI0_CACHE_SCTRL, 0x00000FC0, 6, RD_DUMMY - 1);
    setb(SPI0_SMEM_DDR, 0x2);           /* SMEM_VAR_DUMMY */
    field(SPI0_CACHE_SCTRL, 0x0FC00000, 22, WR_DUMMY - 1);
    clrb(SPI0_SMEM_DDR, 0xC);           /* no DDR data swap */
    setb(SPI0_SMEM_DDR, 0x1);           /* SMEM_DDR_EN */
    setb(SPI0_SRAM_CMD, 0x007C0000);    /* the octal phases */
    setb(SPI0_CACHE_SCTRL, 0x00200000); /* SRAM_OCT */
    Cache_Resume_DCache(0);
    return density == 1 ? 4u << 20 : density == 3 ? 8u << 20 : density == 5 ? 16u << 20 :
           density == 7 ? 32u << 20 : density == 6 ? 64u << 20 : 0;
}

static uint32_t psram_bytes;
static uint8_t used[PSRAM_MAX_PAGES * (MMU_PAGE / PG) / 8];   /* a bit per 4 KB page */
static uint16_t *refs;                  /* the page allocator's count of each page's users (in PSRAM) */

static void mark(uint32_t i, int on);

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
    uint32_t chip = octal_init();
    if (chip)
        kprintf("rainyday: PSRAM: octal, vendor %#x, %u MiB (MR0..3 %02x %02x %02x %02x)\n",
                (mrs >> 8) & 0x1F, chip >> 20, mrs & 0xFF, (mrs >> 8) & 0xFF, (mrs >> 16) & 0xFF, mrs >> 24);
    map(PSRAM_MAX_PAGES);
    int n = probe();
    if (chip && (uint32_t)n * MMU_PAGE > chip)
        n = (int)(chip / MMU_PAGE);
    map(n);
    psram_bytes = (uint32_t)n * MMU_PAGE;
    if (n) {                            /* the users' counts: the first pages */
        uint32_t pages = psram_bytes / PG, own = (pages * 2 + PG - 1) / PG;
        for (uint32_t i = 0; i < own; i++)
            mark(i, 1);
        refs = (uint16_t *)(unsigned long)PSRAM_DBUS;
        memset(refs, 0, own * PG);
    }
    if (n)
        kprintf("rainyday: PSRAM: %u KiB at %#x (code at %#x)\n", psram_bytes >> 10, PSRAM_DBUS,
                PSRAM_DBUS - DBUS_BASE + IBUS_BASE);
    else
        kprintf("rainyday: no PSRAM\n");
}

static int is_used(uint32_t i) { return used[i / 8] >> (i % 8) & 1; }

static void mark(uint32_t i, int on)
{
    if (on)
        used[i / 8] |= (uint8_t)(1u << (i % 8));
    else
        used[i / 8] &= (uint8_t)~(1u << (i % 8));
}

/* bytes of PSRAM in a row, zeroed, at its data address (a multiple of
   align: a power of two, at least a page); 0: none */
uint32_t arch_bulk_alloc_aligned(uint32_t bytes, uint32_t align)
{
    uint32_t n = (bytes + PG - 1) / PG, pages = psram_bytes / PG, step = align / PG;
    for (uint32_t first = 0; first + n <= pages; ) {
        uint32_t i = 0;
        while (i < n && !is_used(first + i))
            i++;
        if (i < n) {                    /* past the used page, to the next multiple */
            first = (first + i + step) / step * step;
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

uint32_t arch_bulk_alloc(uint32_t bytes)
{
    return arch_bulk_alloc_aligned(bytes, PG);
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

/* the users count of a PSRAM page the page allocator gave out (mm/pmm.c),
   or 0: not PSRAM */
uint16_t *arch_bulk_refs(uint32_t pa)
{
    if (pa < PSRAM_DBUS || pa - PSRAM_DBUS >= psram_bytes)
        return 0;
    return &refs[(pa - PSRAM_DBUS) / PG];
}

uint32_t arch_bulk_total_bytes(void)
{
    return psram_bytes;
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
