/* Rainyday aarch64: UEFI firmware that describes the machine by ACPI alone
   (servers, most clouds): what the kernel wants to know, out of the static
   tables and written as the device tree it reads everywhere else. Runs in
   the EFI stub (arch/common/efi_stub.c: where it lies, no variables, no
   tables with addresses in them).
     MADT  the CPUs, the interrupt controller, its message frames or ITS
     GTDT  the timer's interrupts        FADT  PSCI, and how it is called
     SPCR  the serial console            MCFG  PCI's configuration space
   What only the DSDT's code tells comes later, from acpi_aml.c (the root
   pointer is passed on, "rainyday,rsdp"): virtio devices not on PCI, PCI's
   interrupt lines and I/O ports. PCI's windows are not looked for: the
   addresses the firmware gave out stay ("linux,pci-probe-only"). Nor is the IORT read: an ITS is taken to know a
   function by its bus, device and function number, as most do. */
#include <stdint.h>
#include "../common/efi_tree.h"

/* a system interrupt's number as the controller's three cells */
static void line(uint32_t *c, uint32_t gsi, int edge)
{
    c[0] = gsi < 32;                    /* a CPU's own, or shared */
    c[1] = gsi - (gsi < 32 ? 16 : 32);
    c[2] = edge ? 1 : 4;
}

enum { GICC = 11, GICD, MSI_FRAME, GICR, ITS };
static void cpus(struct tree *t, const uint8_t *madt)
{
    node(t, "cpus");
    cell(t, "#address-cells", 2);
    cell(t, "#size-cells", 0);
    for (const uint8_t *e = 0; (e = entry(madt, e, GICC)); ) {
        if (e[1] < 76 || !(U32(e, 12) & 1))     /* (not enabled) */
            continue;
        uint32_t id[2] = { U32(e, 72), U32(e, 68) };
        node(t, "cpu");
        text(t, "device_type", "cpu");
        text(t, "enable-method", "psci");
        cells(t, "reg", id, 2);
        end(t);
    }
    end(t);
}

/* 0, or -1: not one this kernel drives */
static int gic(struct tree *t, const uint8_t *madt)
{
    const uint8_t *d = entry(madt, 0, GICD), *c = entry(madt, 0, GICC), *r = entry(madt, 0, GICR), *e;
    if (!d || !c)
        return -1;
    uint64_t v[4] = { U64(d, 8), 0x10000, 0, 0 };
    int v3 = r || d[20] >= 3;
    if (v3 && r) {
        v[2] = U64(r, 4);
        v[3] = U32(r, 12);
    } else if (v3) {                    /* (each CPU names its own: from the first to the last) */
        uint64_t lo = ~0ULL, hi = 0;
        for (e = 0; (e = entry(madt, e, GICC)); ) {
            uint64_t a = e[1] >= 68 && (U32(e, 12) & 1) ? U64(e, 60) : 0;
            if (a && a < lo)
                lo = a;
            if (a > hi)
                hi = a;
        }
        if (!hi)
            return -1;
        v[2] = lo;
        v[3] = hi - lo + 0x20000;
    } else {
        v[1] = 0x1000;
        v[2] = U64(c, 32);
        v[3] = 0x2000;
        if (!v[2])
            return -1;
    }
    node(t, "interrupt-controller");
    text(t, "compatible", v3 ? "arm,gic-v3" : "arm,gic-400");
    cell(t, "phandle", 1);
    cell(t, "#interrupt-cells", 3);
    cell(t, "#address-cells", 0);
    bytes(t, "interrupt-controller", "", 0);
    reg(t, v, 2);
    end(t);
    if ((e = entry(madt, 0, ITS))) {
        uint64_t its[2] = { U64(e, 8), 0x20000 };
        node(t, "its");
        text(t, "compatible", "arm,gic-v3-its");
        reg(t, its, 1);
        end(t);
    }
    if ((e = entry(madt, 0, MSI_FRAME))) {
        uint64_t f[2] = { U64(e, 8), 0x1000 };
        node(t, "v2m");
        text(t, "compatible", "arm,gic-v2m-frame");
        reg(t, f, 1);
        end(t);
    }
    return 0;
}

const uint32_t *efi_acpi_tree(struct system_table *st)
{
    const uint8_t *rsdp, *xsdt = find_xsdt(st, &rsdp);
    if (!xsdt)
        return 0;
    const uint8_t *madt = table(xsdt, SIG('A', 'P', 'I', 'C')), *fadt = table(xsdt, SIG('F', 'A', 'C', 'P')),
                  *gtdt = table(xsdt, SIG('G', 'T', 'D', 'T')), *spcr = table(xsdt, SIG('S', 'P', 'C', 'R')),
                  *mcfg = table(xsdt, SIG('M', 'C', 'F', 'G'));
    uint32_t psci = fadt && U32(fadt, 4) >= 131 ? U16(fadt, 129) : 0;   /* the boot flags: PSCI is there, by HVC */
    if (!madt || !gtdt || !(psci & 1)) {
        efi_say(st, "rainyday: ACPI without a MADT, a GTDT or PSCI: not a machine this knows\n");
        return 0;
    }

    struct tree t;
    if (tree_begin(&t, st, madt, rsdp, spcr != 0) < 0)
        return 0;

    cpus(&t, madt);
    if (gic(&t, madt) < 0) {
        efi_say(st, "rainyday: ACPI: no interrupt controller this knows\n");
        return 0;
    }

    node(&t, "psci");
    text(&t, "compatible", "arm,psci-1.0");
    text(&t, "method", psci & 2 ? "hvc" : "smc");
    end(&t);

    uint32_t c[12];                     /* secure, not secure, virtual, the hypervisor's */
    for (int i = 0; i < 4; i++)
        line(c + 3 * i, U32(gtdt, 48 + 8 * i), U32(gtdt, 52 + 8 * i) & 1);
    node(&t, "timer");
    text(&t, "compatible", "arm,armv8-timer");
    cells(&t, "interrupts", c, 12);
    end(&t);

    if (spcr && spcr[40] == 0) {        /* (in memory) */
        int kind = spcr[36], pl011 = kind == 3 || kind == 0xD || kind == 0xE;
        uint64_t at[2] = { U64(spcr, 44), 0x1000 };
        node(&t, "serial");
        text(&t, "compatible", pl011 ? "arm,pl011" : "ns16550a");
        reg(&t, at, 1);
        if (!pl011 && spcr[41] == 32) { /* (registers 32 bits apart, and as wide as the access said) */
            cell(&t, "reg-shift", 2);
            cell(&t, "reg-io-width", spcr[43] == 1 ? 1 : 4);
        }
        if (U32(spcr, 54)) {
            line(c, U32(spcr, 54), 0);
            cells(&t, "interrupts", c, 3);
        }
        end(&t);
    }

    pci_host_node(&t, mcfg);
    return tree_end(&t);
}
