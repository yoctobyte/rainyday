/* Rainyday s390x: interruptions: external ones, by code, and devices', by
   subchannel (a "line" here; css.c). There is no controller: the CPU says
   which. */
#include <stdint.h>
#include "asm/irq.h"
#include "asm/smp.h"
#include "../../kprintf.h"
#include "s390.h"

#define NIRQ 256
static struct { void (*fn)(void *); void *arg; } lines[NIRQ];
static uint32_t counts[NIRQ], ext_counts[4];
static const char *const ext_names[4] = { "CKC", "SCP", "IPI", "EXT" };         /* clock comparator, SCLP, another CPU, others */

void irq_count(int k) { ext_counts[k]++; }

void ext_interrupt(uint32_t code, uint32_t param)
{
    if (code == 0x2401) {
        irq_count(1);
        sclp_input(param);
    } else if (code == 0x1201 || code == 0x1202) {
        irq_count(2);
        smp_message(code);
    } else {
        irq_count(3);
    }
}

void io_interrupt(uint32_t sch, uint32_t param)
{
    (void)param;
    if (sch >= NIRQ)
        return;
    counts[sch]++;
    css_ack(sch);
    if (lines[sch].fn)
        lines[sch].fn(lines[sch].arg);
}

int irq_register_arg(int irq, void (*fn)(void *), void *arg)
{
    if (irq < 0 || irq >= NIRQ || lines[irq].fn)
        return -1;
    lines[irq].arg = arg;
    lines[irq].fn = fn;
    return 0;
}

void irq_unregister_arg(int irq, void (*fn)(void *), void *arg)
{
    if (irq >= 0 && irq < NIRQ && lines[irq].fn == fn && lines[irq].arg == arg)
        lines[irq].fn = 0;
}

static void plain(void *fn) { ((void (*)(void))fn)(); }
void irq_register(int irq, void (*fn)(void)) { (void)irq_register_arg(irq, plain, (void *)fn); }
int irq_register_gsi(uint32_t gsi, void (*fn)(void), int pci) { (void)pci; return irq_register_arg((int)gsi, plain, (void *)fn); }
void irq_unmask(int irq) { (void)irq; }
void irq_mask(int irq) { (void)irq; }
void irq_edge(int irq) { (void)irq; }
int msi_alloc(void (*fn)(void)) { (void)fn; return -1; }
int msi_alloc_arg(void (*fn)(void *), void *arg) { (void)fn; (void)arg; return -1; }
void msi_free(int vec) { (void)vec; }
int irq_register_pci(uint32_t gsi, void (*fn)(void), void (*fn_arg)(void *), void *arg) { (void)gsi; (void)fn; (void)fn_arg; (void)arg; return -1; }
void irq_unregister_pci(uint32_t gsi, void (*fn_arg)(void *), void *arg) { (void)gsi; (void)fn_arg; (void)arg; }

uint64_t irq_total(void)
{
    uint64_t t = 0;
    for (int i = 0; i < NIRQ; i++)
        t += counts[i];
    for (int i = 0; i < 4; i++)
        t += ext_counts[i];
    return t;
}

long arch_interrupts(char *buf, size_t n)
{
    long len = ksnprintf(buf, n, "           CPU0  \n");
    for (int i = 0; i < 4 && len < (long)n; i++)
        len += ksnprintf(buf + len, n - (size_t)len, "%s: %10u  external\n", ext_names[i], ext_counts[i]);
    for (int i = 0; i < NIRQ && len < (long)n; i++)
        if (counts[i])
            len += ksnprintf(buf + len, n - (size_t)len, "%3d: %10u  channel  device\n", i, counts[i]);
    return len;
}
