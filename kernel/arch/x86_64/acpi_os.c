/* Rainyday x86-64: what the AML interpreter reaches the machine with
   (kernel/acpi/aml_os.h): the heap, the console, memory, I/O ports, PCI
   configuration space (mechanism #1), the clock, and the FACS's global
   lock. Callers hold the big kernel lock, so the 0xCF8/0xCFC pair and the
   mappings below need no lock of their own. */
#include <stdint.h>
#include <stdarg.h>
#include "apic.h"
#include "asm/io.h"
#include "asm/clock.h"
#include "asm/atomic.h"
#include "../../acpi/aml_os.h"
#include "../../kmalloc.h"
#include "../../kprintf.h"
#include "../../mm.h"
#include "../../lib/string.h"

void *aml_os_alloc(size_t n)
{
    return kzalloc(n ? n : 1);
}

void aml_os_free(void *p)
{
    if (p)
        kfree(p);
}

void aml_os_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    kvprintf(fmt, ap);
    va_end(ap);
}

/* memory: the direct map below 4 GiB; above it, pages mapped once and
   kept (a few, as the firmware's regions are few) */
#define NMAPS 16
static struct { uint64_t page; uint8_t *va; } maps[NMAPS];

static volatile uint8_t *mem_at(uint64_t addr, int bytes)
{
    if (addr <= DIRECT_MAP_SIZE && (uint64_t)bytes <= DIRECT_MAP_SIZE - addr)
        return P2V(addr);               /* (no wrap near 2^64: 0032) */
    if (addr + (uint64_t)bytes < addr)
        return 0;
    uint64_t page = addr & ~(uint64_t)(PAGE_SIZE - 1);
    if ((addr + (uint64_t)bytes - 1) / PAGE_SIZE != addr / PAGE_SIZE)
        return 0;
    for (int i = 0; i < NMAPS; i++)
        if (maps[i].va && maps[i].page == page)
            return maps[i].va + (addr - page);
    for (int i = 0; i < NMAPS; i++)
        if (!maps[i].va) {
            maps[i].va = ioremap(page, PAGE_SIZE);
            if (!maps[i].va)
                return 0;
            maps[i].page = page;
            return maps[i].va + (addr - page);
        }
    return 0;
}

int aml_os_mem(int write, uint64_t addr, int width, uint64_t *v)
{
    volatile uint8_t *p = mem_at(addr, width / 8);
    if (!p)
        return -1;
    switch (width) {
    case 8:
        if (write) *p = (uint8_t)*v; else *v = *p;
        return 0;
    case 16:
        if (write) *(volatile uint16_t *)p = (uint16_t)*v; else *v = *(volatile uint16_t *)p;
        return 0;
    case 32:
        if (write) *(volatile uint32_t *)p = (uint32_t)*v; else *v = *(volatile uint32_t *)p;
        return 0;
    case 64:
        if (write) *(volatile uint64_t *)p = *v; else *v = *(volatile uint64_t *)p;
        return 0;
    }
    return -1;
}

int aml_os_io(int write, uint64_t port, int width, uint64_t *v)
{
    uint16_t p = (uint16_t)port;
    if (port > 0xFFFF)
        return -1;
    switch (width) {
    case 8:
        if (write) outb(p, (uint8_t)*v); else *v = inb(p);
        return 0;
    case 16:
        if (write) outw(p, (uint16_t)*v); else *v = inw(p);
        return 0;
    case 32:
        if (write) outl(p, (uint32_t)*v); else *v = inl(p);
        return 0;
    }
    return -1;
}

int aml_os_pci(int write, uint16_t seg, uint8_t bus, uint8_t dev, uint8_t fn,
               uint32_t off, int width, uint64_t *v)
{
    if (seg || dev > 31 || fn > 7 || off + (uint32_t)width / 8 > 256)
        return -1;                      /* (one segment; the first 256 bytes) */
    if (width == 64) {                  /* as two dwords */
        uint64_t lo = *v, hi = *v >> 32;
        if (aml_os_pci(write, seg, bus, dev, fn, off, 32, &lo) < 0 ||
            aml_os_pci(write, seg, bus, dev, fn, off + 4, 32, &hi) < 0)
            return -1;
        if (!write)
            *v = lo | hi << 32;
        return 0;
    }
    outl(0xCF8, 0x80000000u | (uint32_t)bus << 16 | (uint32_t)dev << 11 | (uint32_t)fn << 8 | (off & 0xFC));
    uint16_t data = (uint16_t)(0xCFC + (off & 3));
    switch (width) {
    case 8:
        if (write) outb(data, (uint8_t)*v); else *v = inb(data);
        return 0;
    case 16:
        if (write) outw(data, (uint16_t)*v); else *v = inw(data);
        return 0;
    case 32:
        if (write) outl(data, (uint32_t)*v); else *v = inl(data);
        return 0;
    }
    return -1;
}

struct sdt_hdr {
    char sig[4];
    uint32_t length;
    uint8_t revision, checksum;
    char oem[6], oem_table[8];
};

const void *aml_os_map_table(uint64_t addr)
{
    if (addr + sizeof(struct sdt_hdr) > DIRECT_MAP_SIZE)
        return 0;
    const struct sdt_hdr *h = P2V(addr);
    return addr + h->length <= DIRECT_MAP_SIZE ? h : 0;
}

static int id_is(const char *field, int n, const char *want)
{
    if (!want || !*want)
        return 1;
    for (int i = 0; i < n; i++) {
        char w = want[i];
        if (!w)
            return field[i] == 0 || field[i] == ' ';
        if (field[i] != w)
            return 0;
    }
    return 1;
}

const void *aml_os_find_table(const char sig[4], const char *oem_id, const char *oem_table_id)
{
    for (int i = 0;; i++) {
        const struct sdt_hdr *h = acpi_find_table(sig, i);
        if (!h)
            return 0;
        if (id_is(h->oem, 6, oem_id) && id_is(h->oem_table, 8, oem_table_id))
            return h;
    }
}

/* Sleep and Stall wait in place: the namespace runs under the big lock,
   at boot or from the scheduler's deferred work */
void aml_os_sleep_ms(uint64_t ms)
{
    uint64_t end = clock_ns() + ms * 1000000;
    while (clock_ns() < end)
        __asm__ volatile ("pause");
}

void aml_os_stall_us(uint64_t us)
{
    uint64_t end = clock_ns() + us * 1000;
    while (clock_ns() < end)
        __asm__ volatile ("pause");
}

uint64_t aml_os_ticks_100ns(void)
{
    return clock_ns() / 100;
}

/* the FACS global lock (ACPI 6.5 §5.2.10.1): bit 1 owned, bit 0 pending */
int aml_os_global_lock(int acquire)
{
    if (!acpi.facs)
        return 1;
    volatile uint32_t *lock = (volatile uint32_t *)((uint8_t *)acpi.facs + 16);
    uint32_t old, new;
    if (acquire) {
        for (int tries = 0; tries < 100000; tries++) {
            do {
                old = *lock;
                new = (old & ~3u) | 2u | ((old >> 1) & 1u);
            } while (cmpxchg32(lock, old, new) != old);
            if (new < 3)
                return 1;
            __asm__ volatile ("pause");     /* (the firmware has it: it releases soon) */
        }
        return 0;
    }
    do {
        old = *lock;
        new = old & ~3u;
    } while (cmpxchg32(lock, old, new) != old);
    if ((old & 1) && acpi.pm1a_cnt)     /* pending: tell the firmware (GBL_RLS) */
        outw(acpi.pm1a_cnt, (uint16_t)(inw(acpi.pm1a_cnt) | 1u << 2));
    return 1;
}
