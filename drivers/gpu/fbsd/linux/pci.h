/* drivers/gpu/fbsd: LinuxKPI's, with what Linux's brings in that drivers
   count on: the PM ops macros (linux/pm.h), and the devm region requests.
   The device gate gave this process the device and nothing else here
   claims its regions, so a request is always granted (non-NULL: drivers
   only test it); the bookkeeping Linux keeps against other drivers has no
   one to keep it against. */
#include_next <linux/pci.h>
#include <linux/pm.h>
#ifndef devm_request_mem_region
#define devm_request_mem_region(dev, start, n, name) ((void)(dev), (void)(start), (void)(n), (void *)1)
#define devm_request_region(dev, start, n, name) ((void)(dev), (void)(start), (void)(n), (void *)1)
#endif
