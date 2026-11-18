/* Rainyday kernel: <sys/ioctl.h> for the system's interface headers
   (include/uapi): how a request number is made (_IO, _IOR, _IOW, _IOWR) and
   taken apart, in the generic layout every Rainyday architecture uses: number
   bits 0-7, type 8-15, argument size 16-29, direction 30-31. */
#ifndef RAINYDAY_KERNEL_SYS_IOCTL_H
#define RAINYDAY_KERNEL_SYS_IOCTL_H

#include <stdint.h>

#define _IOC_NONE  0U
#define _IOC_WRITE 1U                   /* (the caller writes: the kernel reads the argument) */
#define _IOC_READ  2U

#define _IOC(dir, type, nr, size) \
    (((uint32_t)(dir) << 30) | ((uint32_t)(size) << 16) | ((uint32_t)(type) << 8) | (uint32_t)(nr))
#define _IO(type, nr)         _IOC(_IOC_NONE, type, nr, 0)
#define _IOR(type, nr, t)     _IOC(_IOC_READ, type, nr, sizeof(t))
#define _IOW(type, nr, t)     _IOC(_IOC_WRITE, type, nr, sizeof(t))
#define _IOWR(type, nr, t)    _IOC(_IOC_READ | _IOC_WRITE, type, nr, sizeof(t))

#define _IOC_DIR(r)  ((uint32_t)(r) >> 30)
#define _IOC_TYPE(r) (((uint32_t)(r) >> 8) & 0xFF)
#define _IOC_NR(r)   ((uint32_t)(r) & 0xFF)
#define _IOC_SIZE(r) (((uint32_t)(r) >> 16) & 0x3FFF)

/* the size a call's argument must at least have: up to the end of the last
   field it uses (a structure may grow fields later; an older caller's argsz
   is still enough) */
#define IOCTL_MINSZ(type, field) \
    ((uint32_t)((uintptr_t)&((type *)0)->field + sizeof(((type *)0)->field)))

#endif
