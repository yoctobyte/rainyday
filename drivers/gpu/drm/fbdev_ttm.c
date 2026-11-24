/* drivers/gpu/drm: the fbdev emulation of TTM drivers (amdgpu, nouveau),
   drm-kmod's drm_fbdev_ttm.c (MIT) with its shadow buffer in a memfd:
   the kernel's console is drawn there (drmhost's DRIHOST_CONSOLE), and
   copied to the driver's buffer object when drmhost says it changed
   (bsd_console_flush, the damage handler). No deferred I/O: nobody maps
   the fbdev here. */
#include <linux/kernel.h>
#include <linux/slab.h>
#include <drm/drm_drv.h>
#include <drm/drm_fb_helper.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_client.h>
#include <drm/drm_gem.h>
#include <drm/drm_print.h>
#include <drm/drm_fbdev_ttm.h>
#include "../host/hc.h"

void rainyday_console_set(struct drm_fb_helper *fb_helper, int fd);

static void rd_ttm_destroy(struct fb_info *info)
{
    struct drm_fb_helper *fb_helper = info->par;
    if (!fb_helper->dev)
        return;
    rainyday_console_set(NULL, -1);
    drm_fb_helper_fini(fb_helper);
    drm_client_framebuffer_delete(fb_helper->buffer);
    drm_client_release(&fb_helper->client);
    drm_fb_helper_unprepare(fb_helper);
    kfree(fb_helper);
}

static const struct fb_ops rd_ttm_fb_ops = {
    .owner = THIS_MODULE,
    DRM_FB_HELPER_DEFAULT_OPS,
    .fb_destroy = rd_ttm_destroy,
};

static void rd_ttm_blit(struct drm_fb_helper *fb_helper, struct drm_clip_rect *clip, struct iosys_map *dst)
{
    struct drm_framebuffer *fb = fb_helper->fb;
    size_t offset = clip->y1 * fb->pitches[0] + clip->x1 * fb->format->cpp[0];
    size_t len = (clip->x2 - clip->x1) * fb->format->cpp[0];
    const char *src = (const char *)fb_helper->info->screen_buffer + offset;
    iosys_map_incr(dst, offset);
    for (unsigned y = clip->y1; y < clip->y2; y++) {
        iosys_map_memcpy_to(dst, 0, src, len);
        iosys_map_incr(dst, fb->pitches[0]);
        src += fb->pitches[0];
    }
}

static int rd_ttm_dirty(struct drm_fb_helper *helper, struct drm_clip_rect *clip)
{
    struct iosys_map map, dst;
    int ret;
    if (!(clip->x1 < clip->x2 && clip->y1 < clip->y2))
        return 0;
    mutex_lock(&helper->lock);
    ret = drm_client_buffer_vmap_local(helper->buffer, &map);
    if (!ret) {
        dst = map;
        rd_ttm_blit(helper, clip, &dst);
        drm_client_buffer_vunmap_local(helper->buffer);
    }
    mutex_unlock(&helper->lock);
    if (ret)
        return ret;
    if (helper->fb->funcs->dirty)
        return helper->fb->funcs->dirty(helper->fb, NULL, 0, 0, clip, 1);
    return 0;
}

static const struct drm_fb_helper_funcs rd_ttm_helper_funcs = {
    .fb_dirty = rd_ttm_dirty,
};

int drm_fbdev_ttm_driver_fbdev_probe(struct drm_fb_helper *fb_helper, struct drm_fb_helper_surface_size *sizes)
{
    struct drm_client_dev *client = &fb_helper->client;
    struct drm_device *dev = fb_helper->dev;
    u32 format = drm_driver_legacy_fb_format(dev, sizes->surface_bpp, sizes->surface_depth);
    struct drm_client_buffer *buffer = drm_client_framebuffer_create(client, sizes->surface_width,
                                                                     sizes->surface_height, format);
    struct fb_info *info;
    void *shadow;
    size_t len;
    int fd;
    if (IS_ERR(buffer))
        return PTR_ERR(buffer);
    fb_helper->funcs = &rd_ttm_helper_funcs;
    fb_helper->buffer = buffer;
    fb_helper->fb = buffer->fb;
    len = PAGE_ALIGN(buffer->gem->size);
    fd = hc_memfd(len, &shadow);
    if (fd < 0)
        goto fail;
    info = drm_fb_helper_alloc_info(fb_helper);
    if (IS_ERR(info)) {
        hc_memfd_free(fd, shadow, len);
        goto fail;
    }
    drm_fb_helper_fill_info(info, fb_helper, sizes);
    info->fbops = &rd_ttm_fb_ops;
    info->flags |= FBINFO_VIRTFB | FBINFO_READS_FAST;
    info->screen_buffer = shadow;
    info->fix.smem_len = len;
    info->fix.smem_start = 0;           /* (in memory: the console goes there by its memfd) */
    rainyday_console_set(fb_helper, fd);
    return 0;
fail:
    fb_helper->fb = NULL;
    fb_helper->buffer = NULL;
    drm_client_framebuffer_delete(buffer);
    return -ENOMEM;
}
