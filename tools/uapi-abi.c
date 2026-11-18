/* tools/uapicheck.sh's probe: every value of include/uapi that the kernel and the
   drivers use, printed; built once against Linux's headers and once against
   Rainyday's, the two outputs must be equal. Add a line here for each new
   definition. */
#include <stdio.h>
#include <stddef.h>
#include <linux/vfio.h>
#include <linux/uinput.h>
#include <linux/seccomp.h>
#include <linux/audit.h>
#define N(x) printf(#x " %lx\n", (unsigned long)(x))
#define Z(t) printf("sizeof " #t " %zu\n", sizeof(struct t))
#define O(t,f) printf(#t "." #f " %zu\n", offsetof(struct t, f))
int main(void){
 N(VFIO_API_VERSION); N(VFIO_TYPE1_IOMMU); N(VFIO_TYPE1v2_IOMMU); N(VFIO_NOIOMMU_IOMMU);
 N(VFIO_GET_API_VERSION); N(VFIO_CHECK_EXTENSION); N(VFIO_SET_IOMMU); N(VFIO_GROUP_GET_STATUS);
 N(VFIO_GROUP_SET_CONTAINER); N(VFIO_GROUP_UNSET_CONTAINER); N(VFIO_GROUP_GET_DEVICE_FD);
 N(VFIO_DEVICE_GET_INFO); N(VFIO_DEVICE_GET_REGION_INFO); N(VFIO_DEVICE_GET_IRQ_INFO);
 N(VFIO_DEVICE_SET_IRQS); N(VFIO_DEVICE_RESET); N(VFIO_IOMMU_GET_INFO); N(VFIO_IOMMU_MAP_DMA); N(VFIO_IOMMU_UNMAP_DMA);
 N(VFIO_GROUP_FLAGS_VIABLE); N(VFIO_GROUP_FLAGS_CONTAINER_SET); N(VFIO_DEVICE_FLAGS_RESET); N(VFIO_DEVICE_FLAGS_PCI);
 N(VFIO_REGION_INFO_FLAG_READ); N(VFIO_REGION_INFO_FLAG_WRITE); N(VFIO_REGION_INFO_FLAG_MMAP);
 N(VFIO_IRQ_INFO_EVENTFD); N(VFIO_IRQ_INFO_MASKABLE); N(VFIO_IRQ_INFO_AUTOMASKED); N(VFIO_IRQ_INFO_NORESIZE);
 N(VFIO_IRQ_SET_DATA_NONE); N(VFIO_IRQ_SET_DATA_BOOL); N(VFIO_IRQ_SET_DATA_EVENTFD); N(VFIO_IRQ_SET_ACTION_MASK);
 N(VFIO_IRQ_SET_ACTION_UNMASK); N(VFIO_IRQ_SET_ACTION_TRIGGER); N(VFIO_IRQ_SET_DATA_TYPE_MASK); N(VFIO_IRQ_SET_ACTION_TYPE_MASK);
 N(VFIO_PCI_BAR5_REGION_INDEX); N(VFIO_PCI_ROM_REGION_INDEX); N(VFIO_PCI_CONFIG_REGION_INDEX); N(VFIO_PCI_VGA_REGION_INDEX); N(VFIO_PCI_NUM_REGIONS);
 N(VFIO_PCI_INTX_IRQ_INDEX); N(VFIO_PCI_MSI_IRQ_INDEX); N(VFIO_PCI_MSIX_IRQ_INDEX); N(VFIO_PCI_ERR_IRQ_INDEX); N(VFIO_PCI_REQ_IRQ_INDEX); N(VFIO_PCI_NUM_IRQS);
 N(VFIO_IOMMU_INFO_PGSIZES); N(VFIO_DMA_MAP_FLAG_READ); N(VFIO_DMA_MAP_FLAG_WRITE);
 Z(vfio_group_status); Z(vfio_device_info); Z(vfio_region_info); O(vfio_region_info,size); O(vfio_region_info,offset);
 Z(vfio_irq_info); Z(vfio_irq_set); O(vfio_irq_set,data); Z(vfio_iommu_type1_info); O(vfio_iommu_type1_info,iova_pgsizes);
 Z(vfio_iommu_type1_dma_map); O(vfio_iommu_type1_dma_map,vaddr); O(vfio_iommu_type1_dma_map,iova); O(vfio_iommu_type1_dma_map,size);
 Z(vfio_iommu_type1_dma_unmap); O(vfio_iommu_type1_dma_unmap,size);
 N(UINPUT_VERSION); N(UINPUT_MAX_NAME_SIZE); N(UI_DEV_CREATE); N(UI_DEV_DESTROY); N(UI_DEV_SETUP); N(UI_ABS_SETUP);
 N(UI_SET_EVBIT); N(UI_SET_KEYBIT); N(UI_SET_RELBIT); N(UI_SET_ABSBIT); N(UI_SET_MSCBIT); N(UI_SET_LEDBIT); N(UI_SET_SNDBIT);
 N(UI_SET_PHYS); N(UI_SET_SWBIT); N(UI_SET_PROPBIT); N(UI_GET_SYSNAME(64)); N(UI_GET_VERSION);
 Z(uinput_setup); Z(uinput_abs_setup); O(uinput_abs_setup,absinfo); Z(uinput_user_dev); O(uinput_user_dev,absmax); O(uinput_user_dev,absflat);
 N(SECCOMP_MODE_DISABLED); N(SECCOMP_MODE_STRICT); N(SECCOMP_MODE_FILTER); N(SECCOMP_SET_MODE_STRICT); N(SECCOMP_SET_MODE_FILTER);
 N(SECCOMP_GET_ACTION_AVAIL); N(SECCOMP_GET_NOTIF_SIZES); N(SECCOMP_FILTER_FLAG_TSYNC); N(SECCOMP_FILTER_FLAG_LOG);
 N(SECCOMP_FILTER_FLAG_SPEC_ALLOW); N(SECCOMP_FILTER_FLAG_TSYNC_ESRCH); N(SECCOMP_RET_KILL_PROCESS); N(SECCOMP_RET_KILL_THREAD);
 N(SECCOMP_RET_KILL); N(SECCOMP_RET_TRAP); N(SECCOMP_RET_ERRNO); N(SECCOMP_RET_TRACE); N(SECCOMP_RET_LOG); N(SECCOMP_RET_ALLOW);
 N(SECCOMP_RET_ACTION_FULL); N(SECCOMP_RET_ACTION); N(SECCOMP_RET_DATA);
 Z(seccomp_data); O(seccomp_data,arch); O(seccomp_data,instruction_pointer); O(seccomp_data,args); Z(seccomp_notif_sizes);
 N(AUDIT_ARCH_X86_64); N(AUDIT_ARCH_AARCH64); N(AUDIT_ARCH_RISCV64); N(AUDIT_ARCH_XTENSA);
 return 0;}
