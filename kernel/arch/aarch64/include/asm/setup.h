/* Rainyday: what each arch provides to start and stop the machine (setup.c). */
#ifndef RAINYDAY_ASM_SETUP_H
#define RAINYDAY_ASM_SETUP_H

#include <stdint.h>
#include "asm/layout.h"

void arch_init_early(void);     /* after the loader's information: the CPU */
void arch_init_clock(void);     /* before random_init: the clocks run */
void arch_init_devices(void);   /* interrupts, the timer, the other CPUs, the device tree's devices */
int arch_param(const char *w);  /* a command-line word the arch takes: 1, else 0 */
static inline void arch_start_threads(void) {}
/* selftest.probe: kind 0 PAN (read va), 1 PXN (call va), 2 a stack buffer
   overflowed (the stack protector panics); never returns 0 when the
   protection works, -ENODEV where it is off */
long arch_probe(int kind, uint64_t va);
void machine_halt(int code) __attribute__((noreturn));
void machine_restart(void);     /* returns if it could not */
void machine_stop_others(void); /* power off, restart, panic: the other CPUs halted */

#ifdef EFI_ACPI_TREE
/* arch/common/firmware.c: UEFI's tables */
int arch_smbios(const void **ep, uint32_t *eplen, const void **table, uint32_t *tlen);
int arch_acpi_table(int i, char name[8], const void **p, uint32_t *len);
#else
static inline int arch_smbios(const void **ep, uint32_t *eplen, const void **table, uint32_t *tlen)
{
    (void)ep, (void)eplen, (void)table, (void)tlen;
    return -1;
}
static inline int arch_acpi_table(int i, char name[8], const void **p, uint32_t *len)
{ (void)i; (void)name; (void)p; (void)len; return -1; }
#endif
#ifdef ARCH_SUSPEND
int arch_can_suspend(void);     /* arch/common/hibernate.c: the firmware can */
int arch_suspend(void);         /* 0: slept and woke */
#else
static inline int arch_can_suspend(void) { return 0; }
static inline int arch_suspend(void) { return -19; }
#endif
struct blkdev;
int arch_suspend_cpu(void);     /* the CPU this runs on (the call must move to 0) */
int arch_can_hibernate(void);   /* hibernate.c: an image to disk, then off */
int arch_hibernate(struct blkdev *d);   /* 0: back from the image; -errno: it did not go */
void hib_load(struct blkdev *d);        /* (hibimage.c) */
static inline void arch_hib_resume(struct blkdev *d) { hib_load(d); }   /* at boot: an image on d taken back (no return), else nothing */
void arch_hib_mark(void);       /* first thing at boot: the kernel's sum (an image comes back only into it) */
#ifdef ARCH_NO_KTEST
static inline int arch_ktest(const char *name) { (void)name; return 0; }
#else
int arch_ktest(const char *name);        /* setup.c: imagewx */
#endif
static inline int arch_watchdog_running(void) { return 0; }
#endif
