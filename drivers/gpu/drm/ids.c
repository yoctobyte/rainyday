/* drivers/gpu/drm: the PCI devices this binary's drivers take, from their
   own tables (pci_device_id, as they register: MODULE_DEVICE_TABLE's
   source), for `drmhost --ids`: what rainyday-gpud matches a display
   controller against. Registration is wrapped at link time (the
   Makefile's PCIWRAP): LinuxKPI keeps its list to itself. */
#include <linux/pci.h>

int __real_linux_pci_register_driver(struct pci_driver *pdrv);
int __real_linux_pci_register_drm_driver(struct pci_driver *pdrv);

#define NPDRV 16
static struct pci_driver *pdrvs[NPDRV];
static int npdrv;

static void keep(struct pci_driver *pdrv)
{
	if (npdrv < NPDRV)
		pdrvs[npdrv++] = pdrv;
}

int __wrap_linux_pci_register_driver(struct pci_driver *pdrv)
{
	keep(pdrv);
	return __real_linux_pci_register_driver(pdrv);
}

int __wrap_linux_pci_register_drm_driver(struct pci_driver *pdrv)
{
	keep(pdrv);
	return __real_linux_pci_register_drm_driver(pdrv);
}

/* each entry: its driver's name, vendor, device, subvendor, subdevice
   (ffff: any), class and the class's mask */
void bsd_pci_ids(void (*fn)(const char *drv, unsigned v, unsigned d, unsigned sv, unsigned sd,
			    unsigned cls, unsigned mask))
{
	for (int i = 0; i < npdrv; i++) {
		const struct pci_device_id *id = pdrvs[i]->id_table;
		const char *name = pdrvs[i]->bsddriver.name ? pdrvs[i]->bsddriver.name : pdrvs[i]->name;
		for (; id && (id->vendor || id->device || id->class || id->subvendor); id++)
			fn(name, id->vendor, id->device, id->subvendor, id->subdevice, id->class, id->class_mask);
	}
}
