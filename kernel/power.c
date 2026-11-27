/* Rainyday: system sleep (ticket 0067): /sys/power/state's "mem", suspend
   to RAM as the arch does it (x86-64: ACPI S3, arch/x86_64/suspend.c).
   Each kernel driver quiets its device first and sets it up again after
   (pci_set_pm's hooks); refused while a driver without them holds a PCI
   device. A driver process with a gated device open is asked first and
   waited for (rainyday/vfio_pm.h): one that does not handle sleep, or
   does not answer in time, calls the suspend off. The time
   asleep goes to the realtime clock (the CMOS clock's seconds, before and
   after); the monotonic clock does not count it, as Linux's does not. */
#include <stdint.h>
#include "power.h"
#include "proc.h"
#include "errno.h"
#include "kprintf.h"
#include "dev/pci.h"
#include "dev/vfio.h"
#include "dev/rtc.h"
#include "asm/setup.h"
#include "asm/rtc.h"

int pm_can_suspend(void)
{
    return arch_can_suspend();
}

long pm_suspend(void)
{
    if (!arch_can_suspend())
        return -EINVAL;
    long r = vfio_pm_suspend();         /* (the driver processes: each its device left quiet, or none sleeps) */
    if (r < 0)
        return r;
    /* on the boot CPU: the one the firmware wakes */
    uint64_t allowed = current->cpus_allowed;
    current->cpus_allowed = 1;
    for (int n = 0; arch_suspend_cpu() != 0 && n < 100; n++)
        yield();
    r = pci_pm_suspend();               /* (every driver able to resume: each quiet) */
    if (r < 0) {
        current->cpus_allowed = allowed;
        vfio_pm_resume(0);
        return r;
    }
    kprintf("rainyday: suspending to RAM\n");
    uint64_t t0 = rtc_epoch();
    r = arch_suspend();
    current->cpus_allowed = allowed;
    pci_pm_resume();                    /* (slept or not: each driver sets its device up again) */
    vfio_pm_resume(r == 0);             /* (then the driver processes, theirs) */
    rtc_wake_armed();                   /* (an alarm that woke it: no longer armed) */
    if (r < 0) {
        kprintf("rainyday: suspend failed (%ld)\n", r);
        return r;
    }
    uint64_t t1 = rtc_epoch();
    if (t1 > t0)
        realtime_shift((int64_t)(t1 - t0) * 1000000000);
    kprintf("rainyday: resumed, %llu s asleep\n", (unsigned long long)(t1 > t0 ? t1 - t0 : 0));
    return 0;
}
