/* drivers/gpu/kern: FreeBSD's kernel allocators on the host's malloc:
   malloc(9) (renamed bsd_malloc and the like in build/kernel.a: the
   kernel side's malloc takes a type and flags), uma zones (a size and
   the constructors; no caching), contigmalloc and kmem_alloc_contig
   (the device's DMA memory once it is open, kern/vm.c's bsd_dma_mem:
   contiguous for it, below the caller's limit). M_WAITOK never fails: no memory is the end. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <vm/vm.h>
#include <vm/uma.h>
#include <vm/vm_extern.h>
#include "../host/hc.h"
#include "kern.h"

#undef malloc

MALLOC_DEFINE(M_DEVBUF, "devbuf", "device driver memory");
MALLOC_DEFINE(M_TEMP, "temp", "misc. temporary data buffers");

/* contigmalloc's blocks, by address: FreeBSD's free() takes them too
   (LinuxKPI's kmalloc of more than a page is a contigmalloc; its kfree
   is a free()), and the DMA memory's allocator needs their size back */
struct contig {
    struct contig *next;
    void *va;
    size_t len;
};
#define NCONTIG 256
static struct contig *contigs[NCONTIG];
static struct mtx contig_lock;
MTX_SYSINIT(contig_lock, &contig_lock, "contigmalloc", MTX_SPIN);

static unsigned contig_hash(const void *va) { return (unsigned)(((uintptr_t)va >> 12) % NCONTIG); }

static void contig_add(void *va, size_t len)
{
    struct contig *c = hc_malloc(sizeof *c);
    if (!c)
        panic("contigmalloc: no memory for its record");
    c->va = va, c->len = len;
    mtx_lock_spin(&contig_lock);
    c->next = contigs[contig_hash(va)];
    contigs[contig_hash(va)] = c;
    mtx_unlock_spin(&contig_lock);
}

/* va's block's size if contigmalloc's (removed when take), else 0 */
static size_t contig_find(const void *va, int take)
{
    size_t len = 0;
    if (!va)
        return 0;
    mtx_lock_spin(&contig_lock);
    for (struct contig **pp = &contigs[contig_hash(va)]; *pp; pp = &(*pp)->next)
        if ((*pp)->va == va) {
            struct contig *c = *pp;
            len = c->len;
            if (take) {
                *pp = c->next;
                mtx_unlock_spin(&contig_lock);
                hc_free(c);
                return len;
            }
            break;
        }
    mtx_unlock_spin(&contig_lock);
    return len;
}

static void *got(void *p, int flags, size_t n)
{
    if (!p && (flags & M_WAITOK))
        panic("malloc: no memory for %zu bytes", n);
    if (p && (flags & M_ZERO))
        memset(p, 0, n);
    return p;
}

void *malloc(size_t size, struct malloc_type *type, int flags)
{
    (void)type;
    return got(hc_malloc(size), flags, size);
}

void *malloc_domainset(size_t size, struct malloc_type *type, struct domainset *ds, int flags)
{
    (void)ds;
    return malloc(size, type, flags);
}

void *malloc_aligned(size_t size, size_t align, struct malloc_type *type, int flags)
{
    (void)type;
    return got(hc_aligned(align, size), flags, size);
}

void *mallocarray(size_t nmemb, size_t size, struct malloc_type *type, int flags)
{
    if (size && nmemb > SIZE_MAX / size)
        panic("mallocarray: %zu * %zu", nmemb, size);
    return malloc(nmemb * size, type, flags);
}

void free(void *addr, struct malloc_type *type)
{
    (void)type;
    size_t len = contig_find(addr, 1);
    if (len)
        bsd_dma_mem_free(addr, len);
    else
        hc_free(addr);
}

void zfree(void *addr, struct malloc_type *type)
{
    if (addr)
        memset(addr, 0, malloc_usable_size(addr));
    free(addr, type);
}

void *realloc(void *addr, size_t size, struct malloc_type *type, int flags)
{
    (void)type;
    size_t old = malloc_usable_size(addr);
    if (contig_find(addr, 0)) {         /* (a contigmalloc block: moved to plain memory) */
        void *n = hc_malloc(size ? size : 1);
        if (n) {
            memcpy(n, addr, MIN(old, size));
            free(addr, type);
        }
        addr = NULL;
        if (!n && (flags & M_WAITOK))
            panic("realloc: no memory for %zu bytes", size);
        if (n && (flags & M_ZERO) && size > old)
            memset((char *)n + old, 0, size - old);
        return n;
    }
    void *p = hc_realloc(addr, size);
    if (!p && (flags & M_WAITOK))
        panic("realloc: no memory for %zu bytes", size);
    if (p && (flags & M_ZERO) && size > old)
        memset((char *)p + old, 0, size - old);
    return p;
}

void *reallocf(void *addr, size_t size, struct malloc_type *type, int flags)
{
    void *p = realloc(addr, size, type, flags);
    if (!p)
        free(addr, type);
    return p;
}

size_t malloc_usable_size(const void *addr)
{
    size_t len = contig_find(addr, 0);
    return len ? len : hc_usable(addr);
}
size_t malloc_size(size_t size) { return size; }
void malloc_init(void *data) { (void)data; }
void malloc_uninit(void *data) { (void)data; }

char *strdup(const char *s, struct malloc_type *type)
{
    size_t n = strlen(s) + 1;
    char *p = malloc(n, type, M_WAITOK);
    memcpy(p, s, n);
    return p;
}

char *strdup_flags(const char *s, struct malloc_type *type, int flags)
{
    size_t n = strlen(s) + 1;
    char *p = malloc(n, type, flags);
    if (p)
        memcpy(p, s, n);
    return p;
}

char *strndup(const char *s, size_t max, struct malloc_type *type)
{
    size_t n = strnlen(s, max);
    char *p = malloc(n + 1, type, M_WAITOK);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

/* ---- contiguous and kernel memory: aligned host memory ---- */

void *contigmalloc(unsigned long size, struct malloc_type *type, int flags, vm_paddr_t low, vm_paddr_t high,
                   unsigned long alignment, vm_paddr_t boundary)
{
    (void)type; (void)low;
    void *p = got(bsd_dma_mem(size, alignment, high, boundary), flags, size);
    if (p)
        contig_add(p, size);
    return p;
}

void *contigmalloc_domainset(unsigned long size, struct malloc_type *type, struct domainset *ds, int flags,
                             vm_paddr_t low, vm_paddr_t high, unsigned long alignment, vm_paddr_t boundary)
{
    (void)ds;
    return contigmalloc(size, type, flags, low, high, alignment, boundary);
}

void contigfree(void *addr, unsigned long size, struct malloc_type *type)
{
    (void)type;
    if (addr && !contig_find(addr, 1))
        panic("contigfree: %p is not contigmalloc's", addr);
    bsd_dma_mem_free(addr, size);
}

void *kmem_alloc_contig(vm_size_t size, int flags, vm_paddr_t low, vm_paddr_t high, u_long alignment,
                        vm_paddr_t boundary, vm_memattr_t memattr)
{
    (void)memattr;
    return contigmalloc(size, NULL, flags, low, high, alignment, boundary);
}

void kmem_free(void *addr, vm_size_t size) { contigfree(addr, size, NULL); }

/* ---- uma: a zone is its item size and the item hooks ---- */

struct uma_zone {
    const char *name;
    size_t size, align;
    uma_ctor ctor;
    uma_dtor dtor;
    uma_init init;
    uma_fini fini;
};

uma_zone_t uma_zcreate(const char *name, size_t size, uma_ctor ctor, uma_dtor dtor, uma_init uminit, uma_fini fini,
                       int align, uint32_t flags)
{
    (void)flags;
    struct uma_zone *z = hc_malloc(sizeof *z);
    if (!z)
        panic("uma_zcreate: no memory");
    z->name = name;
    z->size = size;
    z->align = (size_t)align + 1 > 16 ? (size_t)align + 1 : 16;
    z->ctor = ctor;
    z->dtor = dtor;
    z->init = uminit;
    z->fini = fini;
    return z;
}

void uma_zdestroy(uma_zone_t z) { hc_free(z); }

void *uma_zalloc_arg(uma_zone_t z, void *arg, int flags)
{
    void *p = got(hc_aligned(z->align, z->size), flags, z->size);
    if (!p)
        return NULL;
    if (z->init && z->init(p, (int)z->size, flags) != 0) {
        hc_free(p);
        return NULL;
    }
    if (z->ctor && z->ctor(p, (int)z->size, arg, flags) != 0) {
        if (z->fini)
            z->fini(p, (int)z->size);
        hc_free(p);
        return NULL;
    }
    return p;
}

void uma_zfree_arg(uma_zone_t z, void *item, void *arg)
{
    if (!item)
        return;
    if (z->dtor)
        z->dtor(item, (int)z->size, arg);
    if (z->fini)
        z->fini(item, (int)z->size);
    hc_free(item);
}

void uma_prealloc(uma_zone_t z, int items) { (void)z; (void)items; }
void uma_zone_reserve(uma_zone_t z, int nitems) { (void)z; (void)nitems; }
unsigned int uma_get_cache_align_mask(void) { return 63; }
