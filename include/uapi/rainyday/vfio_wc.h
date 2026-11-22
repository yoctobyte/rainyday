/* Rainyday's own addition to the device gate (not in Linux's vfio): a
   prefetchable memory BAR (VRAM, a framebuffer aperture) can also be
   mapped write-combining, at its own region offset. Linux's vfio-pci maps
   every BAR uncached; a GPU driver in user space wants its VRAM mapped
   WC, as the kernel's drivers map it (ioremap_wc).
     mmap(0, len, prot, MAP_SHARED, device_fd, RAINYDAY_VFIO_WC_OFFSET(i) + off)
   i: the BAR (0..5); the same pages as VFIO_PCI_BARi's region, WC. A BAR
   that is not prefetchable (registers) is refused (EINVAL). dev/dri.c's
   DRIHOST_MAP_VFIO takes the same offsets. */
#ifndef _RAINYDAY_VFIO_WC_H
#define _RAINYDAY_VFIO_WC_H
#define RAINYDAY_VFIO_WC_INDEX(i)  (0x20 + (i))
#define RAINYDAY_VFIO_WC_OFFSET(i) ((unsigned long long)RAINYDAY_VFIO_WC_INDEX(i) << 40)  /* (VFIO_PCI_OFFSET_SHIFT) */
#endif
