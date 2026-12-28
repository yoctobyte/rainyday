/* Rainyday riscv64: the Advanced Interrupt Architecture (RISC-V's, version
   1.0), what newer machines have in the PLIC's place: an APLIC takes the
   lines, and gives them to a CPU itself (its "direct" mode), or sends each as
   a message to an IMSIC, a page of its own per CPU where a device can write a
   number too: message interrupts. plic.c has the handlers and asks here.
   Everything goes to the boot CPU. A CPU reaches its own IMSIC's enables only,
   so all of its numbers are on from the start, and what is masked is the
   line, at the APLIC; a message without a handler is dropped. */
#include <stdint.h>
#include "asm/io.h"
#include "asm/smp.h"
#include "../../mm.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "riscv.h"

/* the APLIC's registers; a source's from 1 on */
#define DOMAINCFG       0x0000
#define  DOMAIN_IE      (1u << 8)
#define  DOMAIN_MSI     (1u << 2)
#define SOURCECFG(i)    (4 * (uint32_t)(i))
#define SETIE           0x1E00
#define CLRIE           0x1F00
#define SETIENUM        0x1EDC
#define CLRIENUM        0x1FDC
#define SETIPNUM_LE     0x2000
#define TARGET(i)       (0x3000 + 4 * (uint32_t)(i))
#define IDC(hart)       (0x4000 + 32 * (uint32_t)(hart))        /* direct mode, a CPU's: */
#define  IDELIVERY      0x00
#define  ITHRESHOLD     0x08
#define  CLAIMI         0x1C

/* the IMSIC's, behind two CSRs (numbers: an assembler may not know them) */
#define SISELECT 0x150
#define SIREG    0x151
#define STOPEI   0x15C
#define EIDELIVERY  0x70
#define EITHRESHOLD 0x72
#define EIE0        0xC0

#define str1(x) #x
#define str(x) str1(x)

static volatile uint8_t *aplic;
static int nsource, boot_index;         /* the boot CPU, as the APLIC (direct) or the IMSICs count them */
static int nid;                         /* the IMSIC's numbers, 1 to nid; 0: no IMSIC */
static uint64_t page;                   /* where a message to the boot CPU is written */
static uint16_t irq_of[AIA_MSI_MAX];    /* an IMSIC number's interrupt; 0: free */
static uint16_t id_of[AIA_MSI];         /* a source's IMSIC number; 0: none yet */
static uint8_t mode[AIA_MSI];           /* a source's kind, as sourcecfg has it */

static void ireg(reg_t reg, reg_t v)
{
    __asm__ volatile ("csrw " str(SISELECT) ", %0\n\tcsrw " str(SIREG) ", %1" : : "r"(reg), "r"(v));
}

static int id_new(int irq)              /* irq 0: a message's, its interrupt AIA_MSI + the number */
{
    for (int i = 1; i <= nid; i++)
        if (!irq_of[i]) {
            irq_of[i] = (uint16_t)(irq ? irq : AIA_MSI + i);
            return i;
        }
    return 0;
}

/* this CPU's IMSIC: all of its numbers on */
static void imsic_on(void)
{
    const int w = __riscv_xlen;
    for (int i = 0; i <= nid; i += w)   /* (64 a register, the even ones; riscv32: 32, all) */
        ireg(EIE0 + (reg_t)i / 32, i + w - 1 <= nid ? ~0UL : (1UL << (nid - i + 1)) - 1);
    ireg(EITHRESHOLD, 0);
    ireg(EIDELIVERY, 1);
}

/* the IMSICs of the supervisor's level, and the boot CPU's page there */
static int imsic_init(void)
{
    int node = -1;
    while ((node = fdt_find(node < 0 ? 0 : node, "riscv,imsics")) >= 0)
        if ((boot_index = riscv_context(node)) >= 0)
            break;
    if (node < 0)
        return -1;
    uint64_t at = (uint64_t)boot_index << (12 + fdt_u32(node, "riscv,guest-index-bits", 0)), a, n;
    for (int i = 0; ; i++) {
        if (fdt_reg(node, i, &a, &n) < 0)
            return -1;
        if (at < n)
            break;
        at -= n;
    }
    page = a + at;
    nid = (int)fdt_u32(node, "riscv,num-ids", 0);
    if (nid >= AIA_MSI_MAX)
        nid = AIA_MSI_MAX - 1;
    imsic_on();
    return node;
}

static void aplic_off(void)
{
    writel(0, aplic + DOMAINCFG);
    for (int i = 0; i <= nsource; i += 32)
        writel(~0u, aplic + CLRIE + i / 8);
    for (int i = 1; i <= nsource; i++)
        writel(0, aplic + SOURCECFG(i));
}

static void aplic_on(void)
{
    if (!nid) {
        writel(0, aplic + IDC(boot_index) + ITHRESHOLD);
        writel(1, aplic + IDC(boot_index) + IDELIVERY);
    }
    writel(DOMAIN_IE | (nid ? DOMAIN_MSI : 0), aplic + DOMAINCFG);
}

/* hibernation: which lines are on; the rest is known here */
static uint32_t kept[AIA_MSI / 32];

void aia_suspend(void)
{
    for (int i = 0; i <= nsource; i += 32)
        kept[i / 32] = readl(aplic + SETIE + i / 8);
    if (!nid)
        writel(0, aplic + IDC(boot_index) + IDELIVERY);
    aplic_off();
    if (nid)
        ireg(EIDELIVERY, 0);
}

void aia_wake(const int *irq, int n)
{
    if (nid)
        imsic_on();
    aplic_on();
    for (int i = 0; i < n; i++)
        if (irq[i] > 0 && irq[i] <= nsource) {
            aia_unmask(irq[i]);
            aia_done(irq[i]);           /* (its line up already: sent) */
        }
}

void aia_resume(void)
{
    aplic_off();
    if (nid)
        imsic_on();
    aplic_on();
    for (int i = 1; i <= nsource; i++)
        if (kept[i / 32] >> (i % 32) & 1) {
            aia_unmask(i);
            aia_done(i);                /* (its line up already: sent) */
        }
}

int aia_init(int *lines)
{
    uint64_t a, n;
    int imsic = imsic_init(), node = -1;
    while ((node = fdt_find(node < 0 ? 0 : node, "riscv,aplic")) >= 0) {
        if (imsic >= 0 && fdt_phandle(fdt_u32(node, "msi-parent", 0)) == imsic)
            break;
        if (imsic < 0 && (boot_index = riscv_context(node)) >= 0)
            break;
    }
    if (node < 0 || fdt_reg(node, 0, &a, &n) < 0 || !(aplic = ioremap(a, n)))
        return -1;
    nsource = (int)fdt_u32(node, "riscv,num-sources", 0);
    if (nsource >= AIA_MSI)
        nsource = AIA_MSI - 1;
    aplic_off();
    aplic_on();
    *lines = nsource + 1;
    kprintf("rainyday: APLIC, %d interrupts; ", nsource);
    if (nid)
        kprintf("IMSIC, %d messages\n", nid);
    else
        kprintf("no IMSIC\n");
    return 0;
}

int aia_spec(const uint32_t *c, int n, int *level)      /* { its number, 1 rising, 2 falling, 4 high, 8 low } */
{
    if (n < 1 || c[0] < 1 || (int)c[0] > nsource)
        return -1;
    uint32_t kind = n > 1 ? c[1] & 15 : 4;
    *level = kind >= 4 || !kind;
    mode[c[0]] = kind == 1 ? 4 : kind == 2 ? 5 : kind == 8 ? 7 : 6;
    return (int)c[0];
}

void aia_unmask(int irq)
{
    if (irq > nsource)
        return;                         /* (a message's) */
    uint32_t to = 1;                    /* (direct: the priority, one for all) */
    if (nid) {
        if (!id_of[irq] && !(id_of[irq] = (uint16_t)id_new(irq))) {
            kprintf("rainyday: interrupt %d: no number left in the IMSIC\n", irq);
            return;
        }
        to = id_of[irq];
    }
    if (!mode[irq])
        mode[irq] = 6;
    writel(mode[irq], aplic + SOURCECFG(irq));
    writel((uint32_t)boot_index << 18 | to, aplic + TARGET(irq));
    writel((uint32_t)irq, aplic + SETIENUM);
}

void aia_edge(int irq)
{
    if (irq > 0 && irq <= nsource)
        mode[irq] = 4;
}

void aia_mask(int irq)
{
    if (irq <= nsource)
        writel((uint32_t)irq, aplic + CLRIENUM);
}

/* the next one pending on the boot CPU, taken; 0: none, -1: one of no interrupt */
int aia_take(void)
{
    if (!nid)
        return (int)(readl(aplic + IDC(boot_index) + CLAIMI) >> 16);
    reg_t v;
    __asm__ volatile ("csrrw %0, " str(STOPEI) ", x0" : "=r"(v));
    uint32_t id = (uint32_t)(v >> 16) & 0x7FF;
    return !id ? 0 : irq_of[id] ? irq_of[id] : -1;
}

/* its handlers have run: a line still up is sent again (the APLIC sends a
   level once, when it comes) */
void aia_done(int irq)
{
    if (nid && irq > 0 && irq <= nsource && mode[irq] >= 6)
        writel((uint32_t)irq, aplic + SETIPNUM_LE);
}

int aia_msi_new(void)
{
    int id = nid ? id_new(0) : 0;
    return id ? AIA_MSI + id : -1;
}

void aia_msi_free(int irq)
{
    if (irq > AIA_MSI && irq <= AIA_MSI + nid)
        irq_of[irq - AIA_MSI] = 0;
}

uint64_t aia_doorbell(void) { return nid ? page : 0; }

int aia_message(int irq, uint64_t *address, uint32_t *data)
{
    if (irq <= AIA_MSI || irq > AIA_MSI + nid)
        return -1;
    *address = page;
    *data = (uint32_t)(irq - AIA_MSI);
    return 0;
}
