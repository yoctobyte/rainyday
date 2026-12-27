/* Rainyday: an SD card behind a standard host controller ("SD Host
   Controller Simplified Specification" 3.00; the card's side: "Physical
   Layer Simplified Specification"): mmcblk0. The CPU moves the data itself
   (no DMA), 4 bits wide at 25 MHz: 12 MB/s at most. One request at a time.

   Registers are read and written 32 bits at a time only, which every
   controller takes and the BCM2835's (a Raspberry Pi 1 or Zero) insists on.
   Where the controller is, its interrupt and its clock: arch_sdhci. */
#include <stdint.h>
#include "blk.h"
#include "../proc.h"
#include "../errno.h"
#include "../kprintf.h"
#include "../fs.h"
#include "asm/clock.h"
#include "asm/cpu.h"
#include "asm/io.h"
#include "asm/irq.h"
#include "asm/sdhci.h"

#define MMC_MAJOR  179
#define MMC_MINORS 8

#define R_BLOCK   0x04                  /* a block's size, how many << 16 */
#define R_ARG     0x08
#define R_CMD     0x0C                  /* the transfer's mode, the command << 16: writing it starts it */
#define R_RESP    0x10                  /* four words */
#define R_DATA    0x20
#define R_STATE   0x24
#define R_HOST    0x28                  /* bus width; power << 8 */
#define R_CLOCK   0x2C                  /* the clock; the data's time limit << 16; resets */
#define R_INT     0x30                  /* what happened (written: seen) */
#define R_INT_ON  0x34                  /* what of it is noted */
#define R_INT_IRQ 0x38                  /* what of that interrupts */

#define S_CMD_BUSY  (1u << 0)
#define S_DATA_BUSY (1u << 1)

#define I_CMD    (1u << 0)
#define I_DONE   (1u << 1)              /* the transfer (a write: and the card has stored it) */
#define I_WRITE  (1u << 4)              /* room for a block */
#define I_READ   (1u << 5)              /* a block is there */
#define I_ERROR  (1u << 15)
#define I_ERRORS 0x01FF0000u
#define I_ALL    (I_CMD | I_DONE | I_WRITE | I_READ | I_ERROR | I_ERRORS)

#define RESET_ALL  (1u << 24)
#define RESET_CMD  (1u << 25)
#define RESET_DATA (1u << 26)

/* a command: its number, and what it is answered with */
#define CMD(n)   ((uint32_t)(n) << 24)
#define NONE     0u
#define LONG     (1u << 16 | 1u << 19)              /* 136 bits, their checksum looked at */
#define BARE     (2u << 16)                         /* 48 bits without one */
#define SHORT    (2u << 16 | 1u << 19 | 1u << 20)   /* 48, and its number too */
#define SHORT_BUSY (SHORT | 1u << 16)               /* and the card busy after it */
#define DATA     (1u << 21)
#define READ     (1u << 4)
#define MANY     (1u << 5 | 1u << 1 | 1u << 2)      /* blocks counted, CMD12 sent by the controller after them */

static struct {
    volatile uint8_t *regs;
    uint32_t hz;                        /* the controller's clock */
    int irq;                            /* 0: none, polled */
    int busy, chan;
    volatile int fired;
    int high;                           /* the card counts in sectors (SDHC, SDXC), not in bytes */
    uint32_t rca;                       /* its address << 16 */
    uint32_t slow;                      /* us to leave between writes to a register */
} sd;

static void wait_us(uint32_t us)
{
    for (uint64_t until = clock_ns() + us * 1000ULL; clock_ns() < until; )
        cpu_relax();
}

static uint32_t get(int r) { return readl(sd.regs + r); }

/* (the BCM2835's loses a write that follows another within two of the
   card's clocks: long at first, nothing at full speed) */
static void put(int r, uint32_t v)
{
    writel(v, sd.regs + r);
    if (sd.slow)
        wait_us(sd.slow);
}

/* a level that stays until what happened is seen: shut off here, and on again by who waits */
static void sd_irq(void)
{
    if (!(readl(sd.regs + R_INT_IRQ) & readl(sd.regs + R_INT)))
        return;
    writel(0, sd.regs + R_INT_IRQ);
    sd.fired = 1;
    wakeup(&sd.chan);
}

/* until one of bits happened, or an error, or ms passed; what did. A block
   takes the card some 40 us: looked for that long, then slept */
static uint32_t wait_for(uint32_t bits, uint32_t ms)
{
    uint64_t start = clock_ns(), until = start + ms * 1000000ULL, spin = start + 100000;
    for (;;) {
        uint32_t i = get(R_INT);
        if (i & (bits | I_ERROR | I_ERRORS))
            return i;
        uint64_t t = clock_ns();
        if (t >= until)
            return 0;
        if (t < spin || !sd.irq || !current || current->state != P_RUNNING) {
            cpu_relax();
            continue;
        }
        sd.fired = 0;
        put(R_INT_IRQ, bits | I_ERROR | I_ERRORS);
        if (!sd.fired && !(get(R_INT) & (bits | I_ERROR | I_ERRORS)))
            sleep_nointr_until(&sd.chan, ticks + 2 + ms * HZ / 1000);
        put(R_INT_IRQ, 0);
    }
}

static int reset(uint32_t what)
{
    put(R_CLOCK, get(R_CLOCK) | what);
    for (uint64_t until = clock_ns() + 100000000; get(R_CLOCK) & what; cpu_relax())
        if (clock_ns() > until)
            return -EIO;
    return 0;
}

/* a command, answered: 0, or -EIO (no answer, a bad one) */
static int command(uint32_t cmd, uint32_t arg)
{
    uint32_t busy = S_CMD_BUSY | ((cmd & DATA) || (cmd & SHORT_BUSY) == SHORT_BUSY ? S_DATA_BUSY : 0);
    for (uint64_t until = clock_ns() + 500000000; get(R_STATE) & busy; cpu_relax())
        if (clock_ns() > until)
            return -EIO;
    put(R_INT, get(R_INT));
    put(R_ARG, arg);
    put(R_CMD, cmd);
    uint32_t i = wait_for(I_CMD, 500);
    if (!i || (i & (I_ERROR | I_ERRORS))) {
        reset(RESET_CMD);
        put(R_INT, get(R_INT));
        return -EIO;
    }
    put(R_INT, I_CMD);
    if (!(cmd & DATA) && (cmd & SHORT_BUSY) == SHORT_BUSY) {
        i = wait_for(I_DONE, 1000);
        put(R_INT, get(R_INT));
        return i && !(i & (I_ERROR | I_ERRORS)) ? 0 : -EIO;
    }
    return 0;
}

static int app_command(uint32_t cmd, uint32_t arg)
{
    return command(CMD(55) | SHORT, sd.rca) < 0 ? -EIO : command(cmd, arg);
}

static int transfer(uint64_t sector, uint8_t *buf, uint32_t n, int write)
{
    put(R_BLOCK, n << 16 | 512);
    uint32_t cmd = CMD(write ? (n > 1 ? 25 : 24) : (n > 1 ? 18 : 17)) | SHORT | DATA | (write ? 0 : READ) | (n > 1 ? MANY : 0);
    if (command(cmd, (uint32_t)(sd.high ? sector : sector * 512)) < 0)
        return -EIO;
    uint32_t ready = write ? I_WRITE : I_READ;
    for (uint32_t b = 0; b < n; b++, buf += 512) {
        uint32_t i = wait_for(ready, 2000);
        if (!i || (i & (I_ERROR | I_ERRORS)))
            return -EIO;
        put(R_INT, ready);
        /* (buf at any address; memory's order: little-endian CPUs, as all with one so far) */
        for (int k = 0; k < 512; k += 4) {
            uint32_t w;
            if (write) {
                __builtin_memcpy(&w, buf + k, 4);
                *(volatile uint32_t *)(sd.regs + R_DATA) = w;
            } else {
                w = *(volatile uint32_t *)(sd.regs + R_DATA);
                __builtin_memcpy(buf + k, &w, 4);
            }
        }
    }
    uint32_t i = wait_for(I_DONE, 2000);
    put(R_INT, get(R_INT));
    return i && !(i & (I_ERROR | I_ERRORS)) ? 0 : -EIO;
}

/* a card in the middle of something, brought back to where it takes commands */
static void recover(void)
{
    reset(RESET_CMD | RESET_DATA);
    put(R_INT, get(R_INT));
    command(CMD(12) | SHORT_BUSY | 3u << 22, 0);        /* (stop; "abort", so that the controller sends it) */
    reset(RESET_CMD | RESET_DATA);
    for (int i = 0; i < 100; i++) {                     /* until its state is "transfer" */
        if (command(CMD(13) | SHORT, sd.rca) == 0 && (get(R_RESP) >> 9 & 15) == 4)
            break;
        wait_us(1000);
    }
}

static int sd_rw(struct blkdev *d, uint64_t sector, void *buf, uint32_t nsect, int write)
{
    while (sd.busy)
        sleep_nointr(&sd.busy);
    sd.busy = 1;
    int r = -EIO;
    for (int k = 0; k < 3 && r < 0; k++) {
        if (k)
            recover();
        r = transfer(sector, buf, nsect, write);
    }
    if (r < 0) {
        kprintf("%s: %s of %u sectors at %llu failed\n", d->name, write ? "a write" : "a read", nsect, (unsigned long long)sector);
        recover();
    }
    sd.busy = 0;
    wakeup(&sd.busy);
    return r;
}

/* the card's clock: at most hz */
static int clock_set(uint32_t hz)
{
    uint32_t div = 1;                   /* (a power of two: what version 2 has, and 3's counts too) */
    while (div < 512 && sd.hz / (2 * div) > hz)
        div *= 2;
    put(R_CLOCK, 14u << 16);            /* (off; the data's time limit: the longest) */
    uint32_t c = 14u << 16 | (div & 0xFF) << 8 | (div >> 8 & 3) << 6 | 1;
    put(R_CLOCK, c);
    for (uint64_t until = clock_ns() + 100000000; !(get(R_CLOCK) & 2); cpu_relax())
        if (clock_ns() > until)
            return -EIO;
    put(R_CLOCK, c | 4);
    uint32_t now = sd.hz / (2 * div);
    sd.slow = now < 4000000 ? 4000000 / (now ? now : 1) + 1 : 0;
    wait_us(1000);                      /* (74 clocks before the first command) */
    return 0;
}

/* a card found and made ready: its sectors; 0: none */
static uint64_t card(int *ro)
{
    if (reset(RESET_ALL) < 0)
        return 0;
    put(R_HOST, 0xFu << 8);             /* 3.3 V, one bit wide */
    put(R_INT_IRQ, 0);
    put(R_INT_ON, I_ALL);
    if (clock_set(400000) < 0)
        return 0;
    command(CMD(0) | NONE, 0);
    sd.rca = 0;                         /* (it has none again) */
    int v2 = command(CMD(8) | SHORT, 0x1AA) == 0 && (get(R_RESP) & 0xFFF) == 0x1AA;
    uint64_t until = clock_ns() + 1500000000;
    uint32_t ocr;
    do {                                /* it starts: 3.2 to 3.4 V, and sectors wanted */
        if (app_command(CMD(41) | BARE, 0x300000 | (v2 ? 1u << 30 : 0)) < 0 || clock_ns() > until)
            return 0;
        ocr = get(R_RESP);
        if (!(ocr >> 31))
            wait_us(10000);
    } while (!(ocr >> 31));
    sd.high = v2 && (ocr >> 30 & 1);
    if (command(CMD(2) | LONG, 0) < 0 || command(CMD(3) | SHORT, 0) < 0)
        return 0;
    sd.rca = get(R_RESP) & 0xFFFF0000u;
    if (command(CMD(9) | LONG, sd.rca) < 0)
        return 0;
    /* its CSD, less the lowest 8 bits */
    uint32_t c0 = get(R_RESP), c1 = get(R_RESP + 4), c2 = get(R_RESP + 8), c3 = get(R_RESP + 12);
    uint64_t sectors;
    if ((c3 >> 22 & 3) == 0) {
        uint32_t shift = (c1 >> 7 & 7) + 2 + (c2 >> 8 & 15);
        if (shift < 9)
            return 0;
        sectors = (uint64_t)((c2 & 3) << 10 | c1 >> 22) + 1;
        sectors <<= shift - 9;
    } else {
        sectors = ((uint64_t)(c1 >> 8 & 0x3FFFFF) + 1) * 1024;
    }
    *ro = (c0 >> 4 & 3) != 0;           /* (write-protected, for now or for good) */
    if (command(CMD(7) | SHORT_BUSY, sd.rca) < 0 || (!sd.high && command(CMD(16) | SHORT, 512) < 0) ||
        app_command(CMD(6) | SHORT, 2) < 0)
        return 0;
    put(R_HOST, get(R_HOST) | 2);       /* four bits wide, both */
    return clock_set(25000000) < 0 ? 0 : sectors;
}

static uint64_t sectors_were;

/* after a sleep: the controller and the card as after sdhci_init. (Nothing to
   do before one: no command is under way) */
void sdhci_resume(void)
{
    int ro;
    if (sectors_were && card(&ro) != sectors_were)
        kprintf("mmcblk0: not back after the sleep, or another card\n");
}

int sdhci_init(void)
{
    if (arch_sdhci(&sd.regs, &sd.irq, &sd.hz) < 0)
        return 0;
    int ro = 0;
    uint64_t n = card(&ro);
    if (!n) {
        kprintf("rainyday: SD: no card\n");
        return 0;
    }
    if (sd.irq)
        irq_register(sd.irq, sd_irq);
    struct blkdev *d = blk_add("mmcblk0", DEV(MMC_MAJOR, 0), n, ro, sd_rw, 0);
    if (!d)
        return 0;
    sectors_were = n;
    kprintf("rainyday: SD card mmcblk0, %llu MiB%s\n", (unsigned long long)n / 2048, ro ? ", read-only" : "");
    return 1;
}
