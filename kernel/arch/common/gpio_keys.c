/* Rainyday: keys on GPIO lines (the device tree's "gpio-keys"), those of a
   PL061 (Arm's PrimeCell GPIO): QEMU's virt has its power button there.
   They are an input device, and wake a machine suspended to RAM
   (hibernate.c). */
#include <stdint.h>
#include "asm/io.h"
#include "asm/irq.h"
#include "../../mm.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "../../dev/input.h"
#include "common.h"

/* a PL061's registers: a bit per line, of 8 */
#define DATA(bit) (4u << (bit))         /* (the address says which lines) */
#define DIR 0x400                       /* 1: an output */
#define IS  0x404                       /* 1: by level */
#define IBE 0x408                       /* 1: by both edges */
#define IE  0x410
#define MIS 0x418
#define IC  0x41C

#define NKEYS 16
#define BUS_HOST 0x19
#define KEY_POWER 116

static struct key {
    volatile uint8_t *r;                /* its chip */
    int node, irq;                      /* the chip's */
    uint8_t bit, low, wakes;            /* low: 0 is pressed */
    uint16_t code;
} keys[NKEYS];
static int nkeys;
static struct input_dev *dev;

static int pressed(const struct key *k)
{
    return (readl(k->r + DATA(k->bit)) != 0) != k->low;
}

/* (a level read, not edges counted: a press whose edge was missed ends all the same) */
static void came(void *arg)
{
    volatile uint8_t *r = ((struct key *)arg)->r;
    uint32_t which = readl(r + MIS);
    writel(which, r + IC);
    for (int i = 0; i < nkeys; i++)
        if (keys[i].r == r && which >> keys[i].bit & 1)
            input_event(dev, EV_KEY, keys[i].code, pressed(&keys[i]));
    input_sync(dev);
}

static void key_on(const struct key *k)
{
    uint32_t b = 1u << k->bit;
    writel(readl(k->r + DIR) & ~b, k->r + DIR);
    writel(readl(k->r + IS) & ~b, k->r + IS);
    writel(readl(k->r + IBE) | b, k->r + IBE);
    writel(b, k->r + IC);
    writel(readl(k->r + IE) | b, k->r + IE);
}

static void add(int node)
{
    int len, level;
    uint64_t a, n;
    const uint8_t *g = fdt_prop(node, "gpios", &len);
    uint32_t code = fdt_u32(node, "linux,code", 0);
    int chip = g && len >= 12 ? fdt_phandle((uint32_t)fdt_cells(g, 1)) : -1;
    uint32_t bit = chip < 0 ? 0 : (uint32_t)fdt_cells(g + 4, 1);
    if (nkeys == NKEYS || !code || code > 0x2FF || chip < 0 || bit > 7 || !fdt_is(chip, "arm,pl061"))
        return;
    struct key *k = &keys[nkeys];
    k->r = 0;
    for (int i = 0; i < nkeys; i++)
        if (keys[i].node == chip)
            k->r = keys[i].r, k->irq = keys[i].irq;
    if (!k->r) {
        k->irq = fdt_irq(chip, 0, &level);
        if (k->irq < 0 || fdt_reg(chip, 0, &a, &n) < 0 || !(k->r = ioremap(a, n)))
            return;
        writel(0, k->r + IE);
    }
    k->node = chip;
    k->bit = (uint8_t)bit;
    k->low = (uint8_t)(fdt_cells(g + 8, 1) & 1);
    k->code = (uint16_t)code;
    /* (a power button always: a machine asleep that its own button does not wake is of no use) */
    k->wakes = fdt_prop(node, "wakeup-source", &len) || fdt_prop(node, "gpio-key,wakeup", &len) || code == KEY_POWER;
    nkeys++;
}

void gpio_keys_init(void)
{
    for (int p = fdt_find(0, "gpio-keys"); p >= 0; p = fdt_find(p, "gpio-keys"))
        for (int n = fdt_next(p); n >= 0; n = fdt_next(n))
            if (fdt_parent(n) == p)
                add(n);
    if (!nkeys || !(dev = input_new("gpio-keys", BUS_HOST, 1, 1)))
        return;
    for (int i = 0; i < nkeys; i++)
        input_set(dev, EV_KEY, keys[i].code);
    if (input_register(dev) < 0) {
        dev = 0;
        return;
    }
    for (int i = 0; i < nkeys; i++) {
        int first = 1;
        for (int j = 0; j < i; j++)
            first = first && keys[j].r != keys[i].r;
        if (!first || irq_register_arg(keys[i].irq, came, &keys[i]) == 0)
            key_on(&keys[i]);
    }
    kprintf("rainyday: %d key%s on GPIO lines\n", nkeys, nkeys == 1 ? "" : "s");
}

/* going to sleep: only the keys that wake it stay on; their interrupts into irq[], how many */
int gpio_keys_wake(int *irq, int max)
{
    int n = 0;
    for (int i = 0; dev && i < nkeys; i++) {
        int seen = !keys[i].wakes;
        if (seen)
            writel(readl(keys[i].r + IE) & ~(1u << keys[i].bit), keys[i].r + IE);
        for (int j = 0; j < n; j++)
            seen = seen || irq[j] == keys[i].irq;
        if (!seen && n < max)
            irq[n++] = keys[i].irq;
    }
    return n;
}

/* awake: set up again. The press that woke it is no wish to turn it off:
   not told (what is held is told when it changes) */
void gpio_keys_resume(void)
{
    for (int i = 0; dev && i < nkeys; i++)
        key_on(&keys[i]);
}
