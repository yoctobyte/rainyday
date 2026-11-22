/* drivers/gpu/fbsd: LinuxKPI's, and the initializers Linux's has */
#include_next <linux/iosys-map.h>
#ifndef IOSYS_MAP_INIT_VADDR
#define IOSYS_MAP_INIT_VADDR(vaddr_)	{ .vaddr = (vaddr_), .is_iomem = false, }
#endif
#ifndef IOSYS_MAP_INIT_VADDR_IOMEM
#define IOSYS_MAP_INIT_VADDR_IOMEM(vaddr_iomem_)	{ .vaddr_iomem = (vaddr_iomem_), .is_iomem = true, }
#endif
