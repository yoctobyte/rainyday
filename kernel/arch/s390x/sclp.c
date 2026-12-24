/* Rainyday s390x: the service processor (SCLP): the console (as an ASCII
   terminal: VT220 events), and how much memory there is. A request is a
   block of memory, below 2 GiB, and the instruction SERVC; its end is an
   external interruption, which here only input waits for. A request for
   each character would be slow: output goes a line at a time, or at the next tick. */
#include <stdint.h>
#include "../../sysrq.h"
#include "../../console.h"
#include "../../tty.h"
#include "../../mm.h"
#include "../../lib/string.h"
#include "asm/smp.h"
#include "s390.h"

#define CMD_READ_INFO  0x00020001u
#define CMD_READ_EVENT 0x00770005u
#define CMD_WRITE_EVENT 0x00760005u
#define CMD_EVENT_MASK 0x00780005u
#define EVENT_VT220    0x1A

struct sccb {
    uint16_t len;
    uint8_t fn, control[3];
    uint16_t response;                  /* 0x..10, 0x..20: done */
    uint8_t d[4096 - 8];
};
_Static_assert(sizeof(struct sccb) == 4096, "sccb");
static struct sccb out_block __attribute__((aligned(4096))), in_block __attribute__((aligned(4096)));

static void servc(uint32_t cmd, struct sccb *b)
{
    uint64_t at = image_phys(b);           /* (all 64 bits: the machine looks at them) */
    int cc;
    b->response = 0;
    do                                  /* (2: busy with another) */
        __asm__ volatile (".insn rre, 0xb2200000, %1, %2\n\tipm %0\n\tsrl %0, 28" : "=d"(cc) : "d"((uint64_t)cmd), "d"(at) : "cc", "memory");
    while (cc == 2);
    for (int i = 0; cc == 0 && i < 100000000 && !*(volatile uint16_t *)&b->response; i++)
        ;
}

/* what is read before there is anything to say it with */
void sclp_memory(uint64_t *bytes)
{
    struct sccb *b = &in_block;
    memset(b, 0, sizeof *b);
    b->len = sizeof *b;
    servc(CMD_READ_INFO, b);
    const uint8_t *p = (const uint8_t *)b;
    uint64_t n = *(const uint16_t *)(p + 8), size = p[10];
    if (!size)
        size = *(const uint32_t *)(p + 100);
    if (!n)
        n = *(const uint64_t *)(p + 104);
    *bytes = b->response == 0x0010 ? n * size << 20 : 0;
}

#define ROOM 1024
static uint8_t text[ROOM];
static uint32_t ntext;
static int up;

void sclp_flush(void)
{
    if (!ntext || !up)
        return;
    struct sccb *b = &out_block;
    memset(b, 0, 16);
    b->len = (uint16_t)(8 + 6 + ntext);
    *(uint16_t *)b->d = (uint16_t)(6 + ntext);
    b->d[2] = EVENT_VT220;
    memcpy(b->d + 6, text, ntext);
    ntext = 0;
    servc(CMD_WRITE_EVENT, b);
}

void console_init(void)
{
    struct sccb *b = &out_block;
    memset(b, 0, 32);
    b->len = 8 + 4 + 16;
    b->d[3] = 4;                        /* each mask's length */
    uint32_t *mask = (uint32_t *)(b->d + 4);
    mask[0] = mask[1] = 1u << (32 - EVENT_VT220);       /* to receive, to send */
    servc(CMD_EVENT_MASK, b);
    up = 1;
}

int console_serial_present(int k)
{
    return k == 0;
}

void console_serial_putc(int k, char c)
{
    if (k)
        return;
    text[ntext++] = (uint8_t)c;
    if (c == '\n' || ntext == ROOM)
        sclp_flush();
}

void sclp_input(uint32_t param)
{
    static int on;
    if (!(param & 3) || on)             /* (bits 0, 1: there are events) */
        return;
    on = 1;
    for (int n = 0; n < 16; n++) {
        struct sccb *b = &in_block;
        memset(b, 0, 16);
        b->len = sizeof *b;
        b->control[2] = 0x80;           /* (its answer may be shorter) */
        servc(CMD_READ_EVENT, b);
        if (b->response != 0x0020)
            break;
        for (uint32_t at = 0; at + 6 <= (uint32_t)b->len - 8 && b->len <= sizeof *b; ) {
            const uint8_t *e = b->d + at;
            uint32_t len = *(const uint16_t *)e;
            if (len < 6 || at + len > (uint32_t)b->len - 8)
                break;
            if (e[2] == EVENT_VT220 && len > 7 && e[6] == 0)    /* (0: characters follow) */
                for (uint32_t i = 7; i < len; i++)
                    if (!sysrq_serial(0, 0, (char)e[i]))
                        tty_serial_input(0, (char)e[i]);
            at += len;
        }
    }
    on = 0;
    sclp_flush();
}

/* the kernel's messages: console 1 */
void console_putc(char c)
{
    if (c == '\n')
        console_putc('\r');
    tty_cons_putc(1, c);
}

void console_write(const char *s)
{
    while (*s)
        console_putc(*s++);
}

void console_putraw(char c) { tty_cons_putc(1, c); }
void export_init(void) { }
void export_write(const void *buf, unsigned long n) { (void)buf; (void)n; }
void console_irq_enable(void) { }
void console_irq(void) { }
void serial_resume(void) { }
