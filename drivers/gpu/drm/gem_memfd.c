/* drivers/gpu/drm: Linux's GEM shmem helper, as much of it as the drivers
   that use it call (DRM_GEM_SHMEM_DRIVER_OPS: dumb buffers; their vmap for
   the shadow-plane copy; virtio-gpu's objects, which the device reads and
   writes), on memfds instead of shmem files. An object's memory is a memfd,
   mapped here for the driver's own CPU access (vmap is that mapping); a
   client maps the same memfd, which the bridge hands it for the object's
   mmap offset (rainyday_gem_memfd). For a device that reaches the object
   itself (drm_gem_shmem_get_pages_sgt: virtio-gpu's resource backing) the
   same mapping is given to the device through the gate (hc_dma_map_user:
   with an IOMMU one range of bus addresses, without one the pages' own),
   and the scatterlist carries those bus addresses. Ours (Linux's
   drm_gem_shmem_helper.c is the interface, not the code).

   A driver may make the object itself (drm_driver.gem_create_object: a
   larger struct with the shmem object first, its own funcs): what this
   file keeps of an object (its memfd, its device mapping) is a record
   beside it, found by the object (rd_mem_of). */
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/mm.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/scatterlist.h>
#include <linux/dma-buf.h>
#include <drm/drm_device.h>
#include <drm/drm_drv.h>
#include <drm/drm_file.h>
#include <drm/drm_gem.h>
#include <drm/drm_gem_shmem_helper.h>
#include <drm/drm_fbdev_shmem.h>
#include <drm/drm_fb_helper.h>
#include <drm/drm_client.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_vma_manager.h>
#include <drm/drm_print.h>
#include <linux/fs.h>
#include <linux/string.h>
#include "../host/hc.h"

struct rd_mem {
    struct list_head link;
    struct drm_gem_object *obj;
    int fd;                             /* the memfd */
    unsigned long long *bus;            /* each page's bus address once the device has it */
};

#define RD_HASH 256
static struct list_head rd_hash[RD_HASH];
static DEFINE_MUTEX(rd_lock);

static struct list_head *rd_bucket(const struct drm_gem_object *obj)
{
    static int ready;
    if (!ready) {
        for (int i = 0; i < RD_HASH; i++)
            INIT_LIST_HEAD(&rd_hash[i]);
        ready = 1;
    }
    return &rd_hash[((unsigned long)obj >> 6) % RD_HASH];
}

/* this file's record of obj; NULL: not one of ours */
static struct rd_mem *rd_mem_of(const struct drm_gem_object *obj)
{
    struct rd_mem *m, *r = NULL;
    mutex_lock(&rd_lock);
    list_for_each_entry(m, rd_bucket(obj), link)
        if (m->obj == obj) {
            r = m;
            break;
        }
    mutex_unlock(&rd_lock);
    return r;
}

static void rd_free(struct drm_gem_object *obj)
{
    drm_gem_shmem_free(to_drm_gem_shmem_obj(obj));
}

static int rd_vmap(struct drm_gem_object *obj, struct iosys_map *map)
{
    return drm_gem_shmem_vmap(to_drm_gem_shmem_obj(obj), map);
}

static void rd_vunmap(struct drm_gem_object *obj, struct iosys_map *map)
{
    drm_gem_shmem_vunmap(to_drm_gem_shmem_obj(obj), map);
}

static const struct drm_gem_object_funcs rd_funcs = {
    .free = rd_free,
    .vmap = rd_vmap,
    .vunmap = rd_vunmap,
};

struct drm_gem_shmem_object *drm_gem_shmem_create(struct drm_device *dev, size_t size)
{
    struct drm_gem_shmem_object *shmem;
    struct drm_gem_object *obj;
    struct rd_mem *m;
    int ret;

    size = PAGE_ALIGN(size);
    if (!size)
        return ERR_PTR(-EINVAL);
    if (dev->driver->gem_create_object) {       /* the driver's own (above) */
        obj = dev->driver->gem_create_object(dev, size);
        if (IS_ERR(obj))
            return ERR_CAST(obj);
        shmem = to_drm_gem_shmem_obj(obj);
    } else {
        shmem = kzalloc(sizeof *shmem, GFP_KERNEL);
        if (!shmem)
            return ERR_PTR(-ENOMEM);
        obj = &shmem->base;
    }
    if (!obj->funcs)
        obj->funcs = &rd_funcs;
    m = kzalloc(sizeof *m, GFP_KERNEL);
    if (!m) {
        kfree(shmem);
        return ERR_PTR(-ENOMEM);
    }
    drm_gem_private_object_init(dev, obj, size);
    m->obj = obj;
    m->fd = hc_memfd(size, &shmem->vaddr);
    if (m->fd < 0) {
        drm_gem_object_release(obj);
        kfree(m);
        kfree(shmem);
        return ERR_PTR(-ENOMEM);
    }
    ret = drm_gem_create_mmap_offset(obj);
    if (ret) {
        hc_memfd_free(m->fd, shmem->vaddr, size);
        drm_gem_object_release(obj);
        kfree(m);
        kfree(shmem);
        return ERR_PTR(ret);
    }
    mutex_lock(&rd_lock);
    list_add(&m->link, rd_bucket(obj));
    mutex_unlock(&rd_lock);
    return shmem;
}

/* the object's end: its device mapping, its memfd, the object (Linux's
   frees the struct too: shmem is the start of the driver's own) */
void drm_gem_shmem_free(struct drm_gem_shmem_object *shmem)
{
    struct drm_gem_object *obj = &shmem->base;
    struct rd_mem *m = rd_mem_of(obj);

    if (m) {
        mutex_lock(&rd_lock);
        list_del(&m->link);
        mutex_unlock(&rd_lock);
    }
    if (shmem->sgt) {
        sg_free_table(shmem->sgt);
        kfree(shmem->sgt);
        shmem->sgt = NULL;
    }
    if (m && m->bus) {
        hc_dma_unmap_user(shmem->vaddr, obj->size, m->bus[0]);
        kfree(m->bus);
    }
    drm_gem_free_mmap_offset(obj);
    drm_gem_object_release(obj);
    if (m) {
        hc_memfd_free(m->fd, shmem->vaddr, obj->size);
        kfree(m);
    }
    kfree(shmem);
}

/* the memory is mapped here for the object's life: vmap is that mapping */
int drm_gem_shmem_vmap(struct drm_gem_shmem_object *shmem, struct iosys_map *map)
{
    iosys_map_set_vaddr(map, shmem->vaddr);
    return 0;
}

void drm_gem_shmem_vunmap(struct drm_gem_shmem_object *shmem, struct iosys_map *map)
{
    (void)shmem;
    (void)map;
}

/* memfd pages stay where they are: pinning is nothing to do */
int drm_gem_shmem_pin_locked(struct drm_gem_shmem_object *shmem)
{
    (void)shmem;
    return 0;
}

void drm_gem_shmem_unpin_locked(struct drm_gem_shmem_object *shmem)
{
    (void)shmem;
}

int drm_gem_shmem_pin(struct drm_gem_shmem_object *shmem) { return drm_gem_shmem_pin_locked(shmem); }
void drm_gem_shmem_unpin(struct drm_gem_shmem_object *shmem) { drm_gem_shmem_unpin_locked(shmem); }

void drm_gem_shmem_print_info(const struct drm_gem_shmem_object *shmem, struct drm_printer *p, unsigned int indent)
{
    drm_printf_indent(p, indent, "vaddr=%p\n", shmem->vaddr);
}

/* a client's mmap goes through the bridge (the object's memfd, mapped in
   the client: rainyday_gem_memfd), never through here */
int drm_gem_shmem_mmap(struct drm_gem_shmem_object *shmem, struct vm_area_struct *vma)
{
    (void)shmem;
    (void)vma;
    return -EOPNOTSUPP;
}

const struct vm_operations_struct drm_gem_shmem_vm_ops = { 0 };

/* the object's pages as the device sees them: one scatterlist entry per
   run of pages whose bus addresses follow on (with an IOMMU, one entry),
   the bus address its DMA address. Made once, kept with the object. */
struct sg_table *drm_gem_shmem_get_pages_sgt(struct drm_gem_shmem_object *shmem)
{
    struct drm_gem_object *obj = &shmem->base;
    struct rd_mem *m = rd_mem_of(obj);
    size_t pages = obj->size >> PAGE_SHIFT, runs = 0, i, r;
    struct sg_table *sgt;
    struct scatterlist *sg;

    if (shmem->sgt)
        return shmem->sgt;
    if (!m)
        return ERR_PTR(-EINVAL);
    if (!m->bus) {
        unsigned long long *bus = kcalloc(pages, sizeof *bus, GFP_KERNEL);
        if (!bus)
            return ERR_PTR(-ENOMEM);
        if (hc_dma_map_user(shmem->vaddr, obj->size, bus) < 0) {
            kfree(bus);
            pr_err("gem: an object's memory could not be given to the device\n");
            return ERR_PTR(-ENOMEM);
        }
        m->bus = bus;
    }
    for (i = 0; i < pages; i++)
        if (i == 0 || m->bus[i] != m->bus[i - 1] + PAGE_SIZE)
            runs++;
    sgt = kzalloc(sizeof *sgt, GFP_KERNEL);
    if (!sgt)
        return ERR_PTR(-ENOMEM);
    if (sg_alloc_table(sgt, runs, GFP_KERNEL)) {
        kfree(sgt);
        return ERR_PTR(-ENOMEM);
    }
    sg = sgt->sgl;
    for (i = 0; i < pages; i = r) {
        for (r = i + 1; r < pages && m->bus[r] == m->bus[r - 1] + PAGE_SIZE; r++)
            ;
        sg->offset = 0;
        sg->length = (r - i) << PAGE_SHIFT;
        sg_dma_address(sg) = m->bus[i];
        sg_dma_len(sg) = (r - i) << PAGE_SHIFT;
        sg = sg_next(sg);
    }
    sgt->nents = runs;
    shmem->sgt = sgt;
    return sgt;
}

/* a scatterlist of pages for an importer (PRIME): none here (drmhost's
   PRIME passes the memfd itself) */
struct sg_table *drm_gem_shmem_get_sg_table(struct drm_gem_shmem_object *shmem)
{
    (void)shmem;
    return ERR_PTR(-EOPNOTSUPP);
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

/* the fbdev emulation's buffer, as Linux's drm_fbdev_shmem.c makes it (a
   client framebuffer, vmapped), without its deferred I/O: nobody maps the
   fbdev here. It is the kernel's console buffer (a memfd, which the kernel
   maps and draws on: drmhost's DRIHOST_CONSOLE), shown when drmhost says
   it changed (bsd_console_flush: the damage handler, as deferred I/O
   would). */
static struct drm_fb_helper *con_helper;
static int con_fd = -1;                 /* its memory: a memfd (the object's, or a TTM fbdev's shadow) */

/* the fbdev whose buffer (in fd, from offset 0) is the console's
   (drm/fbdev_ttm.c's too); NULL: none */
void rainyday_console_set(struct drm_fb_helper *fb_helper, int fd)
{
    con_helper = fb_helper;
    con_fd = fd;
}

static int rd_fbdev_dirty(struct drm_fb_helper *helper, struct drm_clip_rect *clip)
{
    if (!(clip->x1 < clip->x2 && clip->y1 < clip->y2))
        return 0;
    if (helper->fb->funcs->dirty)
        return helper->fb->funcs->dirty(helper->fb, NULL, 0, 0, clip, 1);
    return 0;
}

static const struct drm_fb_helper_funcs rd_fbdev_helper_funcs = {
    .fb_dirty = rd_fbdev_dirty,
};

static void rd_fbdev_destroy(struct fb_info *info)
{
    struct drm_fb_helper *fb_helper = info->par;
    if (con_helper == fb_helper)
        rainyday_console_set(NULL, -1);
    if (!fb_helper->dev)
        return;
    drm_fb_helper_fini(fb_helper);
    drm_client_buffer_vunmap(fb_helper->buffer);
    drm_client_framebuffer_delete(fb_helper->buffer);
    drm_client_release(&fb_helper->client);
    drm_fb_helper_unprepare(fb_helper);
    kfree(fb_helper);
}

static const struct fb_ops rd_fbdev_ops = {
    .owner = THIS_MODULE,
    DRM_FB_HELPER_DEFAULT_OPS,
    .fb_destroy = rd_fbdev_destroy,
};

int drm_fbdev_shmem_driver_fbdev_probe(struct drm_fb_helper *fb_helper, struct drm_fb_helper_surface_size *sizes)
{
    struct drm_client_dev *client = &fb_helper->client;
    struct drm_device *dev = fb_helper->dev;
    u32 format = drm_driver_legacy_fb_format(dev, sizes->surface_bpp, sizes->surface_depth);
    struct drm_client_buffer *buffer = drm_client_framebuffer_create(client, sizes->surface_width,
                                                                     sizes->surface_height, format);
    struct iosys_map map;
    struct fb_info *info;
    int ret;
    if (IS_ERR(buffer))
        return PTR_ERR(buffer);
    ret = drm_client_buffer_vmap(buffer, &map);
    if (ret || map.is_iomem) {
        drm_client_framebuffer_delete(buffer);
        return ret ? ret : -ENODEV;
    }
    fb_helper->funcs = &rd_fbdev_helper_funcs;
    fb_helper->buffer = buffer;
    fb_helper->fb = buffer->fb;
    info = drm_fb_helper_alloc_info(fb_helper);
    if (IS_ERR(info)) {
        fb_helper->fb = NULL;
        fb_helper->buffer = NULL;
        drm_client_buffer_vunmap(buffer);
        drm_client_framebuffer_delete(buffer);
        return PTR_ERR(info);
    }
    drm_fb_helper_fill_info(info, fb_helper, sizes);
    info->fbops = &rd_fbdev_ops;
    info->flags |= FBINFO_VIRTFB | FBINFO_READS_FAST;
    info->screen_size = sizes->surface_height * buffer->fb->pitches[0];
    info->screen_buffer = map.vaddr;
    info->fix.smem_len = info->screen_size;
    rainyday_console_set(fb_helper, rd_mem_of(buffer->gem) ? rd_mem_of(buffer->gem)->fd : -1);
    return 0;
}

/* the console buffer when it is one of these: its memfd and format; 0, or
   -1 (none) */
int bsd_console_mem(int *fd, unsigned *w, unsigned *h, unsigned *pitch, unsigned *bpp)
{
    struct drm_fb_helper *fh = con_helper;
    if (!fh || !fh->buffer || !fh->fb || con_fd < 0)
        return -1;
    *fd = con_fd;
    *w = fh->fb->width;
    *h = fh->fb->height;
    *pitch = fh->fb->pitches[0];
    *bpp = fh->fb->format->cpp[0] * 8;
    return 0;
}

/* the kernel drew on it: shown (the whole of it: the driver's damage
   handler copies it out, as deferred I/O would) */
void bsd_console_flush(void)
{
    struct drm_fb_helper *fh = con_helper;
    if (fh && fh->info && fh->fb)
        drm_fb_helper_damage_area(fh->info, 0, 0, fh->fb->width, fh->fb->height);
}

/* the bridge's: the memfd behind a client's mmap offset (the byte offset
   DRM_IOCTL_MODE_MAP_DUMB gave it) in file's objects. 0 and *fd, *len, or
   -errno. The object is not held: the bridge passes the fd on at once. */
/* i915's mmap offsets are its own (struct i915_mmap_offset: the node, then
   the object, whose GEM object comes first; then the mapping's type), not
   the GEM object's node: the object found so. Its type: GTT (0, through the
   aperture, detiled) is not served; WC, WB, UC and FIXED all get the
   object's memory as it is, write-back (i915 here runs on LLC parts, whose
   GPU snoops the CPU's caches). */
struct rd_i915_mmo {
    struct drm_vma_offset_node vma_node;
    struct drm_gem_object *obj;
    int mmap_type;
};

int bsd_anon_memfd(vm_object_t object, int *fd, size_t *len);   /* (kern/vm.c) */

static struct drm_gem_object *rd_obj_of(struct drm_device *dev, struct drm_vma_offset_node *node, int *refuse)
{
    *refuse = 0;
    if (dev->driver->name && strcmp(dev->driver->name, "i915") == 0) {
        struct rd_i915_mmo *mmo = container_of(node, struct rd_i915_mmo, vma_node);
        *refuse = mmo->mmap_type == 0;
        return mmo->obj;
    }
    return container_of(node, struct drm_gem_object, vma_node);
}

int rainyday_gem_memfd(struct drm_file *file, struct drm_device *dev, unsigned long long offset, int *fd, size_t *len)
{
    struct drm_vma_offset_node *node;
    int ret = -EINVAL, refuse;
    drm_vma_offset_lock_lookup(dev->vma_offset_manager);
    node = drm_vma_offset_exact_lookup_locked(dev->vma_offset_manager, offset >> PAGE_SHIFT, 1);
    if (node && drm_vma_node_is_allowed(node, file)) {
        struct drm_gem_object *obj = rd_obj_of(dev, node, &refuse);
        struct rd_mem *m = obj ? rd_mem_of(obj) : NULL;
        if (m) {
            *fd = m->fd;
            *len = obj->size;
            ret = 0;
        } else if (obj && !refuse && obj->filp && obj->filp->f_shmem &&   /* (a shmem file's object: kern/vm.c's memfd) */
                   bsd_anon_memfd(obj->filp->f_shmem, fd, len) == 0 && *len >= obj->size) {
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
    int refuse = 0;
    drm_vma_offset_lock_lookup(dev->vma_offset_manager);
    node = drm_vma_offset_exact_lookup_locked(dev->vma_offset_manager, offset >> PAGE_SHIFT, 1);
    if (node && drm_vma_node_is_allowed(node, file)) {
        obj = rd_obj_of(dev, node, &refuse);
        if (refuse)
            obj = NULL;
        if (obj)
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
    size_t flen;
    if (rd_mem_of(obj))
        *memfd = rd_mem_of(obj)->fd;
    else if (obj->filp && obj->filp->f_shmem &&         /* (a shmem file's object, i915's: kern/vm.c's memfd) */
             bsd_anon_memfd(obj->filp->f_shmem, memfd, &flen) == 0 && flen >= obj->size)
        ;
    else {
        *memfd = -1;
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
