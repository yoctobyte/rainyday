/* Rainyday: a hibernation image (tickets 0067, 0167): the machine's memory
   to a disk and back; the arch's suspend.c or hibernate.c stops the machine
   before it and starts it after. Every page of the machine's state
   (frame_in_image: what the allocator has given out, and the RAM it does
   not manage) is written with polled I/O, as extents (runs of frames) after
   a header and the extent list; the header last, so a part-written image is
   never taken. The next boot of the same kernel at the same place (hib_sum)
   reads them back before /init: a page whose frame is free there straight
   into it (those frames first kept off the free list), the others (the
   booting kernel's own: its image above all) into frames the image does not
   use, listed for the arch's last step (arch_hib_go), which copies them over
   from code and tables in frames of its own. */
#include <stdint.h>
#include "hibimage.h"
#include "asm/hib.h"
#include "dev/blk.h"
#include "mm.h"
#include "mm/vm.h"
#include "lib/lz.h"
#include "lib/string.h"
#include "kmalloc.h"
#include "multiboot.h"
#include "kprintf.h"
#include "errno.h"

#define HIB_MAGIC   0x5341424e52494148ull   /* "HAIRNBAS": its first page */
#define HIB_MAXEXT  8192

struct hib_ext { uint64_t pa, n; };
static struct hib_head {
    uint64_t magic, sum, ram_pages, next, npages;
    uint64_t check;                     /* the page stream's check (stream_check) */
    uint8_t pad[4096 - 48];
} hib_head __attribute__((aligned(4096)));
static struct hib_ext hib_ext[HIB_MAXEXT] __attribute__((aligned(4096)));
static uint64_t hib_sum = 0xcbf29ce484222325ull;

void hib_sum_add(const void *p, uint64_t n)
{
    uint64_t h = hib_sum;
    for (const uint8_t *b = p; n; b++, n--)
        h = (h ^ *b) * 0x100000001b3ull;
    hib_sum = h;
}

/* the end of the highest RAM */
uint64_t hib_ram_top(void)
{
    uint64_t top = 0;
    for (int i = 0; i < boot.nmmap; i++)
        if (boot.mmap[i].type == 1 && boot.mmap[i].addr + boot.mmap[i].len > top)
            top = boot.mmap[i].addr + boot.mmap[i].len;
    return top;
}

static uint64_t ram_pages(void)
{
    uint64_t n = 0;
    for (int i = 0; i < boot.nmmap; i++)
        if (boot.mmap[i].type == 1)
            n += boot.mmap[i].len / PAGE_SIZE;
    return n;
}

/* the block cache's empty buffers (bcache_drop_idle): their frames, a
   bit each, left out of the image (0: none could be had, all go in) */
static uint8_t *hib_skip;
static uint64_t hib_skip_frames;

void hib_skip_make(void)
{
    hib_skip_frames = hib_ram_top() / PAGE_SIZE;
    hib_skip = kzalloc((hib_skip_frames + 7) / 8);
    if (!hib_skip)
        return;
    for (int i = 0; i < bcache_nbuf(); i++) {
        void *data = bcache_empty_data(i);
        if (!data)
            continue;
        uint64_t pa = vm_lookup(vm_kernel_pml4(), (uint64_t)(unsigned long)data);
        if (pa && pa / PAGE_SIZE < hib_skip_frames && !((uint64_t)(unsigned long)data & (PAGE_SIZE - 1)))
            hib_skip[pa / PAGE_SIZE / 8] |= (uint8_t)(1 << (pa / PAGE_SIZE % 8));
    }
}

static int hib_skipped(uint64_t pa)
{
    uint64_t f = pa / PAGE_SIZE;
    return hib_skip && f < hib_skip_frames && (hib_skip[f / 8] >> (f % 8) & 1);
}

/* the memory an image may hold: boot.mmap's RAM, then the arch's own (what
   it keeps out of that: its kernel). The region that starts lowest at or
   after from; 0: none. They do not overlap, but come in any order */
static int next_region(uint64_t from, uint64_t *lo, uint64_t *hi)
{
    int found = 0;
    uint64_t a, e;
    for (int i = 0; i < boot.nmmap || arch_hib_region(i - boot.nmmap, &a, &e); i++) {
        if (i < boot.nmmap) {
            if (boot.mmap[i].type != 1)
                continue;
            a = PAGE_ROUND_UP(boot.mmap[i].addr);
            e = PAGE_ROUND_DOWN(boot.mmap[i].addr + boot.mmap[i].len);
            if (e > RAM_BASE + RAM_SIZE)        /* (past the kernel's reach: nothing of its there) */
                e = RAM_BASE + RAM_SIZE;
        }
        if (a < from)
            a = from;
        if (a >= e || (found && a >= *lo))
            continue;
        *lo = a, *hi = e, found = 1;
    }
    return found;
}

/* the extents of the image (in hib_ext, lowest first); -1: too many, or RAM
   past what the arch can put back */
static int hib_extents(uint64_t *next, uint64_t *npages)
{
    uint64_t k = 0, pages = 0, lo, hi;
    for (uint64_t from = 0; next_region(from, &lo, &hi); from = hi)
        for (uint64_t pa = lo; pa < hi; pa += PAGE_SIZE) {
            if (!frame_in_image(pa) || hib_skipped(pa))
                continue;
            if (pa >= ARCH_HIB_TOP)
                return -1;
            if (k && hib_ext[k - 1].pa + hib_ext[k - 1].n * PAGE_SIZE == pa)
                hib_ext[k - 1].n++;
            else if (k == HIB_MAXEXT)
                return -1;
            else
                hib_ext[k++] = (struct hib_ext){ pa, 1 };
            pages++;
        }
    *next = k;
    *npages = pages;
    return 0;
}

/* ---- the image's pages as a stream (lib/lz.c): after the extent list,
   for each page in extent order a 16-bit length, 0 for a page of zeros,
   4096 for one kept as it is, else that many bytes of LZ4 block; packed
   into whole requests. Its buffers are static: nothing is allocated while
   the image is made, and the booting kernel reads through the same. ---- */
#define HIB_IO      (BLK_MAX_SECTORS * 512)
static struct {
    uint8_t io[HIB_IO];
    uint8_t page[PAGE_SIZE], still[PAGE_SIZE];
    struct lz_state lz;
} hib_scratch __attribute__((aligned(4096)));
#define hib_io   hib_scratch.io
#define hib_page hib_scratch.page
#define hib_still hib_scratch.still
#define hib_lz   hib_scratch.lz
static uint32_t hib_fill;               /* bytes in hib_io: to write, or (reading) the next to take */
static uint64_t hib_sect, hib_end;      /* the next sector of the stream; the disk's end */
static struct blkdev *hib_dev;
/* the stream's check: its bytes as they go to the disk and come back
   (FNV-1a). Not the pages': some change while the image is written (the
   writer's stack, these counters, the disk's rings), harmless as they are
   not used after a resume, but never the same twice. (Harmless only as
   each byte is read once: put_page.) */
static uint64_t hib_check;

static void stream_check(const uint8_t *b, uint32_t n)
{
    uint64_t h = hib_check;
    for (uint32_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 0x100000001b3ull;
    hib_check = h;
}

static int put_bytes(const void *p, uint32_t n)
{
    const uint8_t *b = p;
    while (n) {
        uint32_t k = HIB_IO - hib_fill < n ? HIB_IO - hib_fill : n;
        memcpy(hib_io + hib_fill, b, k);
        stream_check(hib_io + hib_fill, k);
        hib_fill += k, b += k, n -= k;
        if (hib_fill == HIB_IO) {
            if (hib_sect + BLK_MAX_SECTORS > hib_end)
                return -ENOSPC;
            if (blk_io(hib_dev, hib_sect, hib_io, BLK_MAX_SECTORS, 1) < 0)
                return -EIO;
            hib_sect += BLK_MAX_SECTORS;
            hib_fill = 0;
        }
    }
    return 0;
}

static int put_flush(void)
{
    if (!hib_fill)
        return 0;
    uint32_t ns = (hib_fill + 511) / 512;
    memset(hib_io + hib_fill, 0, ns * 512 - hib_fill);
    if (hib_sect + ns > hib_end)
        return -ENOSPC;
    if (blk_io(hib_dev, hib_sect, hib_io, ns, 1) < 0)
        return -EIO;
    hib_sect += ns;
    hib_fill = 0;
    return 0;
}

/* packed from a copy: the stack this runs on is in one of the pages. A page
   that changes under the compressor (what was put out as it stood, then
   matched as it is now) comes back wrong where it did not change, too */
static int put_page(const uint8_t *live)
{
    const uint8_t *pg = memcpy(hib_still, live, PAGE_SIZE);
    const uint64_t *w = (const uint64_t *)pg;
    int zero = 1;
    for (unsigned i = 0; i < PAGE_SIZE / 8; i++)
        if (w[i]) {
            zero = 0;
            break;
        }
    uint16_t len = 0;
    if (zero)
        return put_bytes(&len, 2);
    uint32_t n = lz_compress(&hib_lz, pg, PAGE_SIZE, hib_page, PAGE_SIZE - 1);
    len = n ? (uint16_t)n : PAGE_SIZE;
    int r = put_bytes(&len, 2);
    return r < 0 ? r : put_bytes(n ? hib_page : pg, len);
}

static int get_bytes(void *p, uint32_t n)
{
    uint8_t *b = p;
    while (n) {
        if (hib_fill == HIB_IO) {
            if (blk_io(hib_dev, hib_sect, hib_io, BLK_MAX_SECTORS, 0) < 0)
                return -EIO;
            hib_sect += BLK_MAX_SECTORS;
            hib_fill = 0;
        }
        uint32_t k = HIB_IO - hib_fill < n ? HIB_IO - hib_fill : n;
        memcpy(b, hib_io + hib_fill, k);
        stream_check(hib_io + hib_fill, k);
        hib_fill += k, b += k, n -= k;
    }
    return 0;
}

/* the next page of the stream into dst: 0, or -1 (a read failed, or it is malformed) */
static int get_page(uint8_t *dst)
{
    uint16_t len;
    if (get_bytes(&len, 2) < 0 || len > PAGE_SIZE)
        return -1;
    if (len == 0)
        memset(dst, 0, PAGE_SIZE);
    else if (len == PAGE_SIZE) {
        if (get_bytes(dst, PAGE_SIZE) < 0)
            return -1;
    } else if (get_bytes(hib_page, len) < 0 || lz_decompress(hib_page, len, dst, PAGE_SIZE) < 0)
        return -1;
    return 0;
}

static uint64_t ext_pages(uint64_t next)
{
    return (next * sizeof(struct hib_ext) + PAGE_SIZE - 1) / PAGE_SIZE;
}

/* (polled: no process here) the image to d; 0, or -errno */
int hib_write(struct blkdev *d)
{
    uint64_t next, np;
    int r = hib_extents(&next, &np);
    kfree(hib_skip);                    /* (its frames were counted in already, or not: no matter now) */
    hib_skip = 0;
    if (r < 0)
        return -ENOMEM;
    uint64_t sect = 8 * (1 + ext_pages(next));
    if (sect >= d->sectors)
        return -ENOSPC;
    for (uint64_t i = 0; i < ext_pages(next); i++)
        if (blk_io(d, 8 + 8 * i, (uint8_t *)hib_ext + i * PAGE_SIZE, 8, 1) < 0)
            return -EIO;
    hib_dev = d, hib_sect = sect, hib_end = d->sectors, hib_fill = 0, hib_check = 0xcbf29ce484222325ull;
    for (uint64_t x = 0; x < next; x++)
        for (uint64_t j = 0; j < hib_ext[x].n; j++)
            if ((r = put_page(P2V(hib_ext[x].pa + j * PAGE_SIZE))) < 0 || (j + 1 == hib_ext[x].n && x + 1 == next &&
                                                                         (r = put_flush()) < 0)) {
                if (r == -ENOSPC)
                    kprintf("rainyday: hibernation: the image (%llu MiB of memory) does not fit in %s's %llu MiB\n",
                            (unsigned long long)(np >> 8), d->name, (unsigned long long)(d->sectors >> 11));
                return r;
            }
    kprintf("rainyday: hibernation: %llu MiB of memory in %llu MiB\n", (unsigned long long)(np >> 8),
            (unsigned long long)((hib_sect - sect) >> 11));
    memset(&hib_head, 0, sizeof hib_head);
    hib_head.magic = HIB_MAGIC;
    hib_head.sum = hib_sum;
    hib_head.ram_pages = ram_pages();
    hib_head.next = next;
    hib_head.npages = np;
    hib_head.check = hib_check;
    if (blk_io(d, 0, &hib_head, 8, 1) < 0)
        return -EIO;
    if (d->disk->flush && d->disk->flush(d->disk) < 0)
        return -EIO;
    return 0;
}

/* (at boot, the restore side) is pa a frame of the image: hib_ext is in order */
static int in_image(uint64_t pa)
{
    uint64_t lo = 0, hi = hib_head.next;
    while (lo < hi) {
        uint64_t m = (lo + hi) / 2;
        if (pa < hib_ext[m].pa)
            hi = m;
        else if (pa >= hib_ext[m].pa + hib_ext[m].n * PAGE_SIZE)
            lo = m + 1;
        else
            return 1;
    }
    return 0;
}

/* at boot, before /init: an image on d taken back (does not return), or
   none there (or not this kernel's, or no room: said why) and the boot
   goes on */
void hib_load(struct blkdev *d)
{
    if (blk_io(d, 0, &hib_head, 8, 0) < 0 || hib_head.magic != HIB_MAGIC)
        return;
    if (hib_head.sum != hib_sum || hib_head.ram_pages != ram_pages() || hib_head.next > HIB_MAXEXT) {
        kprintf("rainyday: %s: an image of another kernel or machine: not taken\n", d->name);
        return;
    }
    for (uint64_t i = 0; i < ext_pages(hib_head.next); i++)
        if (blk_io(d, 8 + 8 * i, (uint8_t *)hib_ext + i * PAGE_SIZE, 8, 0) < 0)
            return;
    kprintf("rainyday: resuming from %s: %llu MiB in %llu runs\n", d->name,
            (unsigned long long)(hib_head.npages >> 8), (unsigned long long)hib_head.next);
    pmm_rebuild(in_image);              /* (the image's frames kept from the allocator from now) */
    hib_dev = d, hib_sect = 8 * (1 + ext_pages(hib_head.next)), hib_fill = HIB_IO, hib_check = 0xcbf29ce484222325ull;
    struct hib_node *list = 0, *node = 0;
    for (uint64_t x = 0; x < hib_head.next; x++)
        for (uint64_t j = 0; j < hib_ext[x].n; ) {
            uint64_t pa = hib_ext[x].pa + j * PAGE_SIZE;
            if (frame_is_ram(pa) && frame_refs(pa) == 0) {
                if (get_page(P2V(pa)) < 0)  /* free here: straight into place */
                    goto fail;
                arch_hib_page(P2V(pa));
                j++;
                continue;
            }
            uint64_t safe = frame_alloc();
            if (!node || node->count == 255) {
                uint64_t n = frame_alloc();
                if (!n)
                    goto nomem;
                struct hib_node *nn = P2V(n);
                if (node)
                    node->next = (uint64_t)(unsigned long)nn;
                else
                    list = nn;
                node = nn;
            }
            if (!safe)
                goto nomem;
            if (get_page(P2V(safe)) < 0)
                goto fail;
            node->pair[node->count][0] = (uint64_t)(unsigned long)P2V(pa);
            node->pair[node->count++][1] = (uint64_t)(unsigned long)P2V(safe);
            j++;
        }
    if (hib_check != hib_head.check)
        goto fail;                      /* (damaged where the decoder could not tell) */
    if (arch_hib_prepare() < 0)
        goto nomem;
    /* the image is used once: a crash from here boots afresh */
    uint64_t magic = hib_head.magic;
    hib_head.magic = 0;
    if (blk_io(d, 0, &hib_head, 8, 1) < 0)
        goto fail;
    hib_head.magic = magic;
    if (d->disk->flush)
        d->disk->flush(d->disk);
    arch_hib_go(list);
nomem:
    kprintf("rainyday: resume from %s: no memory to read the image into\n", d->name);
    goto out;
fail:
    kprintf("rainyday: resume from %s: a read failed, or the image is damaged\n", d->name);
out:
    pmm_rebuild(0);                     /* (the boot goes on: every free frame again) */
}
