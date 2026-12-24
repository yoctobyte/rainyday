/* Rainyday: the numbers of errors, open flags and socket types where the kernel
   meets a program's outside a call's registers. All arches but MIPS have
   the ones the kernel uses itself (asm/abi.h has its translation), and
   a filter or tracer sees the arguments the call took. */
#ifndef RAINYDAY_OWNABI_H
#define RAINYDAY_OWNABI_H

#include <stdint.h>
#include "asm/layout.h"

#ifdef ARCH_OWN_NUMBERS
#include "asm/abi.h"
#else
static inline int errno_out(int e) { return e; }        /* the kernel's (positive) as a program knows it */
static inline int errno_in(int e) { return e; }
static inline int socktype_out(int t) { return t; }
static inline uint32_t oflags_in(uint32_t f) { return f; }
static inline uint32_t oflags_out(uint32_t f) { return f; }
#define tf_arg_raw tf_arg
#endif

#endif
