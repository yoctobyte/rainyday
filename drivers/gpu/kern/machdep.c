/* drivers/gpu/kern: the machine's and the console's leftovers. DELAY is
   a busy wait on the host's clock. No real-mode BIOS (vgapci's POST: a
   process does not run the video BIOS; the card is posted by the
   firmware). The framebuffer console (fbdev emulation's registration
   with vt): taken and ignored, for now (a /dev/fb0 from it is later
   work). The VM object paths LinuxKPI's cdev mmap takes: not here (the
   bridge maps memfds), a loud stop. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/rwlock.h>
#include <sys/proc.h>
#include <sys/malloc.h>
#include <sys/conf.h>
#include <sys/linker.h>
#include <sys/pctrie.h>
#include <vm/vm.h>
#include <vm/pmap.h>
#include <vm/vm_page.h>
#include <vm/vm_object.h>
#include <vm/vm_pager.h>
#include <compat/x86bios/x86bios.h>
#include <linux/fb.h>
#include <linux/debugfs.h>
#include <linux/err.h>
#include <sys/power.h>
#include "../host/hc.h"
#include "kern.h"

#define NOTHERE() panic("%s: not in a driver process", __func__)

void DELAY(int usec)
{
    long long end = hc_now_ns() + (long long)usec * 1000;
    while (hc_now_ns() < end)
        __asm__ __volatile__("pause");
}

int vm_guest;
u_int first_msi_irq, num_msi_irqs;
struct cdevsw pcicdev = { .d_version = D_VERSION, .d_name = "pci" };
caddr_t preload_search_by_type(const char *type) { (void)type; return NULL; }
/* the legacy shadow of the boot display's video BIOS (0xC0000, as vgapci
   asks for it): the host's copy of the ROM if it has one (GPU_ROM; after
   a UEFI boot there is no shadow), else none */
void *pmap_mapbios(vm_paddr_t pa, vm_size_t size)
{
    size_t len;
    const void *rom = hc_pci_rom(&len);
    if (pa != 0xC0000 || !rom || size > len)
        return NULL;
    return (void *)(uintptr_t)rom;
}

/* real mode: none */
void x86bios_init_regs(struct x86regs *regs) { memset(regs, 0, sizeof *regs); }
void x86bios_call(struct x86regs *regs, uint16_t seg, uint16_t off) { (void)regs; (void)seg; (void)off; }
uint32_t x86bios_get_intr(int intno) { (void)intno; return 0; }
void *x86bios_get_orm(uint32_t offset) { (void)offset; return NULL; }

/* the framebuffer console */
MALLOC_DEFINE(M_LKPI_FB, "lkpifb", "LinuxKPI framebuffer");

struct linux_fb_info *framebuffer_alloc(size_t size, struct device *dev)
{
    struct linux_fb_info *info = malloc(sizeof *info + size, M_LKPI_FB, M_WAITOK | M_ZERO);
    if (size)
        info->par = info + 1;
    info->device = dev;
    return info;
}

void framebuffer_release(struct linux_fb_info *info) { free(info, M_LKPI_FB); }
/* the driver's fbdev (DRM's fbdev emulation): its buffer becomes the
   kernel's console when the server hands it over (host/drmhost.c,
   DRIHOST_CONSOLE), as FreeBSD's vt takes it */
static struct linux_fb_info *console_fb;

int linux_register_framebuffer(struct linux_fb_info *fb_info)
{
    if (!console_fb)
        console_fb = fb_info;
    return 0;
}

int linux_unregister_framebuffer(struct linux_fb_info *fb_info)
{
    if (console_fb == fb_info)
        console_fb = NULL;
    return 0;
}

/* the console buffer: its bus address and format; 0, or -1 (none) */
int bsd_console_fb(unsigned long long *pa, unsigned *w, unsigned *h, unsigned *pitch, unsigned *bpp)
{
    struct linux_fb_info *f = console_fb;
    if (!f || !f->fix.smem_start)
        return -1;
    *pa = f->fix.smem_start;
    *w = f->var.xres, *h = f->var.yres;
    *pitch = f->fix.line_length;
    *bpp = f->var.bits_per_pixel;
    return 0;
}

/* its mapping here (the driver's: VRAM through the BAR), or NULL */
void *bsd_console_va(void)
{
    struct linux_fb_info *f = console_fb;
    return f ? (void *)f->screen_base : NULL;
}

/* show it: the fbdev's mode set again (FreeBSD's vt_kms_postswitch) */
void bsd_console_show(void)
{
    struct linux_fb_info *f = console_fb;
    if (f && f->fbops && f->fbops->fb_set_par)
        f->fbops->fb_set_par(f);
}
void vt_freeze_main_vd(unsigned long base, unsigned long size) { (void)base; (void)size; }
void vt_unfreeze_main_vd(void) {}

/* the fbdev console's drawing (the cfb_* and fb_io ops a driver's fbdev
   names): no console draws here, so nothing to draw; reads and writes of
   /dev/fb are not offered */
void cfb_fillrect(struct linux_fb_info *info, const struct fb_fillrect *rect) { (void)info; (void)rect; }
void cfb_copyarea(struct linux_fb_info *info, const struct fb_copyarea *area) { (void)info; (void)area; }
void cfb_imageblit(struct linux_fb_info *info, const struct fb_image *image) { (void)info; (void)image; }
ssize_t fb_io_read(struct linux_fb_info *info, char *buf, size_t count, loff_t *ppos)
{
    (void)info; (void)buf; (void)count; (void)ppos;
    return -ENODEV;
}
ssize_t fb_io_write(struct linux_fb_info *info, const char *buf, size_t count, loff_t *ppos)
{
    (void)info; (void)buf; (void)count; (void)ppos;
    return -ENODEV;
}

/* the machine: booted by UEFI (Rainyday's PCs are; it only steers where a
   driver looks for firmware tables, which are not here either way); full
   power, no profile switching */
bool efi_boot = true;
int power_profile_get_state(void) { return POWER_PROFILE_PERFORMANCE; }

/* debugfs: none (Linux's answer without it: an error pointer, which every
   caller ignores) */
struct dentry *debugfs_create_dir(const char *name, struct dentry *parent)
{
    (void)name; (void)parent;
    return ERR_PTR(-ENODEV);
}
void debugfs_remove(struct dentry *dentry) { (void)dentry; }
void debugfs_create_atomic_t(const char *name, umode_t mode, struct dentry *parent, atomic_t *value)
{
    (void)name; (void)mode; (void)parent; (void)value;
}
struct dentry *debugfs_create_file(const char *name, umode_t mode, struct dentry *parent, void *data,
                                   const struct file_operations *fops)
{
    (void)name; (void)mode; (void)parent; (void)data; (void)fops;
    return ERR_PTR(-ENODEV);
}
struct dentry *debugfs_create_file_unsafe(const char *name, umode_t mode, struct dentry *parent, void *data,
                                          const struct file_operations *fops)
{
    return debugfs_create_file(name, mode, parent, data, fops);
}
void debugfs_create_bool(const char *name, umode_t mode, struct dentry *parent, bool *value)
{
    (void)name; (void)mode; (void)parent; (void)value;
}
struct dentry *debugfs_create_file_size(const char *name, umode_t mode, struct dentry *parent, void *data,
                                       const struct file_operations *fops, loff_t file_size)
{
    (void)file_size;
    return debugfs_create_file(name, mode, parent, data, fops);
}
struct dentry *debugfs_create_blob(const char *name, umode_t mode, struct dentry *parent,
                                   struct debugfs_blob_wrapper *value)
{
    (void)value;
    return debugfs_create_file(name, mode, parent, NULL, NULL);
}
#define DEBUGFS_NUM(fn, t) \
    void fn(const char *name, umode_t mode, struct dentry *parent, t *value) \
    { (void)name; (void)mode; (void)parent; (void)value; }
DEBUGFS_NUM(debugfs_create_u8, uint8_t)
DEBUGFS_NUM(debugfs_create_u16, uint16_t)
DEBUGFS_NUM(debugfs_create_u32, uint32_t)
DEBUGFS_NUM(debugfs_create_u64, uint64_t)
DEBUGFS_NUM(debugfs_create_x8, uint8_t)
DEBUGFS_NUM(debugfs_create_x16, uint16_t)
DEBUGFS_NUM(debugfs_create_x32, uint32_t)
DEBUGFS_NUM(debugfs_create_x64, uint64_t)
DEBUGFS_NUM(debugfs_create_ulong, unsigned long)
DEBUGFS_NUM(debugfs_create_str, char *)

/* FreeBSD's: the machine's cores (amdgpu's Van Gogh asks), the loader's
   metadata (none: no loader here), a power-off a driver asks for when
   overheating (orderly_poweroff: said, not done; the machine's owner is
   the kernel's) */
int mp_ncores = 1;
caddr_t preload_kmdp;
/* request_module's (nouveau asks for i2c sensor chips' modules): no
   modules here, everything a driver has is linked in */
int kern_kldload(struct thread *td, const char *file, int *fileid)
{
    (void)td; (void)file; (void)fileid;
    return ENOENT;
}
void shutdown_nice(int howto)
{
    printf("gpu: the driver asks for a power-off (%#x): not done here\n", howto);
}

/* i915's gt/intel_gt_debugfs.c, which drm-kmod builds only with debugfs */
void intel_gt_debugfs_register(void *gt) { (void)gt; }
void intel_gt_debugfs_register_files(struct dentry *root, const void *files, unsigned long count, void *data)
{
    (void)root; (void)files; (void)count; (void)data;
}

/* VM objects and their pagers: not here */
vm_object_t cdev_pager_allocate(void *handle, enum obj_type tp, const struct cdev_pager_ops *ops, vm_ooffset_t size,
                                vm_prot_t prot, vm_ooffset_t foff, struct ucred *cred)
{
    (void)handle; (void)tp; (void)ops; (void)size; (void)prot; (void)foff; (void)cred;
    NOTHERE();
}
vm_object_t cdev_pager_lookup(void *handle) { (void)handle; return NULL; }
void cdev_mgtdev_pager_free_pages(vm_object_t object) { (void)object; NOTHERE(); }
vm_page_t vm_page_grab_iter(vm_object_t object, vm_pindex_t pindex, int allocflags, struct pctrie_iter *pages)
{
    (void)object; (void)pindex; (void)allocflags; (void)pages;
    NOTHERE();
}
int vm_page_grab_valid(vm_page_t *mp, vm_object_t object, vm_pindex_t pindex, int allocflags)
{
    (void)mp; (void)object; (void)pindex; (void)allocflags;
    NOTHERE();
}
void vm_page_iter_init(struct pctrie_iter *it, vm_object_t object) { (void)it; (void)object; NOTHERE(); }
int vm_page_iter_insert(vm_page_t m, vm_object_t object, vm_pindex_t pindex, struct pctrie_iter *it)
{
    (void)m; (void)object; (void)pindex; (void)it;
    NOTHERE();
}
void vm_page_iter_limit_init(struct pctrie_iter *it, vm_object_t object, vm_pindex_t limit)
{
    (void)it; (void)object; (void)limit;
    NOTHERE();
}
bool vm_page_remove(vm_page_t m) { (void)m; NOTHERE(); }
void vm_page_replace(vm_page_t mnew, vm_object_t object, vm_pindex_t pindex, vm_page_t mold)
{
    (void)mnew; (void)object; (void)pindex; (void)mold;
    NOTHERE();
}

/* vnode ops LinuxKPI names (a file's stat): no vnodes here, so never
   called; the descriptors only need to exist */
struct vnodeop_desc vop_getattr_desc, vop_stat_desc, vop_unlock_desc;
