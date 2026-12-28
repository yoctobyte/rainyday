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
#include "dev/virtio.h"
#include "dev/input.h"
#include "dev/rtc.h"
#include "asm/setup.h"
#include "asm/rtc.h"
#include "dev/blk.h"
#include "lib/string.h"
#include "mm/swap.h"

/* the disk hibernation writes its image to, and a boot takes one back
   from: resume= on the command line, or /sys/power/resume. A swap area in
   use there: the image goes to its free slots (mm/swap.c), seen as hib_win */
static char resume_name[32];
static uint64_t resume_offset;          /* (4 KiB pages, 8 sectors each: a swap file's header on it; 0: the area is the device) */
static struct blkdev hib_win;

void pm_set_resume_offset(uint64_t pages)
{
    resume_offset = pages;
}

uint64_t pm_resume_offset(void)
{
    return resume_offset;
}

void pm_set_resume(const char *name)
{
    if (strncmp(name, "/dev/", 5) == 0)
        name += 5;
    size_t n = strlen(name);
    if (n >= sizeof resume_name)
        n = sizeof resume_name - 1;
    memcpy(resume_name, name, n);
    resume_name[n] = 0;
}

const char *pm_resume_name(void)
{
    return resume_name;
}

int pm_can_hibernate(void)
{
    return arch_can_hibernate() && resume_name[0] && blk_named(resume_name);
}

/* at boot, the disks found: an image on the resume disk taken back (no
   return), else the boot goes on */
void pm_try_resume(void)
{
    struct blkdev *d = resume_name[0] ? blk_named(resume_name) : 0;
    if (!d)
        return;
    uint64_t hs = resume_offset * 8;
    if (swap_hib_window(d, hs, &hib_win) > 0) {
        arch_hib_resume(&hib_win);      /* (returns: no image there, or a damaged one) */
        swap_hib_clear(d, hs);          /* (a swap area again, for its swapon) */
        return;
    }
    if (!hs)                            /* (resume_offset=: a swap file's, never the raw disk) */
        arch_hib_resume(d);
}

/* every kernel driver's device quiet (its DMA and interrupts off), but the
   one whose driver's suspend argument is keep; -EBUSY: one could not be put back, none was */
int pm_devices_suspend(void *keep)
{
    int r = pci_pm_suspend_except(keep);
    if (r == 0)
        virtio_mmio_suspend(keep);
    return r;
}

static void pm_devices_resume(void)     /* slept or not */
{
    pci_pm_resume();
    virtio_mmio_resume();
    sdhci_resume();
}

/* "disk": the machine's state to the resume disk, then off; the call
   returns in the machine that boots from it (0), or when it could not go */
void uvm_flush_mapped(void);            /* (mm/uvm.c; nommu.c's does nothing) */

long pm_hibernate(void)
{
    struct blkdev *d = resume_name[0] ? blk_named(resume_name) : 0;
    if (!d || !arch_can_hibernate())
        return -ENODEV;
    long r = swap_hib_begin(d, resume_offset * 8, &hib_win);
    if (r < 0)
        return r;
    if (!r && (mount_uses(d) || d->opens || (!d->partno && blk_parts_held(d)))) {
        kprintf("rainyday: %s is in use (mounted or open): no hibernation image over it\n", d->name);
        return -EBUSY;                  /* (the raw image: only to a disk nothing uses) */
    }
    struct blkdev *to = r ? &hib_win : d;
    r = vfio_pm_suspend();
    if (r < 0) {
        swap_hib_end();
        return r;
    }
    uint64_t allowed = current->cpus_allowed;
    current->cpus_allowed = 1;
    for (int n = 0; arch_suspend_cpu() != 0 && n < 100; n++)
        yield();
    uvm_flush_mapped();                 /* (what shared mappings wrote, to their files first: should the
                                           image not be resumed, it is on the disk as write()'s is) */
    bsync();                            /* (the block cache written, and its clean blocks let go: not in the image) */
    bcache_drop_idle();
    ext2_reclaim(~0ull, 0);             /* (the page cache's clean pages the same) */
    blk_flush_all(0);                   /* (what the disks hold in their caches: out first) */
    r = pm_devices_suspend(d->disk->pm);  /* (the resume disk's driver goes on: the image goes through it) */
    if (r < 0) {
        current->cpus_allowed = allowed;
        vfio_pm_resume(0);
        swap_hib_end();
        return r;
    }
    input_sleep();
    kprintf("rainyday: hibernating to %s\n", d->name);
    uint64_t t0 = rtc_epoch();
    r = arch_hibernate(to);
    current->cpus_allowed = allowed;
    pm_devices_resume();
    if (r == 0)
        vfio_pm_reset_slept();
    vfio_pm_resume(r == 0);
    swap_hib_end();                     /* (back, or not gone: the swap slots and signature as they were) */
    if (r < 0) {
        kprintf("rainyday: hibernation failed (%ld)\n", r);
        return r;
    }
    uint64_t t1 = rtc_epoch();
    if (t1 > t0)
        realtime_shift((int64_t)(t1 - t0) * 1000000000);
    kprintf("rainyday: back from hibernation, %llu s off\n", (unsigned long long)(t1 > t0 ? t1 - t0 : 0));
    return 0;
}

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
    r = pm_devices_suspend(0);             /* (every driver able to resume: each quiet) */
    if (r < 0) {
        current->cpus_allowed = allowed;
        vfio_pm_resume(0);
        return r;
    }
    input_sleep();
    kprintf("rainyday: suspending to RAM\n");
    uint64_t t0 = rtc_epoch();
    r = arch_suspend();
    current->cpus_allowed = allowed;
    pm_devices_resume();                /* (slept or not: each driver sets its device up again) */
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
