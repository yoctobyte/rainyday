/* drivers/gpu/fbsd: LinuxKPI's, and module_driver as Linux has it: extra
   arguments go to the register and unregister functions (DRM's
   drm_module_pci_driver_if_modeset passes its modeset flag so) */
#include_next <linux/device/driver.h>
#undef module_driver
#define	module_driver(_drv, _regf, _unregf, ...)				\
static inline int								\
__CONCAT(__CONCAT(_, _drv), _init)(void)					\
{										\
	return (_regf(&(_drv), ##__VA_ARGS__));					\
}										\
										\
static inline void								\
__CONCAT(__CONCAT(_, _drv), _exit)(void)					\
{										\
	_unregf(&(_drv), ##__VA_ARGS__);					\
}										\
										\
module_init(__CONCAT(__CONCAT(_, _drv), _init));				\
module_exit(__CONCAT(__CONCAT(_, _drv), _exit))
