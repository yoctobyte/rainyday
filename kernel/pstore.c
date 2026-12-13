/* Rainyday: the kernel's log kept in RAM across a reset (ticket 0148),
   Linux's ramoops: the boot options name a range of RAM (ramoops.mem_address=,
   ramoops.mem_size=, and ramoops.console_size=, the part at its end the
   console log takes; all of it if not given). The allocator never gives it
   out; every byte the log gets goes there too, in Linux's persistent_ram
   layout (a header: "DBGC", the next write's place, the bytes held; then a
   ring), so after a warm reset or the watchdog's, the next boot finds the
   last run's log there: ours shows it as /sys/fs/pstore/console-ramoops-0
   (and its first lines' place in the log), and Linux given the same options
   (Alpine) shows it at the same path. A power cut loses it, and firmware
   that clears or trains its memory at a reset does too: which boxes keep it
   is a box's to find out (the ticket's log).

   Linux's own dmesg records (a panic's dump, ECC) are not written: with no
   ramoops.record_size given its zones are none, and the area all console. */
#include "pstore.h"
#include "kprintf.h"
#include "errno.h"
#include "kmalloc.h"
#include "mm.h"
#include "multiboot.h"
#include "lib/string.h"

size_t klog_copy(char *dst, size_t n, int all);
extern char _end[];

#define PRZ_SIG 0x43474244u             /* "DBGC" */

struct prz {
    uint32_t sig;
    uint32_t start;                     /* the next byte's place */
    uint32_t size;                      /* the bytes held (up to the ring's size) */
    uint8_t data[];
};

static uint64_t area, area_size, console_size;
static volatile struct prz *z;
static uint32_t ring;                   /* the data's room */
static char *old;                       /* the last run's log */
static uint64_t old_len;
static int on, skipping;                /* (skipping: inside a line's "<p>") */
static uint32_t flushed;                /* the data written back to RAM up to here */

/* The area is mapped write-back (the direct map), and a reset (the
   watchdog's) does not write the caches back: a line still there is lost
   (on ford the hung run's last line, "ktest: hang", was). So at each line's
   end its bytes and the header go out to RAM (Linux maps its area uncached
   instead). */
static void flush_range(volatile const void *p, size_t n)
{
#if defined(__x86_64__)
    for (uintptr_t a = (uintptr_t)p & ~(uintptr_t)63; a < (uintptr_t)p + n; a += 64)
        __asm__ volatile ("clflush (%0)" : : "r"(a) : "memory");
#else
    (void)p, (void)n;
#endif
}

static void flush_written(void)
{
    uint32_t s = z->start;
    if (s < flushed) {                  /* (wrapped) */
        flush_range(&z->data[flushed], ring - flushed);
        flushed = 0;
    }
    flush_range(&z->data[flushed], s - flushed);
    flush_range(z, sizeof *z);
#if defined(__x86_64__)
    __asm__ volatile ("mfence" : : : "memory");
#endif
    flushed = s;
}

static uint64_t memparse(const char *s, const char **end)
{
    uint64_t v = 0;
    int base = 10;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        base = 16, s += 2;
    for (;; s++) {
        int d = *s >= '0' && *s <= '9' ? *s - '0' : base == 16 && *s >= 'a' && *s <= 'f' ? *s - 'a' + 10
              : base == 16 && *s >= 'A' && *s <= 'F' ? *s - 'A' + 10 : -1;
        if (d < 0)
            break;
        v = v * (uint64_t)base + (uint64_t)d;
    }
    switch (*s) {
    case 'G': case 'g': v <<= 10; /* fall through */
    case 'M': case 'm': v <<= 10; /* fall through */
    case 'K': case 'k': v <<= 10; s++;
    }
    *end = s;
    return v;
}

static int word_is(const char *w, const char *name, uint64_t *v)
{
    size_t k = strlen(name);
    if (memcmp(w, name, k) != 0)
        return 0;
    const char *e;
    *v = memparse(w + k, &e);
    return *e == 0 || *e == ' ';
}

int pstore_holds(uint64_t pa)
{
    return area_size && pa + PAGE_SIZE > area && pa < area + area_size;
}

uint64_t pstore_past(uint64_t pa, uint64_t n)
{
    return area_size && pa < area + area_size && pa + n > area ? area + area_size : 0;
}

void pstore_reserve(const char *c)
{
    uint64_t a = 0, s = 0, cs = 0, v;
    for (const char *w = c; *w; ) {
        while (*w == ' ')
            w++;
        if (word_is(w, "ramoops.mem_address=", &v))
            a = v;
        else if (word_is(w, "ramoops.mem_size=", &v))
            s = v;
        else if (word_is(w, "ramoops.console_size=", &v))
            cs = v;
        while (*w && *w != ' ')
            w++;
    }
    if (!a && !s)
        return;
    const char *why = 0;
    if (!a || s < PAGE_SIZE || (a & (PAGE_SIZE - 1)) || (s & (PAGE_SIZE - 1)) || s > (64u << 20))
        why = "the address and size must be pages (4 KiB to 64 MiB)";
    else if (cs > s || (cs && cs < 4096))
        why = "console_size must be within mem_size, 4 KiB or more";
    else {
        int ram = 0;
        for (int i = 0; i < boot.nmmap; i++)
            if (boot.mmap[i].type == 1 && a >= boot.mmap[i].addr && a + s <= boot.mmap[i].addr + boot.mmap[i].len)
                ram = 1;
        if (!ram)
            why = "the range is not one stretch of the RAM the firmware reports";
        for (int i = 0; i < boot.nmods && !why; i++)
            if (a < boot.mods[i].end && a + s > boot.mods[i].start)
                why = "the range holds a boot module (the initramfs)";
        if (!why && a < image_phys(_end))
            why = "the range is below the kernel image's end";
    }
    if (why) {
        kprintf("pstore: ramoops area %#llx+%#llx not used: %s\n", (unsigned long long)a, (unsigned long long)s, why);
        return;
    }
    area = a, area_size = s;
    console_size = cs ? cs : s;
}

void pstore_init(void)
{
    if (!area_size)
        return;
    z = (volatile struct prz *)P2V(area + area_size - console_size);
    ring = (uint32_t)(console_size - sizeof(struct prz));
    if (z->sig == PRZ_SIG && z->start <= ring && z->size <= ring && z->size) {
        uint32_t st = z->start, sz = z->size;
        old = kmalloc(sz);
        if (old) {
            /* (as Linux's persistent_ram_save_old: from start to the held end, then from 0) */
            memcpy(old, (const void *)&z->data[st], sz - st);
            memcpy(old + (sz - st), (const void *)z->data, st);
            old_len = sz;
        }
    }
    z->sig = 0;
    z->start = z->size = 0;
    z->sig = PRZ_SIG;
    on = 1;
    /* this run's log from its start (each line's "<p>" left out) */
    char *b = kmalloc(128 * 1024);
    if (b) {
        size_t n = klog_copy(b, 128 * 1024, 1);
        for (size_t i = 0; i < n; i++)
            pstore_putc(b[i]);
        kfree(b);
    }
    kprintf("pstore: the log kept in RAM at %#llx (%llu KiB)%s", (unsigned long long)(area + area_size - console_size),
            (unsigned long long)(console_size >> 10), old_len ? "" : "; no log there from a run before\n");
    if (old_len)
        kprintf("; the run before's log: %llu bytes, /sys/fs/pstore/console-ramoops-0\n", (unsigned long long)old_len);
}

void pstore_putc(char c)
{
    if (!on)
        return;
    static int bol = 1;
    if (bol && c == '<')
        skipping = 1;
    bol = c == '\n';
    if (skipping) {
        if (c == '>')
            skipping = 0;
        return;
    }
    uint32_t s = z->start;
    z->data[s] = (uint8_t)c;
    z->start = s + 1 == ring ? 0 : s + 1;
    if (z->size < ring)
        z->size = z->size + 1;
    if (c == '\n')
        flush_written();
}

uint64_t pstore_old_len(void)
{
    return old_len;
}

long pstore_old_rw(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    if (write)
        return -EPERM;
    if (off >= old_len)
        return 0;
    if (n > old_len - off)
        n = old_len - off;
    memcpy(buf, old + off, (size_t)n);
    return (long)n;
}
