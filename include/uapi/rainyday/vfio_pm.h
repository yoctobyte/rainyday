/* Rainyday's own addition to the device gate (not in Linux's vfio): system
   sleep with a driver in user space. Linux's vfio-pci has nothing for it
   (its users are virtual machines, which the host suspends whole); here
   the driver process is the device's only driver, so it is asked.

   A driver that handles sleep says so on its device fd:
     struct rainyday_vfio_pm p = { .argsz = sizeof p, .eventfd = efd };
     ioctl(device_fd, RAINYDAY_VFIO_PM_SET, &p);      (eventfd -1: no longer)
   Suspend to RAM is refused (EBUSY) while a gated device is open by a
   driver that has not. For one that has, the kernel raises the eventfd and
   RAINYDAY_VFIO_PM_GET says what it asks (event, seq):
     RAINYDAY_VFIO_PM_SUSPEND: the machine is going to sleep. Finish or
       stop what is under way, leave the device quiet (no DMA, no
       interrupts wanted), then RAINYDAY_VFIO_PM_ACK with that seq; leave
       the device alone until RESUME. The kernel waits for every driver up
       to /sys/power/pm_freeze_timeout (milliseconds, as Linux's freezer);
       one that does not answer by then calls the suspend off (EBUSY from
       the write to /sys/power/state, the device named in the log): the
       kernel never puts a device to sleep that its driver has not left
       quiet, and does not kill the driver.
     RAINYDAY_VFIO_PM_RESUME: the device is the driver's again. flags has
       RAINYDAY_VFIO_PM_SLEPT when the machine slept (the device lost its
       power: its configuration space is back as it was, MSI and MSI-X
       included, its own state is the reset one; set it up again), not
       when the suspend was called off (as the driver left it). ACK it
       when done (the kernel does not wait for that).
   After an acknowledged SUSPEND the kernel turns the device's bus
   mastering off until the RESUME (nothing it starts can reach memory
   while the machine goes down and comes up). A driver that exits or
   closes the device meanwhile: its device reset, as at any close. */
#ifndef _RAINYDAY_VFIO_PM_H
#define _RAINYDAY_VFIO_PM_H
#include <linux/types.h>
#include <sys/ioctl.h>

struct rainyday_vfio_pm {
    __u32 argsz;
    __u32 flags;                        /* GET: RAINYDAY_VFIO_PM_SLEPT */
    __s32 eventfd;                      /* SET */
    __u32 event;                        /* GET */
    __u64 seq;                          /* GET: the event's number; ACK: the one answered */
};

#define RAINYDAY_VFIO_PM_NONE    0      /* nothing asked */
#define RAINYDAY_VFIO_PM_SUSPEND 1
#define RAINYDAY_VFIO_PM_RESUME  2
#define RAINYDAY_VFIO_PM_SLEPT   1u

#define RAINYDAY_VFIO_PM_SET _IO(';', 100 + 0x40)
#define RAINYDAY_VFIO_PM_GET _IO(';', 100 + 0x41)
#define RAINYDAY_VFIO_PM_ACK _IO(';', 100 + 0x42)
#endif
