/* Rainyday kernel: <linux/types.h> for the system's interface headers
   (include/uapi): the fixed-size types they spell their structures with. */
#ifndef RAINYDAY_KERNEL_LINUX_TYPES_H
#define RAINYDAY_KERNEL_LINUX_TYPES_H

#include <stdint.h>

typedef int8_t __s8;
typedef uint8_t __u8;
typedef int16_t __s16;
typedef uint16_t __u16;
typedef int32_t __s32;
typedef uint32_t __u32;
typedef int64_t __s64;
typedef uint64_t __u64;
#define __aligned_u64 __u64 __attribute__((aligned(8)))

#endif
