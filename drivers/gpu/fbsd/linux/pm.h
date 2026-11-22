/* drivers/gpu/fbsd: LinuxKPI's, and SET_SYSTEM_SLEEP_PM_OPS without
   CONFIG_PM_SLEEP as Linux has it (nothing: no system sleep here) */
#include_next <linux/pm.h>
#ifndef SET_SYSTEM_SLEEP_PM_OPS
#define SET_SYSTEM_SLEEP_PM_OPS(_suspendfunc, _resumefunc)
#endif
