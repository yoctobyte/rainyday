/* Rainyday riscv64: UEFI firmware that describes the machine by ACPI alone:
   what the kernel wants to know, out of the static tables and written as the
   device tree it reads everywhere else. Runs in the EFI stub
   (arch/common/efi_stub.c: where it lies, no variables, no tables with
   addresses in them). The numbers: ACPI 6.6, 5.2.12.24 on, 5.2.37.
     MADT  the harts, the PLIC, or the APLIC and the IMSICs
     RHCT  the harts' extensions, the clock's frequency
     SPCR  the serial console            MCFG  PCI's configuration space
     RIMT  the IOMMUs, and which of PCI's functions go through them (segment 0)
   Off and reset are the SBI's. The rest (virtio not on PCI, PCI's lines and
   ports) is arch/common/acpi_aml.c's, by the DSDT. One interrupt controller
   (the one whose lines ACPI counts from 0), the harts taken as alike. */
#include <stdint.h>
#include "../common/efi_tree.h"

enum { RINTC = 0x18, IMSIC, APLIC, PLIC };
#define INTC(k) (16 + (uint32_t)(k))    /* the phandle of the k-th hart's own controller */
#define MAIN 1                          /* the lines' */
#define MSGS 2                          /* the IMSICs' */
#define IOMMU(k) (0x10000 + (uint32_t)(k))
#define EXTERNAL 9                      /* the supervisor's external interrupt */

/* a property whose words are written to t->p; then its length */
static uint32_t *begin_cells(struct tree *t, const char *name)
{
    uint32_t *head = t->p;
    t->p[0] = be(3);
    t->p[2] = be(name_of(t, name));
    t->p += 3;
    return head;
}

static void end_cells(struct tree *t, uint32_t *head)
{
    head[1] = be((uint32_t)(t->p - head - 3) * 4);
}

static int usable(const uint8_t *e) { return e[1] >= 36 && (U32(e, 4) & 1); }

/* the RHCT's first node of a type; 0: none */
static const uint8_t *caps(const uint8_t *rhct, uint32_t type)
{
    const uint8_t *stop = rhct + U32(rhct, 4);
    for (const uint8_t *n = rhct + U32(rhct, 52); n + 8 <= stop && U16(n, 2) >= 8; n += U16(n, 2))
        if (U16(n, 0) == type)
            return n;
    return 0;
}

static void cpus(struct tree *t, const uint8_t *madt, const uint8_t *rhct)
{
    const uint8_t *isa = caps(rhct, 0), *cmo = caps(rhct, 1);
    node(t, "cpus");
    cell(t, "#address-cells", 2);
    cell(t, "#size-cells", 0);
    cell(t, "timebase-frequency", U32(rhct, 40));
    uint32_t k = 0;
    for (const uint8_t *e = 0; (e = entry(madt, e, RINTC)); k++) {
        if (!usable(e))
            continue;
        uint32_t id[2] = { U32(e, 12), U32(e, 8) };
        node(t, "cpu");
        text(t, "device_type", "cpu");
        text(t, "compatible", "riscv");
        text(t, "mmu-type", "riscv,sv39");
        cells(t, "reg", id, 2);
        if (isa)
            text(t, "riscv,isa", (const char *)isa + 8);
        if (cmo && U16(cmo, 2) >= 10 && cmo[9] && cmo[9] < 13)
            cell(t, "riscv,cboz-block-size", 1u << cmo[9]);
        node(t, "interrupt-controller");
        text(t, "compatible", "riscv,cpu-intc");
        cell(t, "phandle", INTC(k));
        cell(t, "#interrupt-cells", 1);
        bytes(t, "interrupt-controller", "", 0);
        end(t);
        end(t);
    }
    end(t);
}

/* "interrupts-extended": which hart each context of the PLIC, or each of the
   APLIC's delivery controls, is for (the RINTC names its own) */
static void contexts(struct tree *t, const uint8_t *madt)
{
    uint32_t most = 0;
    const uint8_t *e;
    for (e = 0; (e = entry(madt, e, RINTC)); )
        if (usable(e) && (U32(e, 20) & 0xFFFF) > most)
            most = U32(e, 20) & 0xFFFF;
    uint32_t *head = begin_cells(t, "interrupts-extended");
    for (uint32_t c = 0; c <= most && c < 4096; c++) {
        uint32_t k = 0;
        for (e = 0; (e = entry(madt, e, RINTC)) && !(usable(e) && U32(e, 20) >> 24 == 0 && (U32(e, 20) & 0xFFFF) == c); )
            k++;
        *t->p++ = be(e ? INTC(k) : 0);  /* (another mode's: nobody's here) */
        *t->p++ = be(e ? EXTERNAL : 0xFFFFFFFFu);
    }
    end_cells(t, head);
}

/* 0, or -1: not one this kernel drives */
static int controllers(struct tree *t, const uint8_t *madt)
{
    const uint8_t *imsic = entry(madt, 0, IMSIC), *aplic = entry(madt, 0, APLIC), *plic = entry(madt, 0, PLIC), *e;
    uint64_t r[2];
    if (aplic) {
        while (aplic && U32(aplic, 20) != 0)
            aplic = entry(madt, aplic, APLIC);
        if (!aplic)
            return -1;
        r[0] = U64(aplic, 24);
        r[1] = U32(aplic, 32);
    } else {
        while (plic && U32(plic, 32) != 0)
            plic = entry(madt, plic, PLIC);
        if (!plic)
            return -1;
        r[0] = U64(plic, 24);
        r[1] = U32(plic, 20);
    }
    node(t, "interrupt-controller");
    text(t, "compatible", aplic ? "riscv,aplic" : "riscv,plic0");
    cell(t, "phandle", MAIN);
    cell(t, "#interrupt-cells", aplic ? 2 : 1);
    cell(t, "#address-cells", 0);
    bytes(t, "interrupt-controller", "", 0);
    reg(t, r, 1);
    if (aplic)
        cell(t, "riscv,num-sources", U16(aplic, 18));
    else
        cell(t, "riscv,ndev", U16(plic, 12));
    if (aplic && imsic)
        cell(t, "msi-parent", MSGS);
    else
        contexts(t, madt);
    end(t);
    if (!aplic || !imsic)
        return 0;

    node(t, "imsics");
    text(t, "compatible", "riscv,imsics");
    cell(t, "phandle", MSGS);
    cell(t, "riscv,num-ids", U16(imsic, 8));
    cell(t, "riscv,guest-index-bits", imsic[12]);
    uint32_t *head = begin_cells(t, "reg"), k = 0;      /* (a piece for each hart, in the MADT's order) */
    for (e = 0; (e = entry(madt, e, RINTC)); )
        if (usable(e)) {
            uint64_t at = U64(e, 24), size = PG << imsic[12];
            *t->p++ = be((uint32_t)(at >> 32));
            *t->p++ = be((uint32_t)at);
            *t->p++ = be((uint32_t)(size >> 32));
            *t->p++ = be((uint32_t)size);
        }
    end_cells(t, head);
    head = begin_cells(t, "interrupts-extended");
    for (e = 0; (e = entry(madt, e, RINTC)); k++)
        if (usable(e)) {
            *t->p++ = be(INTC(k));
            *t->p++ = be(EXTERNAL);
        }
    end_cells(t, head);
    end(t);
    return 0;
}

/* the RIMT's IOMMUs as nodes, and the functions behind them: the
   iommu-map's cells into map; how many */
#define NIOMMU 4
#define NMAPS 8
static int rimt_read(struct tree *t, const uint8_t *rimt, int aplic, uint32_t *map)
{
    uint32_t at[NIOMMU], len = U32(rimt, 4), n = 0;
    int cells_n = 0;
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t o = U32(rimt, 40), i = U32(rimt, 36); i-- && o < len && len - o >= 20; o += U16(rimt, o + 2)) {
            const uint8_t *e = rimt + o;
            uint32_t size = U16(e, 2);
            if (size < 20 || size > len - o)
                break;
            if (!pass && e[0] == 0 && size >= 40 && n < NIOMMU) {
                int pci = U32(e, 24) & 1;
                if (pci && U16(e, 32))
                    continue;
                node(t, "iommu");
                text(t, "compatible", pci ? "riscv,pci-iommu" : "riscv,iommu");
                cell(t, "phandle", IOMMU(n));
                if (pci) {              /* (where it is among PCI's functions) */
                    uint32_t r[5] = { (uint32_t)U16(e, 34) << 8 };
                    cells(t, "reg", r, 5);
                } else {
                    uint64_t r[2] = { U64(e, 16), PG };
                    uint32_t w = U16(e, 38);
                    reg(t, r, 1);
                    if (U16(e, 36) && w + 8 <= size) {  /* (its first line; none: by messages) */
                        uint32_t line[2] = { U32(e, w), U32(e, w + 4) & 1 ? 4 : 1 };
                        cells(t, "interrupts", line, aplic ? 2 : 1);
                    }
                }
                end(t);
                at[n++] = o;
            }
            if (!pass || e[0] != 1 || U16(e, 14))
                continue;
            uint32_t m = U16(e, 16), k = U16(e, 18);
            for (; k-- && m + 20 <= size && cells_n < NMAPS * 4; m += 20)
                for (uint32_t s = 0; s < n; s++)
                    if (U32(e, m + 12) == at[s]) {
                        map[cells_n++] = U32(e, m);
                        map[cells_n++] = IOMMU(s);
                        map[cells_n++] = U32(e, m + 8);
                        map[cells_n++] = U32(e, m + 4) + 1;     /* (the last one's distance, as Linux and QEMU have it) */
                    }
        }
    return cells_n;
}

const uint32_t *efi_acpi_tree(struct system_table *st)
{
    const uint8_t *rsdp, *xsdt = find_xsdt(st, &rsdp);
    if (!xsdt)
        return 0;
    const uint8_t *madt = table(xsdt, SIG('A', 'P', 'I', 'C')), *rhct = table(xsdt, SIG('R', 'H', 'C', 'T')),
                  *spcr = table(xsdt, SIG('S', 'P', 'C', 'R')), *mcfg = table(xsdt, SIG('M', 'C', 'F', 'G')),
                  *rimt = table(xsdt, SIG('R', 'I', 'M', 'T'));
    if (!madt || !rhct) {
        efi_say(st, "rainyday: ACPI without a MADT or an RHCT: not a machine this knows\n");
        return 0;
    }
    struct tree t;
    if (tree_begin(&t, st, madt, rsdp, spcr != 0) < 0)
        return 0;
    cpus(&t, madt, rhct);
    if (controllers(&t, madt) < 0) {
        efi_say(st, "rainyday: ACPI: no interrupt controller this knows (a PLIC or an APLIC with lines from 0)\n");
        return 0;
    }
    if (spcr && spcr[40] == 0) {        /* (in memory) */
        uint32_t line[2] = { U32(spcr, 54), 4 };
        uint64_t r[2] = { U64(spcr, 44), 0x100 };
        node(&t, "serial");
        text(&t, "compatible", "ns16550a");
        reg(&t, r, 1);
        if (spcr[43] == 3) {            /* (accesses of 32 bits: registers so far apart, as Linux reads it) */
            cell(&t, "reg-shift", 2);
            cell(&t, "reg-io-width", 4);
        }
        if (line[0])
            cells(&t, "interrupts", line, entry(madt, 0, APLIC) ? 2 : 1);
        end(&t);
    }
    uint32_t map[NMAPS * 4];
    int n = rimt ? rimt_read(&t, rimt, entry(madt, 0, APLIC) != 0, map) : 0;
    pci_host_node(&t, mcfg, map, n);
    return tree_end(&t);
}
