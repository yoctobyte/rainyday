/* drivers/gpu/drm: the bridge's view into DRM, kernel side: a client's
   open file (FreeBSD's struct file, kept opaque here: LinuxKPI names its
   own struct file so; its f_data is LinuxKPI's linux_file, whose
   private_data is DRM's drm_file) to the memfd behind an mmap offset */
#include <linux/fs.h>
#include <drm/drm_device.h>
#include <drm/drm_file.h>

void *bsd_file_data(void *fp);
int rainyday_gem_memfd(struct drm_file *file, struct drm_device *dev, unsigned long long offset, int *fd, size_t *len);
int rainyday_gem_vmap(struct drm_file *file, struct drm_device *dev, unsigned long long offset, void **va, size_t *len);

/* 0 and *fd, *len (the object's whole memfd), or -errno */
int bsd_file_memfd(void *fp, unsigned long long offset, int *fd, size_t *len)
{
    struct linux_file *filp = bsd_file_data(fp);
    struct drm_file *priv = filp ? filp->private_data : NULL;
    if (!priv || !priv->minor)
        return -ENODEV;
    return rainyday_gem_memfd(priv, priv->minor->dev, offset, fd, len);
}

/* the object behind an mmap offset mapped here (any object: a driver's
   own, VRAM included): 0 and *va, *len, or -errno */
int bsd_file_vmap(void *fp, unsigned long long offset, void **va, size_t *len)
{
    struct linux_file *filp = bsd_file_data(fp);
    struct drm_file *priv = filp ? filp->private_data : NULL;
    if (!priv || !priv->minor)
        return -ENODEV;
    return rainyday_gem_vmap(priv, priv->minor->dev, offset, va, len);
}
