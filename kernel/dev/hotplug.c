/* Rainyday: PCI hotplug (ticket 0067). What a slot's coming and going
   does, whoever tells it (ACPI's slot Notify, acpi_aml.c; a PCIe port's
   own hotplug, here): the functions that came found and given BAR
   addresses (pci_slot_add), their sysfs directories and add uevents; one
   asked back let go first: a gated (vfio-pci) one handed back to the
   kernel, refused while a kernel driver or the gate's owner holds it.

   PCIe native hotplug (pciehp): a root or downstream port whose slot
   capability says Hot-Plug Capable tells its slot's events itself, in
   its slot status (presence detect changed, attention button pressed,
   data link layer state changed) and an interrupt (its MSI). The slot
   powered on when a card is there (the power controller, if it has one)
   and off when it is empty or let go: QEMU takes a device_del'd card away
   when the guest powers its slot off, as a real slot's latch does. The
   firmware's ACPI hotplug and this are never both on one port (QEMU
   shows the port's HPC only when its ACPI hotplug is off; _OSC is not
   asked: no BIOS here lends one to the other). */
#include <stdint.h>
#include "pci.h"
#include "vfio.h"
#include "../proc.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../fs.h"
#include "asm/clock.h"
#include "asm/pci.h"

/* -1: refused (a holder); else how many functions were let go */
int pci_hot_remove(int bus, int dev, int forced)
{
    int at[8];
    int k = pci_slot_funcs(bus, dev, at, 8);
    for (int i = 0; i < k; i++) {      /* a bridge: what is behind it first, the deepest first */
        struct pci_dev d;
        pci_nth(at[i], &d);
        int sec = pci_secondary(&d);
        for (int s = 0; sec > 0 && s < 32; s++)
            if (pci_slot_funcs(sec, s, (int[8]){ 0 }, 8) && pci_hot_remove(sec, s, forced) < 0)
                return -1;
    }
    for (int i = 0; i < k; i++) {
        struct pci_dev d;
        pci_nth(at[i], &d);
        const char *drv = pci_driver(&d);
        if (drv && strcmp(drv, "vfio-pci") == 0 && vfio_unbind(&d) < 0)
            drv = "a gated device's owner";
        else if (drv && strcmp(drv, "vfio-pci") == 0)
            drv = 0;
        else if (drv && !forced && pci_release(&d) == 0)
            drv = 0;                    /* (a kernel driver that let it go: its interface gone) */
        else if (drv && forced)
            pci_release(&d);            /* (gone already: its driver told, as far as it can be) */
        if (drv && !forced) {
            kprintf("pci: %02x:%02x.%x not ejected: %s has it\n", d.bus, d.dev, d.fn, drv);
            return -1;
        }
    }
    for (int i = 0; i < k; i++) {
        struct pci_dev d;
        pci_nth(at[i], &d);
        if (!forced)
            pci_write32(&d, 0x04, pci_read32(&d, 0x04) & 0xFFF8u);   /* no decoding, no DMA */
        sysfs_pci_remove(at[i]);
        pci_gone(at[i]);
        kprintf("pci: %02x:%02x.%x (%04x:%04x) %s\n", d.bus, d.dev, d.fn, d.vendor, d.device,
                forced ? "went (surprise removal)" : "ejected");
    }
    return k;
}

/* the functions new in the slot; an empty slot: those known there went */
int pci_hot_add(int bus, int dev)
{
    int at[64];                         /* (a bridge: what is behind it too) */
    if ((pci_cfg_read32((uint8_t)bus, (uint8_t)dev, 0, 0) & 0xFFFF) == 0xFFFF) {
        pci_hot_remove(bus, dev, 1);
        return 0;
    }
    int k = pci_slot_add(bus, dev, at, 64);
    for (int i = 0; i < k; i++) {
        struct pci_dev d;
        pci_nth(at[i], &d);
        kprintf("pci: %02x:%02x.%x (%04x:%04x) came\n", d.bus, d.dev, d.fn, d.vendor, d.device);
        sysfs_pci_add(at[i]);
        pci_hot_probe(&d);              /* (a kernel driver may take it, as at boot) */
    }
    return k;
}

/* ---- pciehp ---- */
#define SLTCAP          0x14            /* (in the PCI Express capability) */
#define SLTCTL          0x18
#define SLTSTA          0x1A
#define LNKCAP          0x0C
#define LNKSTA          0x12
#define CAP_ABP         (1u << 0)       /* attention button */
#define CAP_PCP         (1u << 1)       /* power controller */
#define CAP_AIP         (1u << 3)
#define CAP_PIP         (1u << 4)
#define CAP_HPC         (1u << 6)
#define CAP_NCCS        (1u << 18)      /* no command completed */
#define CTL_ABPE        (1u << 0)
#define CTL_PDCE        (1u << 3)
#define CTL_CCIE        (1u << 4)
#define CTL_HPIE        (1u << 5)
#define CTL_AIC         (3u << 6)
#define CTL_PIC         (3u << 8)
#define CTL_PCC         (1u << 10)      /* power: off */
#define CTL_DLLSCE      (1u << 12)
#define IND_ON          1u
#define IND_OFF         3u
#define STA_ABP         (1u << 0)
#define STA_PDC         (1u << 3)
#define STA_CC          (1u << 4)
#define STA_PDS         (1u << 6)
#define STA_DLLSC       (1u << 8)
#define STA_EVENTS      (STA_ABP | 0x2u | 0x4u | STA_PDC | STA_CC | STA_DLLSC)
#define LNK_DLLLA       (1u << 13)
#define LNKCAP_DLLLARC  (1u << 20)

#define NPORT 16
static struct port { struct pci_dev d; uint8_t cap, sec; uint32_t sltcap; } ports[NPORT];
static int nports, defer_bit = -1;

static uint16_t rd16(struct port *p, int off)
{
    int o = p->cap + off;
    return (uint16_t)(pci_read32(&p->d, (uint8_t)(o & ~3)) >> (8 * (o & 2)));
}

static void wr16(struct port *p, int off, uint16_t v)
{
    int o = p->cap + off;
    uint32_t w = pci_read32(&p->d, (uint8_t)(o & ~3));
    /* (the other half written back as it was: slot control and status
       share a dword, and status's bits clear when written 1: kept 0) */
    if (o & 2)
        w = (w & 0xFFFFu) | (uint32_t)v << 16;
    else
        w = (w & (off == SLTCTL ? 0u : 0xFFFF0000u)) | v;
    pci_write32(&p->d, (uint8_t)(o & ~3), w);
}

static void spin_ms(int ms)
{
    uint64_t until = clock_ns() + (uint64_t)ms * 1000000;
    while (clock_ns() < until)
        __asm__ volatile ("pause");
}

/* a slot control command: its fields set, then (unless the port says it
   never reports one) its completion waited for, at most a second */
static void command(struct port *p, uint16_t mask, uint16_t val)
{
    uint16_t c = rd16(p, SLTCTL);
    wr16(p, SLTCTL, (uint16_t)((c & ~mask) | val));
    if (p->sltcap & CAP_NCCS)
        return;
    uint64_t until = clock_ns() + 1000000000ull;
    while (!(rd16(p, SLTSTA) & STA_CC) && clock_ns() < until)
        __asm__ volatile ("pause");
    wr16(p, SLTSTA, STA_CC);
}

static void indicator(struct port *p, uint32_t ind)
{
    if (p->sltcap & CAP_PIP)
        command(p, CTL_PIC, (uint16_t)(ind << 8));
}

static void power(struct port *p, int on)
{
    if (p->sltcap & CAP_PCP)
        command(p, CTL_PCC, on ? 0 : CTL_PCC);
    indicator(p, on ? IND_ON : IND_OFF);
}

/* its link up (if the port can say so; else the spec's second), then
   the 100 ms a card has before it must answer */
static void link_wait(struct port *p)
{
    uint32_t lnkcap = pci_read32(&p->d, (uint8_t)(p->cap + LNKCAP));
    if (lnkcap & LNKCAP_DLLLARC) {
        uint64_t until = clock_ns() + 1000000000ull;
        while (!(rd16(p, LNKSTA) & LNK_DLLLA) && clock_ns() < until)
            __asm__ volatile ("pause");
    } else
        spin_ms(1000);
    spin_ms(100);
}

static int powered(struct port *p) { return !(p->sltcap & CAP_PCP) || !(rd16(p, SLTCTL) & CTL_PCC); }

static void arrive(struct port *p)
{
    if (!powered(p)) {
        power(p, 1);
        link_wait(p);
    }
    if (!pci_hot_add(p->sec, 0) && !pci_slot_funcs(p->sec, 0, (int[8]){ 0 }, 8))
        kprintf("pci: %02x:%02x.%x: a card in its slot, nothing answers\n", p->d.bus, p->d.dev, p->d.fn);
}

static void port_event(struct port *p)
{
    uint16_t sta = rd16(p, SLTSTA);
    if (sta == 0xFFFF || !(sta & STA_EVENTS))
        return;
    wr16(p, SLTSTA, (uint16_t)(sta & STA_EVENTS));
    int present = (sta & STA_PDS) != 0;
    if (sta & STA_ABP) {                /* asked back (or for, with a card powered off) */
        if (present && powered(p)) {
            if (pci_hot_remove(p->sec, 0, 0) >= 0)
                power(p, 0);            /* (QEMU's device_del: the card goes now) */
        } else if (present)
            arrive(p);
        return;
    }
    if (sta & (STA_PDC | STA_DLLSC)) {
        if (present)
            arrive(p);
        else if (pci_slot_funcs(p->sec, 0, (int[8]){ 0 }, 8)) {
            pci_hot_remove(p->sec, 0, 1);       /* (pulled: surprise removal) */
            power(p, 0);
        }
    }
}

/* (until its status is quiet: an event that comes while one is handled,
   as powering a slot off makes one, is a message only once they are all
   cleared, the port's interrupt being up till then) */
static void pciehp_work(void)
{
    for (int i = 0; i < nports; i++)
        for (int n = 0; n < 8 && (rd16(&ports[i], SLTSTA) & STA_EVENTS & ~STA_CC) &&
                        rd16(&ports[i], SLTSTA) != 0xFFFF; n++)
            port_event(&ports[i]);
}

static void pciehp_irq(void)
{
    if (defer_bit >= 0)
        defer_raise(defer_bit);
}

/* the ports with a hotplug slot: their events on, their slots as found
   (a card there powered and found; an empty one off) */
void pciehp_init(void)
{
    struct pci_dev d;
    for (int n = 0; pci_nth(n, &d) == 0 && nports < NPORT; n++) {
        if (d.vendor == 0xFFFF || (pci_read32(&d, 0x0C) >> 16 & 0x7F) != 1)
            continue;                   /* (gone, or not a bridge) */
        int cap = pci_cap(&d, 0x10);
        if (!cap)
            continue;
        uint32_t pcie = pci_read32(&d, (uint8_t)cap) >> 16;
        int type = pcie >> 4 & 0xF;
        if ((type != 4 && type != 6) || !(pcie & (1u << 8)))
            continue;                   /* (a root or downstream port, its slot implemented) */
        uint32_t sltcap = pci_read32(&d, (uint8_t)(cap + SLTCAP));
        if (!(sltcap & CAP_HPC))
            continue;
        struct port *p = &ports[nports++];
        p->d = d;
        p->cap = (uint8_t)cap;
        p->sec = (uint8_t)(pci_read32(&d, 0x18) >> 8);
        p->sltcap = sltcap;
    }
    if (!nports)
        return;
    defer_bit = defer_register(pciehp_work);
    for (int i = 0; i < nports; i++) {
        struct port *p = &ports[i];
        command(p, CTL_HPIE | CTL_CCIE, 0);
        wr16(p, SLTSTA, STA_EVENTS);
        /* (a function answering behind it is there, whatever Presence
           Detect says: QEMU's port, its hotplug ACPI's, leaves it clear
           for a card there from the start; powering the slot off would
           take a disk its driver already has) */
        int present = (rd16(p, SLTSTA) & STA_PDS) != 0 ||
                      (pci_cfg_read32(p->sec, 0, 0, 0) & 0xFFFF) != 0xFFFF;
        if (!present)
            power(p, 0);
        else if (!powered(p))
            arrive(p);
        else if (!pci_slot_funcs(p->sec, 0, (int[8]){ 0 }, 8))
            pci_hot_add(p->sec, 0);
        /* its message: MSI-X (QEMU's pcie-root-port) or MSI; never its
           line, shared and level: the slot's event holds it up until the
           deferred work clears it, an interrupt without end till then */
        pci_write32(&p->d, 0x04, pci_read32(&p->d, 0x04) | 0x6u);   /* (memory: the MSI-X table; bus master: a message is a write) */
        if (!pci_msix(&p->d, pciehp_irq) && (!pci_cap(&p->d, 0x05) || pci_irq(&p->d, pciehp_irq) != 1)) {
            kprintf("pci: %02x:%02x.%x: hotplug slot with no message interrupt: left off\n", p->d.bus, p->d.dev,
                    p->d.fn);
            continue;
        }
        command(p, (uint16_t)(CTL_ABPE | CTL_PDCE | CTL_DLLSCE | CTL_HPIE),
                (uint16_t)(((p->sltcap & CAP_ABP) ? CTL_ABPE : 0) | CTL_PDCE | CTL_DLLSCE | CTL_HPIE));
        kprintf("pci: %02x:%02x.%x: hotplug slot (bus %02x), %s\n", p->d.bus, p->d.dev, p->d.fn, p->sec,
                present ? "a card in it" : "empty");
        pciehp_irq();                   /* (what came while it was being set up) */
    }
}
