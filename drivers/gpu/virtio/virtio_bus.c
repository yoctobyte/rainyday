/* SPDX-License-Identifier: GPL-2.0-only */
/* drivers/gpu/virtio: the virtio bus, for one driver process. Linux's
   drivers/virtio/virtio.c without its driver model (bus_type, device_add,
   OF nodes, sysfs attributes, the device index allocator), which LinuxKPI
   lacks: a device registered by the transport (virtio_pci) and a driver
   registered by its module are matched here, by the driver's id table, and
   probed as Linux probes them: ACKNOWLEDGE, DRIVER, the features both
   offer (the transport's own kept), FEATURES_OK, the driver's probe,
   DRIVER_OK. The functions and their order are Linux's (GPL-2.0-only, as
   that file); the matching and the device's setup are ours.

   The virtio device shares its PCI function's FreeBSD device (bsddev) and
   DMA state (dma_priv): it is that function, seen through the transport,
   and the DMA API's maps belong to the gate's device either way. */
#include <linux/virtio.h>
#include <linux/spinlock.h>
#include <linux/virtio_config.h>
#include <linux/module.h>
#include <linux/device.h>
#include <linux/list.h>
#include <linux/mutex.h>

static LIST_HEAD(virtio_devices);
static LIST_HEAD(virtio_drivers);
static DEFINE_MUTEX(virtio_bus_lock);
static unsigned int virtio_next_index;

struct rd_virtio_drv {
	struct list_head link;
	struct virtio_driver *drv;
};

struct rd_virtio_dev {
	struct list_head link;
	struct virtio_device *dev;
};

void virtio_check_driver_offered_feature(const struct virtio_device *vdev,
					 unsigned int fbit)
{
	unsigned int i;
	struct virtio_driver *drv = drv_to_virtio(vdev->dev.driver);

	for (i = 0; i < drv->feature_table_size; i++)
		if (drv->feature_table[i] == fbit)
			return;

	if (drv->feature_table_legacy) {
		for (i = 0; i < drv->feature_table_size_legacy; i++)
			if (drv->feature_table_legacy[i] == fbit)
				return;
	}

	BUG();
}

static void __virtio_config_changed(struct virtio_device *dev)
{
	struct virtio_driver *drv = dev->dev.driver ? drv_to_virtio(dev->dev.driver) : NULL;

	if (!dev->config_core_enabled || dev->config_driver_disabled)
		dev->config_change_pending = true;
	else if (drv && drv->config_changed) {
		drv->config_changed(dev);
		dev->config_change_pending = false;
	}
}

void virtio_config_changed(struct virtio_device *dev)
{
	unsigned long flags;

	spin_lock_irqsave(&dev->config_lock, flags);
	__virtio_config_changed(dev);
	spin_unlock_irqrestore(&dev->config_lock, flags);
}

void virtio_config_driver_disable(struct virtio_device *dev)
{
	spin_lock_irq(&dev->config_lock);
	dev->config_driver_disabled = true;
	spin_unlock_irq(&dev->config_lock);
}

void virtio_config_driver_enable(struct virtio_device *dev)
{
	spin_lock_irq(&dev->config_lock);
	dev->config_driver_disabled = false;
	if (dev->config_change_pending)
		__virtio_config_changed(dev);
	spin_unlock_irq(&dev->config_lock);
}

static void virtio_config_core_disable(struct virtio_device *dev)
{
	spin_lock_irq(&dev->config_lock);
	dev->config_core_enabled = false;
	spin_unlock_irq(&dev->config_lock);
}

static void virtio_config_core_enable(struct virtio_device *dev)
{
	spin_lock_irq(&dev->config_lock);
	dev->config_core_enabled = true;
	if (dev->config_change_pending)
		__virtio_config_changed(dev);
	spin_unlock_irq(&dev->config_lock);
}

void virtio_add_status(struct virtio_device *dev, unsigned int status)
{
	might_sleep();
	dev->config->set_status(dev, dev->config->get_status(dev) | status);
}

/* Do some validation, then set FEATURES_OK. (Linux's first check, for
   platforms that demand ACCESS_PLATFORM (virtio_check_mem_acc_cb), is not
   needed: the DMA API is used always here, rd-virtio.h.) */
static int virtio_features_ok(struct virtio_device *dev)
{
	unsigned int status;

	might_sleep();

	if (!virtio_has_feature(dev, VIRTIO_F_VERSION_1))
		return 0;

	virtio_add_status(dev, VIRTIO_CONFIG_S_FEATURES_OK);
	status = dev->config->get_status(dev);
	if (!(status & VIRTIO_CONFIG_S_FEATURES_OK)) {
		dev_err(&dev->dev, "virtio: device refuses features: %x\n",
			status);
		return -ENODEV;
	}
	return 0;
}

void virtio_reset_device(struct virtio_device *dev)
{
	dev->config->reset(dev);
}

static int virtio_id_match(const struct virtio_device *dev,
			   const struct virtio_device_id *id)
{
	if (id->device != dev->id.device && id->device != VIRTIO_DEV_ANY_ID)
		return 0;

	return id->vendor == VIRTIO_DEV_ANY_ID || id->vendor == dev->id.vendor;
}

static int virtio_dev_match(struct virtio_device *dev, struct virtio_driver *drv)
{
	unsigned int i;
	const struct virtio_device_id *ids = drv->id_table;

	for (i = 0; ids[i].device; i++)
		if (virtio_id_match(dev, &ids[i]))
			return 1;
	return 0;
}

static int virtio_dev_probe(struct virtio_device *dev, struct virtio_driver *drv)
{
	int err, i;
	u64 device_features;
	u64 driver_features;
	u64 driver_features_legacy;

	dev->dev.driver = &drv->driver;

	/* We have a driver! */
	virtio_add_status(dev, VIRTIO_CONFIG_S_DRIVER);

	/* Figure out what features the device supports. */
	device_features = dev->config->get_features(dev);

	/* Figure out what features the driver supports. */
	driver_features = 0;
	for (i = 0; i < drv->feature_table_size; i++) {
		unsigned int f = drv->feature_table[i];
		BUG_ON(f >= 64);
		driver_features |= (1ULL << f);
	}

	/* Some drivers have a separate feature table for virtio v1.0 */
	if (drv->feature_table_legacy) {
		driver_features_legacy = 0;
		for (i = 0; i < drv->feature_table_size_legacy; i++) {
			unsigned int f = drv->feature_table_legacy[i];
			BUG_ON(f >= 64);
			driver_features_legacy |= (1ULL << f);
		}
	} else {
		driver_features_legacy = driver_features;
	}

	if (device_features & (1ULL << VIRTIO_F_VERSION_1))
		dev->features = driver_features & device_features;
	else
		dev->features = driver_features_legacy & device_features;

	/* Transport features always preserved to pass to finalize_features. */
	for (i = VIRTIO_TRANSPORT_F_START; i < VIRTIO_TRANSPORT_F_END; i++)
		if (device_features & (1ULL << i))
			__virtio_set_bit(dev, i);

	err = dev->config->finalize_features(dev);
	if (err)
		goto err;

	if (drv->validate) {
		u64 features = dev->features;

		err = drv->validate(dev);
		if (err)
			goto err;

		/* Did validation change any features? Then write them again. */
		if (features != dev->features) {
			err = dev->config->finalize_features(dev);
			if (err)
				goto err;
		}
	}

	err = virtio_features_ok(dev);
	if (err)
		goto err;

	err = drv->probe(dev);
	if (err)
		goto err;

	/* If probe didn't do it, mark device DRIVER_OK ourselves. */
	if (!(dev->config->get_status(dev) & VIRTIO_CONFIG_S_DRIVER_OK))
		virtio_device_ready(dev);

	if (drv->scan)
		drv->scan(dev);

	virtio_config_core_enable(dev);

	return 0;

err:
	virtio_add_status(dev, VIRTIO_CONFIG_S_FAILED);
	dev->dev.driver = NULL;
	return err;
}

static void virtio_dev_remove(struct virtio_device *dev)
{
	struct virtio_driver *drv = drv_to_virtio(dev->dev.driver);

	virtio_config_core_disable(dev);

	drv->remove(dev);

	/* Driver should have reset device. */
	WARN_ON_ONCE(dev->config->get_status(dev));

	/* Acknowledge the device's existence again. */
	virtio_add_status(dev, VIRTIO_CONFIG_S_ACKNOWLEDGE);
	dev->dev.driver = NULL;
}

/* each unbound device the driver matches, probed (the lock held) */
static void virtio_bind(struct virtio_driver *drv)
{
	struct rd_virtio_dev *d;

	list_for_each_entry(d, &virtio_devices, link) {
		int err;

		if (d->dev->dev.driver || !virtio_dev_match(d->dev, drv))
			continue;
		err = virtio_dev_probe(d->dev, drv);
		if (err)
			dev_err(&d->dev->dev, "virtio: %s's probe: error %d\n",
				drv->driver.name, err);
	}
}

int __register_virtio_driver(struct virtio_driver *driver, struct module *owner)
{
	struct rd_virtio_drv *r;

	(void)owner;
	/* Catch this early. */
	BUG_ON(driver->feature_table_size && !driver->feature_table);
	r = kzalloc(sizeof(*r), GFP_KERNEL);
	if (!r)
		return -ENOMEM;
	r->drv = driver;
	mutex_lock(&virtio_bus_lock);
	list_add_tail(&r->link, &virtio_drivers);
	virtio_bind(driver);
	mutex_unlock(&virtio_bus_lock);
	return 0;
}

void unregister_virtio_driver(struct virtio_driver *driver)
{
	struct rd_virtio_drv *r, *t;
	struct rd_virtio_dev *d;

	mutex_lock(&virtio_bus_lock);
	list_for_each_entry(d, &virtio_devices, link)
		if (d->dev->dev.driver == &driver->driver)
			virtio_dev_remove(d->dev);
	list_for_each_entry_safe(r, t, &virtio_drivers, link)
		if (r->drv == driver) {
			list_del(&r->link);
			kfree(r);
		}
	mutex_unlock(&virtio_bus_lock);
}

int register_virtio_device(struct virtio_device *dev)
{
	struct rd_virtio_dev *d;
	struct rd_virtio_drv *r;
	struct device *parent = dev->dev.parent;

	d = kzalloc(sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;
	d->dev = dev;

	/* the PCI function's FreeBSD device and DMA state (above) */
	kobject_init(&dev->dev.kobj, &linux_dev_ktype);
	spin_lock_init(&dev->dev.devres_lock);
	INIT_LIST_HEAD(&dev->dev.devres_head);
	if (parent) {
		dev->dev.bsddev = parent->bsddev;
		dev->dev.dma_priv = parent->dma_priv;
	}

	mutex_lock(&virtio_bus_lock);
	dev->index = virtio_next_index++;
	mutex_unlock(&virtio_bus_lock);
	dev_set_name(&dev->dev, "virtio%u", dev->index);

	spin_lock_init(&dev->config_lock);
	dev->config_core_enabled = false;
	dev->config_change_pending = false;

	INIT_LIST_HEAD(&dev->vqs);
	spin_lock_init(&dev->vqs_list_lock);

	/* We always start by resetting the device, in case a previous
	 * driver messed it up.  This also tests that code path a little. */
	virtio_reset_device(dev);

	/* Acknowledge that we've seen the device. */
	virtio_add_status(dev, VIRTIO_CONFIG_S_ACKNOWLEDGE);

	mutex_lock(&virtio_bus_lock);
	list_add_tail(&d->link, &virtio_devices);
	list_for_each_entry(r, &virtio_drivers, link) {
		if (!dev->dev.driver && virtio_dev_match(dev, r->drv)) {
			int err = virtio_dev_probe(dev, r->drv);
			if (err)
				dev_err(&dev->dev, "virtio: %s's probe: error %d\n",
					r->drv->driver.name, err);
		}
	}
	mutex_unlock(&virtio_bus_lock);
	return 0;
}

bool is_virtio_device(struct device *dev)
{
	struct rd_virtio_dev *d;
	bool r = false;

	mutex_lock(&virtio_bus_lock);
	list_for_each_entry(d, &virtio_devices, link)
		if (&d->dev->dev == dev)
			r = true;
	mutex_unlock(&virtio_bus_lock);
	return r;
}

void unregister_virtio_device(struct virtio_device *dev)
{
	struct rd_virtio_dev *d, *t;

	mutex_lock(&virtio_bus_lock);
	if (dev->dev.driver)
		virtio_dev_remove(dev);
	list_for_each_entry_safe(d, t, &virtio_devices, link)
		if (d->dev == dev) {
			list_del(&d->link);
			kfree(d);
		}
	mutex_unlock(&virtio_bus_lock);
	if (dev->dev.release)
		dev->dev.release(&dev->dev);
}

/* system sleep through a gated driver: the gate's own protocol
   (rainyday/vfio_pm.h), not the virtio core's freeze and restore */
int virtio_device_freeze(struct virtio_device *dev)
{
	(void)dev;
	return -EOPNOTSUPP;
}

int virtio_device_restore(struct virtio_device *dev)
{
	(void)dev;
	return -EOPNOTSUPP;
}

int virtio_device_reset_prepare(struct virtio_device *dev)
{
	(void)dev;
	return -EOPNOTSUPP;
}

int virtio_device_reset_done(struct virtio_device *dev)
{
	(void)dev;
	return -EOPNOTSUPP;
}

/* virtgpu_object.c's module_param_named(virglhack, ...) has no description;
   LinuxKPI's sysctl wants one */
MODULE_PARM_DESC(virglhack, "virglrenderer's workaround for resource ids (Linux's)");
