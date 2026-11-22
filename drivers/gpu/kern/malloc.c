/* drivers/gpu/kern: FreeBSD's kernel allocators on the host's malloc:
   malloc(9) (renamed bsd_malloc and the like in build/kernel.a: the
   kernel side's malloc takes a type and flags), uma zones (a size and
   the constructors; no caching), contigmalloc and kmem_alloc_contig
   (aligned; physical contiguity is the device gate's business, for DMA
   memory, not these). M_WAITOK never fails: no memory is the end. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <vm/vm.h>
#include <vm/uma.h>
#include <vm/vm_extern.h>
#include "../host/hc.h"
#include "kern.h"

#undef malloc

MALLOC_DEFINE(M_DEVBUF, "devbuf", "device driver memory");
MALLOC_DEFINE(M_TEMP, "temp", "misc. temporary data buffers");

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
    hc_free(addr);
}

void zfree(void *addr, struct malloc_type *type)
{
    if (addr)
        memset(addr, 0, hc_usable(addr));
    free(addr, type);
}

void *realloc(void *addr, size_t size, struct malloc_type *type, int flags)
{
    (void)type;
    size_t old = hc_usable(addr);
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

size_t malloc_usable_size(const void *addr) { return hc_usable(addr); }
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
    (void)type; (void)low; (void)high; (void)boundary;
    return got(hc_aligned(alignment > PAGE_SIZE ? alignment : PAGE_SIZE, size), flags, size);
}

void *contigmalloc_domainset(unsigned long size, struct malloc_type *type, struct domainset *ds, int flags,
                             vm_paddr_t low, vm_paddr_t high, unsigned long alignment, vm_paddr_t boundary)
{
    (void)ds;
    return contigmalloc(size, type, flags, low, high, alignment, boundary);
}

void contigfree(void *addr, unsigned long size, struct malloc_type *type) { (void)size; free(addr, type); }

void *kmem_alloc_contig(vm_size_t size, int flags, vm_paddr_t low, vm_paddr_t high, u_long alignment,
                        vm_paddr_t boundary, vm_memattr_t memattr)
{
    (void)memattr;
    return contigmalloc(size, NULL, flags, low, high, alignment, boundary);
}

void kmem_free(void *addr, vm_size_t size) { (void)size; hc_free(addr); }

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
