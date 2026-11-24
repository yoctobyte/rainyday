/* drivers/gpu/drm: Linux's GEM shmem helper, as much of it as the drivers
   that use it call (DRM_GEM_SHMEM_DRIVER_OPS: dumb buffers; their vmap for
   the shadow-plane copy), on memfds instead of shmem files. An object's
   memory is a memfd, mapped here for the driver's own CPU access (vmap is
   that mapping); a client maps the same memfd, which the bridge hands it
   for the object's mmap offset (rainyday_gem_memfd). No pages, no
   scatterlists: no DMA from these (a driver that needs it is not a
   shmem-helper driver). Ours (Linux's drm_gem_shmem_helper.c is the
   interface, not the code). */
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/mm.h>
#include <linux/dma-buf.h>
#include <drm/drm_device.h>
#include <drm/drm_drv.h>
#include <drm/drm_file.h>
#include <drm/drm_gem.h>
#include <drm/drm_gem_shmem_helper.h>
#include <drm/drm_fbdev_shmem.h>
#include <drm/drm_vma_manager.h>
#include <drm/drm_print.h>
#include "../host/hc.h"

struct rd_gem {
    struct drm_gem_shmem_object shmem;
    int fd;
};

static struct rd_gem *to_rd(struct drm_gem_object *obj)
{
    return container_of(obj, struct rd_gem, shmem.base);
}

static void rd_free(struct drm_gem_object *obj)
{
    struct rd_gem *g = to_rd(obj);
    drm_gem_free_mmap_offset(obj);
    drm_gem_object_release(obj);
    hc_memfd_free(g->fd, g->shmem.vaddr, obj->size);
    kfree(g);
}

static int rd_vmap(struct drm_gem_object *obj, struct iosys_map *map)
{
    iosys_map_set_vaddr(map, to_rd(obj)->shmem.vaddr);
    return 0;
}

static void rd_vunmap(struct drm_gem_object *obj, struct iosys_map *map)
{
    (void)obj;
    (void)map;
}

static const struct drm_gem_object_funcs rd_funcs = {
    .free = rd_free,
    .vmap = rd_vmap,
    .vunmap = rd_vunmap,
};

struct drm_gem_shmem_object *drm_gem_shmem_create(struct drm_device *dev, size_t size)
{
    size = PAGE_ALIGN(size);
    if (!size)
        return ERR_PTR(-EINVAL);
    struct rd_gem *g = kzalloc(sizeof *g, GFP_KERNEL);
    if (!g)
        return ERR_PTR(-ENOMEM);
    struct drm_gem_object *obj = &g->shmem.base;
    obj->funcs = &rd_funcs;
    drm_gem_private_object_init(dev, obj, size);
    g->fd = hc_memfd(size, &g->shmem.vaddr);
    if (g->fd < 0) {
        drm_gem_object_release(obj);
        kfree(g);
        return ERR_PTR(-ENOMEM);
    }
    int ret = drm_gem_create_mmap_offset(obj);
    if (ret) {
        hc_memfd_free(g->fd, g->shmem.vaddr, size);
        drm_gem_object_release(obj);
        kfree(g);
        return ERR_PTR(ret);
    }
    return &g->shmem;
}

int drm_gem_shmem_dumb_create(struct drm_file *file, struct drm_device *dev, struct drm_mode_create_dumb *args)
{
    u32 min_pitch = DIV_ROUND_UP(args->width * args->bpp, 8);
    if (!args->pitch || !args->size) {
        args->pitch = min_pitch;
        args->size = PAGE_ALIGN((u64)args->pitch * args->height);
    } else {
        if (args->pitch < min_pitch)
            args->pitch = min_pitch;
        if (args->size < (u64)args->pitch * args->height)
            args->size = PAGE_ALIGN((u64)args->pitch * args->height);
    }
    struct drm_gem_shmem_object *s = drm_gem_shmem_create(dev, args->size);
    if (IS_ERR(s))
        return PTR_ERR(s);
    int ret = drm_gem_handle_create(file, &s->base, &args->handle);
    drm_gem_object_put(&s->base);      /* (the handle holds it now) */
    return ret;
}

struct drm_gem_object *drm_gem_shmem_prime_import_sg_table(struct drm_device *dev, struct dma_buf_attachment *attach,
                                                           struct sg_table *sgt)
{
    (void)dev; (void)attach; (void)sgt;
    return ERR_PTR(-EOPNOTSUPP);       /* (importing others' buffers: later) */
}

/* the fbdev emulation's buffer: not yet (a /dev/fb0 from it is later work;
   DRM's client setup logs the failure and goes on) */
int drm_fbdev_shmem_driver_fbdev_probe(struct drm_fb_helper *fb_helper, struct drm_fb_helper_surface_size *sizes)
{
    (void)fb_helper; (void)sizes;
    return -ENODEV;
}

/* the bridge's: the memfd behind a client's mmap offset (the byte offset
   DRM_IOCTL_MODE_MAP_DUMB gave it) in file's objects. 0 and *fd, *len, or
   -errno. The object is not held: the bridge passes the fd on at once. */
int rainyday_gem_memfd(struct drm_file *file, struct drm_device *dev, unsigned long long offset, int *fd, size_t *len)
{
    struct drm_vma_offset_node *node;
    int ret = -EINVAL;
    drm_vma_offset_lock_lookup(dev->vma_offset_manager);
    node = drm_vma_offset_exact_lookup_locked(dev->vma_offset_manager, offset >> PAGE_SHIFT, 1);
    if (node && drm_vma_node_is_allowed(node, file)) {
        struct drm_gem_object *obj = container_of(node, struct drm_gem_object, vma_node);
        if (obj->funcs == &rd_funcs) {
            *fd = to_rd(obj)->fd;
            *len = obj->size;
            ret = 0;
        }
    } else if (node)
        ret = -EACCES;
    drm_vma_offset_unlock_lookup(dev->vma_offset_manager);
    return ret;
}

/* any object (a driver's own: radeon's TTM objects in VRAM or GTT) behind
   an mmap offset, mapped for this process (the object's vmap: VRAM through
   the BAR, write-combining): 0 and *va, *len, or -errno. For a client in
   this process (host/gputest.c); one in another needs the bridge to map
   the memory there. The mapping stays while the object lives. */
int rainyday_gem_vmap(struct drm_file *file, struct drm_device *dev, unsigned long long offset, void **va, size_t *len)
{
    struct drm_vma_offset_node *node;
    struct drm_gem_object *obj = NULL;
    drm_vma_offset_lock_lookup(dev->vma_offset_manager);
    node = drm_vma_offset_exact_lookup_locked(dev->vma_offset_manager, offset >> PAGE_SHIFT, 1);
    if (node && drm_vma_node_is_allowed(node, file)) {
        obj = container_of(node, struct drm_gem_object, vma_node);
        drm_gem_object_get(obj);
    }
    drm_vma_offset_unlock_lookup(dev->vma_offset_manager);
    if (!obj)
        return node ? -EACCES : -EINVAL;
    struct iosys_map map;
    int ret = drm_gem_vmap_unlocked(obj, &map);
    if (!ret) {
        *va = map.is_iomem ? (void *)map.vaddr_iomem : map.vaddr;
        *len = obj->size;
    }
    drm_gem_object_put(obj);
    return ret;
}

/* PRIME without the kernel side's dma-bufs (drmhost answers it: the
   kernel's own dma-buf of the object's memory, given to the client):
   export: the object behind a handle, held (*objp, for import's later),
   and its memory: its memfd (*memfd, >= 0), or its vmap (*va: VRAM
   through the BAR, mapped here); 0, or -errno */
/* an export (PRIME, drmhost's way): the object (the lookup's reference)
   and, for a driver's own object, its mapping here */
struct rd_export {
    struct drm_gem_object *obj;
    struct iosys_map map;
};

int rainyday_gem_export(struct drm_file *file, u32 handle, void **xp, int *memfd, void **va, size_t *len)
{
    struct drm_gem_object *obj = drm_gem_object_lookup(file, handle);
    struct rd_export *x = obj ? kzalloc(sizeof *x, GFP_KERNEL) : NULL;
    if (!x) {
        if (obj)
            drm_gem_object_put(obj);
        return obj ? -ENOMEM : -ENOENT;
    }
    x->obj = obj;
    *len = obj->size;
    *memfd = -1;
    *va = NULL;
    if (obj->funcs == &rd_funcs)
        *memfd = to_rd(obj)->fd;
    else {
        int ret = drm_gem_vmap_unlocked(obj, &x->map);
        if (ret) {
            drm_gem_object_put(obj);
            kfree(x);
            return ret;
        }
        *va = x->map.is_iomem ? (void *)x->map.vaddr_iomem : x->map.vaddr;
    }
    *xp = x;
    return 0;
}

/* the export's last descriptor closed: its mapping and reference dropped */
void rainyday_gem_unexport(void *xp)
{
    struct rd_export *x = xp;
    if (!iosys_map_is_null(&x->map))
        drm_gem_vunmap_unlocked(x->obj, &x->map);
    drm_gem_object_put(x->obj);
    kfree(x);
}

/* import: a handle in this file for an object export gave */
int rainyday_gem_import(struct drm_file *file, void *xp, u32 *handle)
{
    return drm_gem_handle_create(file, ((struct rd_export *)xp)->obj, handle);
}
