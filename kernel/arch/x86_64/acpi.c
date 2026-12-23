/* Rainyday x86-64: the ACPI tables, read for the processors and interrupt
   controllers (the MADT). The root pointer (RSDP) is found where a BIOS
   puts it: the first KiB of the EBDA, or 0xE0000..0xFFFFF, unless the
   loader handed a copy over (Multiboot2 does; under UEFI there is no BIOS
   area to look in). Then the RSDT
   or XSDT, and the "APIC" table among them. The AML in the DSDT and SSDTs
   is the AML unit's (kernel/acpi); without it \_S5 is found by its
   pattern. */
#include <stdint.h>
#include "apic.h"
#include "../../mm.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "../../multiboot.h"
#include "asm/io.h"
#include "asm/clock.h"
#include "../../acpi/acpi.h"
#include "efi.h"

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

/* the table at pa: in the direct map, or (past it: a 32-bit kernel's is
   short) mapped, its header first for its length; 0: cannot */
const struct sdt *acpi_table_at(uint64_t pa)
{
    if (pa <= DIRECT_MAP_SIZE - sizeof(struct sdt)) {
        const struct sdt *t = P2V(pa);
        if (pa + t->length <= DIRECT_MAP_SIZE)
            return t;
    }
    if (pa >> 40)                       /* (AML may name any address) */
        return 0;
    const struct sdt *t = ioremap(pa, sizeof *t);
    if (!t || t->length < sizeof *t || t->length > (4u << 20))
        return 0;
    return ioremap(pa, t->length);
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
        if (len < 2 || off + len > t->length)
            break;
        const uint8_t *e = p + off;
        /* each entry as long as its type's fields (the table's word: 0032) */
        static const uint8_t need[16] = { [0] = 8, [1] = 12, [2] = 10, [5] = 12, [9] = 16 };
        if (type < 16 && len < need[type])
            type = 0xFF;
        switch (type) {
        case 0:                         /* a processor's local APIC */
            if ((*(const uint32_t *)(e + 4) & 1) && acpi.ncpu < MAXCPU)
                acpi.apic_id[acpi.ncpu++] = e[3];
            break;
        case 1:                         /* an I/O APIC */
            if (acpi.nioapic < 4) {
                acpi.ioapic_id[acpi.nioapic] = e[2];
                acpi.ioapic_phys[acpi.nioapic] = *(const uint32_t *)(e + 4);
                acpi.ioapic_gsi[acpi.nioapic++] = *(const uint32_t *)(e + 8);
            }
            break;
        case 2:                         /* an ISA interrupt source override */
            if (e[3] < 16) {
                acpi.gsi[e[3]] = *(const uint32_t *)(e + 4);
                acpi.flags[e[3]] = *(const uint16_t *)(e + 8);
            }
            break;
        case 9: {                       /* a processor's local x2APIC (cloud-hypervisor lists */
            uint32_t id = *(const uint32_t *)(e + 4);       /* them so): xAPIC mode reaches ids < 255 */
            if ((*(const uint32_t *)(e + 8) & 1) && id < 255 && acpi.ncpu < MAXCPU)
                acpi.apic_id[acpi.ncpu++] = (uint8_t)id;
            break;
        }
        case 5:                         /* the local APICs' 64-bit address */
            acpi.lapic_phys = *(const uint64_t *)(e + 4);
            break;
        }
        off += len;
    }
}

/* \_S5 in the DSDT's AML, found without interpreting it: Name(_S5_,
   Package(){a, b, ...}), whose first two elements are the sleep types to
   write for "soft off" */
static void find_s5(const struct sdt *dsdt)
{
    const uint8_t *p = (const uint8_t *)dsdt + sizeof *dsdt;
    const uint8_t *end = (const uint8_t *)dsdt + dsdt->length;
    for (; p + 16 < end; p++) {        /* (what is read below stays in the table: 0032) */
        if (memcmp(p, "_S5_", 4) != 0 || !(p[-1] == 0x08 || (p[-2] == 0x08 && p[-1] == '\\')))
            continue;
        const uint8_t *q = p + 4;
        if (*q++ != 0x12)               /* PackageOp */
            continue;
        q += 1 + (*q >> 6);             /* its length: 1 to 4 bytes */
        q++;                            /* the number of elements */
        uint16_t v[2];
        for (int i = 0; i < 2; i++) {
            if (*q == 0x0A) {           /* BytePrefix */
                v[i] = q[1];
                q += 2;
            } else if (*q == 0x0B) {    /* WordPrefix */
                v[i] = (uint16_t)(q[1] | q[2] << 8);
                q += 3;
            } else {                    /* ZeroOp, OneOp, or the value itself */
                v[i] = *q++;
            }
        }
        acpi.slp_typa = v[0] & 7;
        acpi.slp_typb = v[1] & 7;
        acpi.s5 = 1;
        return;
    }
}

/* an I/O port block: the 32-bit field, or the generic address (in I/O
   space) that replaces it */
static uint16_t io_block(const struct sdt *t, int off, int xoff)
{
    const uint8_t *f = (const uint8_t *)t;
    uint32_t v = *(const uint32_t *)(f + off);
    if (!v && t->length >= (uint32_t)xoff + 12 && f[xoff] == 1)
        v = (uint32_t)*(const uint64_t *)(f + xoff + 4);
    return (uint16_t)v;
}

static void read_fadt(const struct sdt *t)
{
    const uint8_t *f = (const uint8_t *)t;
    acpi.fadt = t;
    acpi.sci_irq = *(const uint16_t *)(f + 46);
    acpi.acpi_disable = f[53];
    acpi.pm1a_evt = io_block(t, 56, 148);
    acpi.pm1b_evt = io_block(t, 60, 160);
    acpi.pm1_evt_len = f[88];
    acpi.gpe0_blk = io_block(t, 80, 220);
    acpi.gpe0_len = f[92];
    acpi.gpe1_blk = io_block(t, 84, 232);
    acpi.gpe1_len = f[93];
    acpi.gpe1_base = f[94];
    acpi.fadt_flags = t->length >= 116 ? *(const uint32_t *)(f + 112) : 0;
    acpi.day_alrm = t->length >= 108 ? f[106] : 0;      /* the CMOS clock's alarm day and month registers */
    acpi.mon_alrm = t->length >= 108 ? f[107] : 0;
    uint64_t facs = *(const uint32_t *)(f + 36);
    if (t->length >= 140 && *(const uint64_t *)(f + 132))
        facs = *(const uint64_t *)(f + 132);
    if (facs && facs < DIRECT_MAP_SIZE && memcmp(P2V(facs), "FACS", 4) == 0)
        acpi.facs = P2V(facs);
    acpi.smi_cmd = (uint16_t)*(const uint32_t *)(f + 48);
    acpi.acpi_enable = f[52];
    acpi.pm1a_cnt = io_block(t, 64, 172);     /* (the 32-bit field, or X_PM1a_CNT_BLK) */
    acpi.pm1b_cnt = io_block(t, 68, 184);
    if (t->length >= 129 && (*(const uint32_t *)(f + 112) & (1u << 10))) {   /* RESET_REG_SUP */
        if (f[116] == 1) {
            acpi.reset_io = 1;
            acpi.reset_port = (uint16_t)*(const uint64_t *)(f + 120);
        } else if (f[116] == 0)
            acpi.reset_mem = *(const uint64_t *)(f + 120);
        else if (f[116] == 2) {         /* (its address: device 47:32, function 31:16, offset 15:0) */
            uint64_t a = *(const uint64_t *)(f + 120);
            acpi.reset_pci = 1;
            acpi.reset_dev = (uint8_t)((a >> 32) & 0x1F);
            acpi.reset_fn = (uint8_t)((a >> 16) & 7);
            acpi.reset_off = (uint8_t)a;
        }
        acpi.reset_value = f[128];
    }
    /* the sleep control register (ACPI 5: a generic address at 244) */
    if (t->length >= 256 && *(const uint64_t *)(f + 248) && f[244] <= 1) {
        acpi.sleep_io = f[244] == 1;
        acpi.sleep_ctl = *(const uint64_t *)(f + 248);
    }
    uint64_t dsdt = *(const uint32_t *)(f + 40);
    if (t->length >= 148 && *(const uint64_t *)(f + 140))
        dsdt = *(const uint64_t *)(f + 140);
    if (dsdt) {
        const struct sdt *d = acpi_table_at(dsdt);
        if (d && memcmp(d->sig, "DSDT", 4) == 0) {
            acpi.dsdt = d;
            find_s5(d);
        }
    }
}

static void reg8(int io, uint64_t addr, uint8_t v)
{
    if (io)
        outb((uint16_t)addr, v);
    else {
        volatile uint8_t *r = ioremap(addr, 1);
        if (r)
            *r = v;
    }
}

static void delay_us(uint64_t us)
{
    for (uint64_t until = clock_ns() + us * 1000; clock_ns() < until; )
        __asm__ volatile ("pause");
}

#define PM1_WAK_STS (1u << 15)
#define SLP_TYP_MASK (7u << 10)
#define SLP_EN      (1u << 13)

/* every GPE off and its status cleared: nothing wakes the machine or
   holds it up on its way down (each block: status bytes, then enables) */
static void gpes_off(uint16_t blk, uint8_t len)
{
    if (!blk || !len)
        return;
    for (int i = 0; i < len / 2; i++) {
        outb((uint16_t)(blk + len / 2 + i), 0);
        outb((uint16_t)(blk + i), 0xFF);
    }
}

/* S5 (ACPI 6.5 7.4.2 and 16.1.7): _PTS(5), interrupts off, the GPEs off,
   the wake status cleared; SLP_TYP written with the register's other bits
   kept, then SLP_EN in a second write. Returns if it did not turn off. */
void acpi_poweroff(void)
{
    uint8_t a, b;
    if (acpi_aml_sleep(5, &a, &b) == 0) {      /* _PTS(5); \_S5 as the namespace has it */
        acpi.slp_typa = a;
        acpi.slp_typb = b;
        acpi.s5 = 1;
    }
    __asm__ volatile ("cli");
    if (acpi.s5 && !acpi.pm1a_cnt && acpi.sleep_ctl) {      /* hardware-reduced: SLP_TYP, SLP_EN */
        reg8(acpi.sleep_io, acpi.sleep_ctl, (uint8_t)((acpi.slp_typa & 7) << 2 | 1u << 5));
        delay_us(1000000);
        return;
    }
    if (!acpi.s5 || !acpi.pm1a_cnt)
        return;
    if (!(inw(acpi.pm1a_cnt) & 1) && acpi.smi_cmd && acpi.acpi_enable) {
        outb(acpi.smi_cmd, acpi.acpi_enable);   /* into ACPI mode first (SCI_EN) */
        for (uint64_t until = clock_ns() + 3000000000ULL; !(inw(acpi.pm1a_cnt) & 1) && clock_ns() < until; )
            __asm__ volatile ("pause");
    }
    gpes_off(acpi.gpe0_blk, acpi.gpe0_len);
    gpes_off(acpi.gpe1_blk, acpi.gpe1_len);
    if (acpi.pm1a_evt)
        outw(acpi.pm1a_evt, PM1_WAK_STS);       /* (write 1 to clear) */
    if (acpi.pm1b_evt)
        outw(acpi.pm1b_evt, PM1_WAK_STS);
    uint16_t va = (uint16_t)((inw(acpi.pm1a_cnt) & ~(SLP_TYP_MASK | SLP_EN)) | (acpi.slp_typa & 7u) << 10);
    uint16_t vb = 0;
    if (acpi.pm1b_cnt)
        vb = (uint16_t)((inw(acpi.pm1b_cnt) & ~(SLP_TYP_MASK | SLP_EN)) | (acpi.slp_typb & 7u) << 10);
    outw(acpi.pm1a_cnt, va);
    if (acpi.pm1b_cnt)
        outw(acpi.pm1b_cnt, vb);
    outw(acpi.pm1a_cnt, (uint16_t)(va | SLP_EN));
    if (acpi.pm1b_cnt)
        outw(acpi.pm1b_cnt, (uint16_t)(vb | SLP_EN));
    delay_us(1000000);                  /* (the power goes, or it did not work) */
}

/* S3 (ACPI 6.5 7.4.2, 16.1.3), after _PTS(3) (acpi_aml_sleep): the
   firmware's waking vector (FACS + 12: real mode, vec>>4:vec&15; the
   64-bit one at +24 cleared, so it is that one), every GPE off (the power
   button, a fixed event, still wakes), the wake status cleared, the
   caches written back, SLP_TYP then SLP_EN. The CPU stops there; waking,
   the firmware starts it at vec. Returns -1 if the machine did not sleep. */
int acpi_suspend_s3(uint32_t vec, uint8_t typa, uint8_t typb)
{
    if (!acpi.facs || !acpi.pm1a_cnt)
        return -1;
    volatile uint32_t *facs = acpi.facs;
    facs[3] = vec;
    if (facs[1] >= 32) {
        facs[6] = 0;
        facs[7] = 0;
    }
    gpes_off(acpi.gpe0_blk, acpi.gpe0_len);
    gpes_off(acpi.gpe1_blk, acpi.gpe1_len);
    if (acpi.pm1a_evt)
        outw(acpi.pm1a_evt, PM1_WAK_STS);
    if (acpi.pm1b_evt)
        outw(acpi.pm1b_evt, PM1_WAK_STS);
    uint16_t va = (uint16_t)((inw(acpi.pm1a_cnt) & ~(SLP_TYP_MASK | SLP_EN)) | (typa & 7u) << 10);
    uint16_t vb = 0;
    if (acpi.pm1b_cnt)
        vb = (uint16_t)((inw(acpi.pm1b_cnt) & ~(SLP_TYP_MASK | SLP_EN)) | (typb & 7u) << 10);
    __asm__ volatile ("wbinvd" : : : "memory");
    outw(acpi.pm1a_cnt, va);
    if (acpi.pm1b_cnt)
        outw(acpi.pm1b_cnt, vb);
    outw(acpi.pm1a_cnt, (uint16_t)(va | SLP_EN));
    if (acpi.pm1b_cnt)
        outw(acpi.pm1b_cnt, (uint16_t)(vb | SLP_EN));
    /* (asleep, or woken already: WAK_STS; else it did not go) */
    for (uint64_t until = clock_ns() + 1000000000ull; clock_ns() < until; )
        if (acpi.pm1a_evt && (inw(acpi.pm1a_evt) & PM1_WAK_STS))
            return 0;
    return -1;
}

/* the ways to restart, in the order tried, each 50 ms after the one
   before: the FADT's reset register, the keyboard controller's reset
   line, the chipset's reset control (port CF9: a cold reset), a triple
   fault. reboot=acpi|kbd|pci|triple (as Linux's) puts one first. */
static int reboot_first;

int acpi_reboot_param(const char *v)
{
    static const char *const names[] = { "acpi", "kbd", "pci", "triple" };
    for (int i = 0; i < 4; i++)
        if (strcmp(v, names[i]) == 0) {
            reboot_first = i;
            return 0;
        }
    return -1;
}

static void by_reset_register(void)
{
    if (acpi.reset_io)
        outb(acpi.reset_port, acpi.reset_value);
    else if (acpi.reset_mem)
        reg8(0, acpi.reset_mem, acpi.reset_value);
    else if (acpi.reset_pci) {
        outl(0xCF8, 0x80000000u | (uint32_t)acpi.reset_dev << 11 | (uint32_t)acpi.reset_fn << 8 |
                        (acpi.reset_off & 0xFCu));
        outb((uint16_t)(0xCFC + (acpi.reset_off & 3)), acpi.reset_value);
    }
}

static void by_keyboard_controller(void)
{
    for (int k = 0; k < 10; k++) {
        for (int i = 0; i < 100000 && (inb(0x64) & 2); i++)
            __asm__ volatile ("pause");
        outb(0x64, 0xFE);               /* pulse the reset line */
        delay_us(50);
    }
}

static void by_cf9(void)
{
    uint8_t cf9 = inb(0xCF9) & (uint8_t)~0x0E;
    outb(0xCF9, (uint8_t)(cf9 | 0x02));         /* reset asked for */
    delay_us(50);
    outb(0xCF9, (uint8_t)(cf9 | 0x0E));         /* ... done, full (a cold reset) */
}

static void by_triple_fault(void)
{
    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) none = { 0, 0 };
    __asm__ volatile ("lidt %0" : : "m"(none) : "memory");
    *(volatile uint8_t *)0x8000000000000000ULL = 0;     /* (not canonical: a fault, no IDT: the CPU resets) */
}

void acpi_restart(void)
{
    static void (*const ways[])(void) = { by_reset_register, by_keyboard_controller, by_cf9, by_triple_fault };
    static const char *const said[] = { "the FADT's reset register", "the keyboard controller",
                                        "the chipset's reset control (CF9)", "a triple fault" };
    __asm__ volatile ("cli");
    for (int k = 0; k < 4; k++) {
        int i = (reboot_first + k) % 4;
        if (i == 0 && !acpi.reset_io && !acpi.reset_mem && !acpi.reset_pci)
            continue;
        kprintf("rainyday: restart: by %s\n", said[i]);
        ways[i]();
        delay_us(50000);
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
    const struct sdt *r = acpi_table_at(root);
    if (!r || r->length < sizeof *r || !sum_ok(r, r->length))
        return -1;                      /* (a length under the header's: the count would wrap, 0032) */
    uint32_t n = (r->length - sizeof *r) / (x ? 8 : 4);
    const uint8_t *entries = (const uint8_t *)r + sizeof *r;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t a = x ? *(const uint64_t *)(entries + 8 * i) : *(const uint32_t *)(entries + 4 * i);
        const struct sdt *t = acpi_table_at(a);
        if (!t)
            continue;
        if (acpi.ntables < ACPI_MAX_TABLES)
            acpi.tables[acpi.ntables++] = t;
        if (memcmp(t->sig, "APIC", 4) == 0 && sum_ok(t, t->length))
            read_madt(t);
        else if (memcmp(t->sig, "FACP", 4) == 0 && sum_ok(t, t->length))
            read_fadt(t);
        else if (memcmp(t->sig, "DMAR", 4) == 0 && sum_ok(t, t->length))
            acpi.dmar = t;              /* the IOMMUs (vtd.c reads it) */
    }
    return acpi.ncpu > 0 && acpi.lapic_phys ? 0 : -1;
}

const void *acpi_find_table(const char sig[4], int nth)
{
    if (memcmp(sig, "DSDT", 4) == 0)
        return nth == 0 ? acpi.dsdt : 0;
    for (int i = 0; i < acpi.ntables; i++) {
        const struct sdt *t = acpi.tables[i];
        if (memcmp(t->sig, sig, 4) == 0 && sum_ok(t, t->length) && nth-- == 0)
            return t;
    }
    return 0;
}

/* /sys/firmware/acpi/tables (acpidump reads them there): the DSDT, the
   FACS, then each table the RSDT names, by signature; several of one (the
   SSDTs) numbered from 1, as Linux's; 1: nothing at i (go on) */
int arch_acpi_table(int i, char name[8], const void **p, uint32_t *len)
{
    const struct sdt *t;
    if (i == 0 || i == 1) {
        t = i == 0 ? acpi.dsdt : acpi.facs;
        if (!t)
            return 1;                   /* (none: nothing at i) */
        memcpy(name, t->sig, 4);
        name[4] = 0;
        *p = t;
        *len = t->length;
        return 0;
    }
    int k = i - 2;
    if (k >= acpi.ntables)
        return -1;
    t = acpi.tables[k];
    int nth = 0, all = 0;
    for (int j = 0; j < acpi.ntables; j++)
        if (memcmp(((const struct sdt *)acpi.tables[j])->sig, t->sig, 4) == 0) {
            all++;
            nth += j <= k;
        }
    memcpy(name, t->sig, 4);
    name[4] = 0;
    if (all > 1)
        ksnprintf(name + 4, 4, "%d", nth);
    *p = t;
    *len = t->length;
    return 0;
}

/* SMBIOS: the entry point (UEFI's configuration table's, else found in the BIOS's F segment: "_SM3_", then
   "_SM_" with its checksum) and the structure table it names (in the direct map); Linux's
   /sys/firmware/dmi/tables. 0: found; -1: none */
int arch_smbios(const void **ep, uint32_t *eplen, const void **table, uint32_t *tlen)
{
    static uint8_t e[32];
    static uint32_t elen;
    static int looked;
    if (!looked) {
        looked = 1;
        if (efi_info.smbios_len) {
            memcpy(e, efi_info.smbios, (size_t)efi_info.smbios_len);
            elen = (uint32_t)efi_info.smbios_len;
        }
        for (int pass = 0; !elen && pass < 2; pass++)
            for (uint64_t a = 0xF0000; a + 32 <= 0x100000; a += 16) {
                const uint8_t *p = P2V(a);
                uint32_t l = pass ? p[5] : p[6];
                if (memcmp(p, pass ? "_SM_" : "_SM3_", pass ? 4 : 5) != 0 || l < (pass ? 31u : 24u) || l > 32 ||
                    !sum_ok(p, l))
                    continue;
                memcpy(e, p, l);
                elen = l;
                break;
            }
    }
    if (!elen)
        return -1;
    uint64_t at, len;
    if (e[0] == '_' && e[3] == '3') {   /* (_SM3_: the table's maximum size, its 64-bit address) */
        len = *(const uint32_t *)(e + 12);
        at = *(const uint64_t *)(e + 16);
    } else {
        len = *(const uint16_t *)(e + 22);
        at = *(const uint32_t *)(e + 24);
    }
    if (!at || !len || at + len > DIRECT_MAP_SIZE)
        return -1;
    *ep = e, *eplen = elen;
    *table = P2V(at), *tlen = (uint32_t)len;
    return 0;
}
