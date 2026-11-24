/* nouveau (drivers/gpu): what nouveau takes from Linux that LinuxKPI and
   drm-kmod lack, included before each of its files (-include). Each is
   either Linux's constant or a no-op for a feature not used here (i2c
   client chips: thermal sensors, nv04 TV encoders; device links; the
   audio component; module parameters as sysctls) */
#ifndef RD_NOUVEAU_H
#define RD_NOUVEAU_H
#include <linux/types.h>
#include <linux/err.h>

#define PCI_VENDOR_ID_NVIDIA		0x10de
#define PCI_VENDOR_ID_NVIDIA_SGS	0x12d2
#define WQ_MAX_ACTIVE			512

/* a string parameter: the driver's default only (no sysctl here) */
#define LINUXKPI_PARAM_charp(name, var, perm) \
	extern const char LINUXKPI_PARAM_DESC(name)[]

/* mmu notifiers: none here (no HMM, no SVM) */
#define mmu_notifier_synchronize() do { } while (0)

/* device links (the GPU's to its HDA function): none here */
struct device;
struct device_link;
#define DL_FLAG_STATELESS	(1u << 0)
static inline struct device_link *device_link_add(struct device *consumer, struct device *supplier, u32 flags)
{ (void)consumer; (void)supplier; (void)flags; return NULL; }
static inline void device_link_del(struct device_link *link) { (void)link; }

/* the HDA audio component (the sound driver's link to the GPU's): no
   sound driver here (LinuxKPI's linux/component.h is empty) */
struct component_ops {
	int (*bind)(struct device *comp, struct device *master, void *master_data);
	void (*unbind)(struct device *comp, struct device *master, void *master_data);
};
static inline int component_add(struct device *dev, const struct component_ops *ops) { (void)dev; (void)ops; return 0; }
static inline void component_del(struct device *dev, const struct component_ops *ops) { (void)dev; (void)ops; }

/* i2c client chips: never instantiated here */
struct i2c_board_info {
	char type[20];
	unsigned short flags;
	unsigned short addr;
	void *platform_data;
	int irq;
};
#define I2C_BOARD_INFO(dev_type, dev_addr) .type = dev_type, .addr = (dev_addr)
struct i2c_adapter;
struct i2c_client;
static inline struct i2c_client *i2c_new_client_device(struct i2c_adapter *adap, const struct i2c_board_info *info)
{ (void)adap; (void)info; return ERR_PTR(-ENODEV); }
static inline void i2c_unregister_device(struct i2c_client *client) { (void)client; }
/* Linux's, as macros (expanded where used, after the file's own includes) */
#define unrcu_pointer(p)	(p)
#define TASK_SIZE		0x00007ffffffff000UL
#define schedule_hrtimeout(kt, mode) \
	((void)(mode), schedule_timeout(nsecs_to_jiffies(ktime_to_ns(*(kt))) + 1), 0)
/* (the lock taken first: a stronger order than Linux's, the same result) */
#define refcount_dec_and_mutex_lock(r, l) ({				\
	refcount_t *_r = (r); struct mutex *_l = (l); bool _last;	\
	mutex_lock(_l);							\
	_last = refcount_dec_and_test(_r);				\
	if (!_last)							\
		mutex_unlock(_l);					\
	_last; })
#define list_rotate_left(head) do {					\
	struct list_head *_h = (head);					\
	if (!list_empty(_h))						\
		list_move_tail(_h->next, _h);				\
} while (0)
/* the ROM: read through the gate's ROM region (pci_map_rom), no enable bit */
#define pci_enable_rom(pdev)	((void)(pdev), 0)
#define pci_disable_rom(pdev)	do { (void)(pdev); } while (0)

/* Tegra's (an SoC: the GPU there is on a platform bus, never here) */
#define IOMMU_READ		(1 << 0)
#define IOMMU_WRITE		(1 << 1)
#define iommu_map(dom, iova, pa, size, prot, gfp)	(-ENODEV)
#define iommu_unmap(dom, iova, size)			((size_t)0)
#define tegra_dev_iommu_get_stream_id(dev, id)		false
#define regulator_get_voltage(r)			(-ENODEV)
#define regulator_set_voltage(r, lo, hi)		(-ENODEV)

/* ELF (GSP firmware images), as Linux's linux/elf.h */
struct elf64_hdr {
	unsigned char e_ident[16];
	u16 e_type, e_machine;
	u32 e_version;
	u64 e_entry, e_phoff, e_shoff;
	u32 e_flags;
	u16 e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
};
struct elf64_shdr {
	u32 sh_name, sh_type;
	u64 sh_flags, sh_addr, sh_offset, sh_size;
	u32 sh_link, sh_info;
	u64 sh_addralign, sh_entsize;
};

/* i2c slave encoders (nv04-era TV-out chips): nouveau/encoder_slave.c */
struct drm_device;
struct drm_encoder;
struct drm_encoder_slave;
struct drm_connector;
struct drm_display_mode;
enum drm_connector_status;
int drm_i2c_encoder_init(struct drm_device *dev, struct drm_encoder_slave *encoder,
			 struct i2c_adapter *adap, const struct i2c_board_info *info);
void drm_i2c_encoder_destroy(struct drm_encoder *encoder);
void drm_i2c_encoder_dpms(struct drm_encoder *encoder, int mode);
bool drm_i2c_encoder_mode_fixup(struct drm_encoder *encoder, const struct drm_display_mode *mode,
				struct drm_display_mode *adjusted_mode);
void drm_i2c_encoder_prepare(struct drm_encoder *encoder);
void drm_i2c_encoder_commit(struct drm_encoder *encoder);
void drm_i2c_encoder_mode_set(struct drm_encoder *encoder, struct drm_display_mode *mode,
			      struct drm_display_mode *adjusted_mode);
enum drm_connector_status drm_i2c_encoder_detect(struct drm_encoder *encoder, struct drm_connector *connector);
void drm_i2c_encoder_save(struct drm_encoder *encoder);
void drm_i2c_encoder_restore(struct drm_encoder *encoder);

#include <linux/maple_tree.h>     /* (nouveau_uvmm.h has it from Linux's mm types) */
#endif
