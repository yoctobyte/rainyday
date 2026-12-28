/* Rainyday loongarch64: UEFI firmware that describes the machine by ACPI, as
   LoongArch's do: what the kernel wants to know, out of the static tables and
   written as the device tree it reads with QEMU's own loader. Runs in the EFI
   stub (arch/common/efi_stub.c: where it lies, no variables, no tables with
   addresses in them). The numbers: ACPI 6.5, 5.2.12.20 on.
     MADT  the cores, the messages' controller, the bridge's lines
     FADT  the registers that turn off and reset (hardware-reduced ACPI's;
           a machine with the older PM1 registers is not turned off yet)
     SPCR  the serial console            MCFG  PCI's configuration space
   The rest is arch/common/acpi_aml.c's, by the DSDT. */
#include <stdint.h>
#include "../common/efi_tree.h"

enum { CORE_PIC = 17, EIO_PIC = 20, MSI_PIC, BIO_PIC };

static void cpus(struct tree *t, const uint8_t *madt)
{
    node(t, "cpus");
    cell(t, "#address-cells", 1);
    cell(t, "#size-cells", 0);
    for (const uint8_t *e = 0; (e = entry(madt, e, CORE_PIC)); ) {
        if (e[1] < 15 || !(U32(e, 11) & 1))     /* (not enabled) */
            continue;
        node(t, "cpu");
        text(t, "device_type", "cpu");
        cell(t, "reg", U32(e, 7));
        end(t);
    }
    end(t);
}

/* a register the FADT names (a generic address at g), as the nodes setup.c looks for */
static void knob(struct tree *t, const char *name, const char *what, const uint8_t *g, uint32_t phandle, uint32_t value)
{
    uint64_t at = U64(g, 4), page[2] = { at & ~(PG - 1), PG };
    if (g[0] != 0 || !at)               /* (not in memory) */
        return;
    node(t, name);
    cell(t, "phandle", phandle);
    cell(t, "reg-io-width", 1);
    reg(t, page, 1);
    end(t);
    node(t, what);
    text(t, "compatible", what);
    cell(t, "regmap", phandle);
    cell(t, "offset", (uint32_t)(at & (PG - 1)));
    cell(t, "value", value);
    end(t);
}

const uint32_t *efi_acpi_tree(struct system_table *st)
{
    const uint8_t *rsdp, *xsdt = find_xsdt(st, &rsdp);
    if (!xsdt)
        return 0;
    const uint8_t *madt = table(xsdt, SIG('A', 'P', 'I', 'C')), *fadt = table(xsdt, SIG('F', 'A', 'C', 'P')),
                  *spcr = table(xsdt, SIG('S', 'P', 'C', 'R')), *mcfg = table(xsdt, SIG('M', 'C', 'F', 'G'));
    const uint8_t *eio = madt ? entry(madt, 0, EIO_PIC) : 0, *msi = madt ? entry(madt, 0, MSI_PIC) : 0,
                  *bio = madt ? entry(madt, 0, BIO_PIC) : 0;
    if (!eio || !bio || U16(bio, 15) != ACPI_GSI_BASE) {
        efi_say(st, "rainyday: ACPI without interrupt controllers this knows (EIOINTC, and a bridge's from line 64)\n");
        return 0;
    }
    struct tree t;
    if (tree_begin(&t, st, madt, rsdp, spcr != 0) < 0)
        return 0;

    cpus(&t, madt);

    node(&t, "eiointc");
    text(&t, "compatible", "loongson,ls2k2000-eiointc");
    end(&t);
    uint64_t r[2] = { U64(bio, 3), U16(bio, 11) };
    node(&t, "interrupt-controller");
    text(&t, "compatible", "loongson,pch-pic-1.0");
    cell(&t, "phandle", 1);
    cell(&t, "#interrupt-cells", 2);
    cell(&t, "loongson,pic-base-vec", 0);
    bytes(&t, "interrupt-controller", "", 0);
    reg(&t, r, 1);
    end(&t);
    if (msi) {
        r[0] = U64(msi, 3);
        r[1] = 8;
        node(&t, "msi");
        text(&t, "compatible", "loongson,pch-msi-1.0");
        cell(&t, "loongson,msi-base-vec", U32(msi, 11));
        cell(&t, "loongson,msi-num-vecs", U32(msi, 15));
        reg(&t, r, 1);
        end(&t);
    }

    if (fadt && U32(fadt, 4) >= 268 && (U32(fadt, 112) >> 20 & 1))      /* hardware-reduced */
        knob(&t, "sleep-control", "syscon-poweroff", fadt + 244, 2, 5 << 2 | 1 << 5);    /* (S5's type: by the DSDT, setup.c) */
    if (fadt && U32(fadt, 4) >= 129 && (U32(fadt, 112) >> 10 & 1))
        knob(&t, "reset-control", "syscon-reboot", fadt + 116, 3, fadt[128]);

    if (spcr && spcr[40] == 0) {        /* (in memory) */
        uint32_t line[2] = { U32(spcr, 54) - ACPI_GSI_BASE, 4 };
        r[0] = U64(spcr, 44);
        r[1] = 0x100;
        node(&t, "serial");
        text(&t, "compatible", "ns16550a");
        reg(&t, r, 1);
        if (spcr[43] == 3) {            /* (accesses of 32 bits: registers so far apart. The width beside it, 32
                                           with QEMU's plain bytes, is not looked at, as Linux does not) */
            cell(&t, "reg-shift", 2);
            cell(&t, "reg-io-width", 4);
        }
        if (U32(spcr, 54) >= ACPI_GSI_FIRST)
            cells(&t, "interrupts", line, 2);
        end(&t);
    }
    pci_host_node(&t, mcfg, 0, 0);
    return tree_end(&t);
}
