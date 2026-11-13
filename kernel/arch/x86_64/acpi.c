/* Gibux x86-64: the ACPI tables, read for the processors and interrupt
   controllers (the MADT). The root pointer (RSDP) is found where a BIOS
   puts it: the first KiB of the EBDA, or 0xE0000..0xFFFFF, unless the
   loader handed a copy over (Multiboot2 does; under UEFI there is no BIOS
   area to look in). Then the RSDT
   or XSDT, and the "APIC" table among them. Nothing is interpreted beyond
   that (no AML). */
#include <stdint.h>
#include "apic.h"
#include "../../mm.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "../../multiboot.h"

struct acpi_info acpi;

struct sdt {
    char sig[4];
    uint32_t length;
    uint8_t revision, checksum;
    char oem[6], oem_table[8];
    uint32_t oem_rev, creator, creator_rev;
} __attribute__((packed));

static int sum_ok(const void *p, uint32_t n)
{
    uint8_t s = 0;
    for (uint32_t i = 0; i < n; i++)
        s = (uint8_t)(s + ((const uint8_t *)p)[i]);
    return s == 0;
}

static const uint8_t *find_rsdp_in(uint64_t from, uint64_t len)
{
    for (uint64_t a = from; a + 20 <= from + len; a += 16) {
        const uint8_t *p = P2V(a);
        if (memcmp(p, "RSD PTR ", 8) == 0 && sum_ok(p, 20))
            return p;
    }
    return 0;
}

static const uint8_t *find_rsdp(void)
{
    if (boot.rsdp_len >= 20 && memcmp(boot.rsdp, "RSD PTR ", 8) == 0 && sum_ok(boot.rsdp, 20))
        return boot.rsdp;
    uint64_t ebda = (uint64_t)*(const uint16_t *)P2V(0x40E) << 4;
    const uint8_t *r = ebda >= 0x80000 && ebda < 0xA0000 ? find_rsdp_in(ebda, 1024) : 0;
    return r ? r : find_rsdp_in(0xE0000, 0x20000);
}

static void read_madt(const struct sdt *t)
{
    const uint8_t *p = (const uint8_t *)t;
    acpi.lapic_phys = *(const uint32_t *)(p + 36);
    for (uint32_t off = 44; off + 2 <= t->length;) {
        uint8_t type = p[off], len = p[off + 1];
        if (len < 2)
            break;
        const uint8_t *e = p + off;
        switch (type) {
        case 0:                         /* a processor's local APIC */
            if ((*(const uint32_t *)(e + 4) & 1) && acpi.ncpu < MAXCPU)
                acpi.apic_id[acpi.ncpu++] = e[3];
            break;
        case 1:                         /* an I/O APIC (the first one) */
            if (!acpi.ioapic_phys) {
                acpi.ioapic_phys = *(const uint32_t *)(e + 4);
                acpi.ioapic_gsi = *(const uint32_t *)(e + 8);
            }
            break;
        case 2:                         /* an ISA interrupt source override */
            if (e[3] < 16) {
                acpi.gsi[e[3]] = *(const uint32_t *)(e + 4);
                acpi.flags[e[3]] = *(const uint16_t *)(e + 8);
            }
            break;
        case 5:                         /* the local APICs' 64-bit address */
            acpi.lapic_phys = *(const uint64_t *)(e + 4);
            break;
        }
        off += len;
    }
}

int acpi_init(void)
{
    for (int i = 0; i < 16; i++)
        acpi.gsi[i] = (uint32_t)i;
    const uint8_t *rsdp = find_rsdp();
    if (!rsdp)
        return -1;
    int x = rsdp[15] >= 2 && *(const uint64_t *)(rsdp + 24);
    uint64_t root = x ? *(const uint64_t *)(rsdp + 24) : *(const uint32_t *)(rsdp + 16);
    const struct sdt *r = P2V(root);
    if (!sum_ok(r, r->length))
        return -1;
    uint32_t n = (r->length - sizeof *r) / (x ? 8 : 4);
    const uint8_t *entries = (const uint8_t *)r + sizeof *r;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t a = x ? *(const uint64_t *)(entries + 8 * i) : *(const uint32_t *)(entries + 4 * i);
        const struct sdt *t = P2V(a);
        if (memcmp(t->sig, "APIC", 4) == 0 && sum_ok(t, t->length)) {
            read_madt(t);
            return acpi.ncpu > 0 && acpi.lapic_phys ? 0 : -1;
        }
    }
    return -1;
}
