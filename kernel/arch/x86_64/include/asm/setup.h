/* Rainyday: what each arch provides to start and stop the machine (setup.c). */
#ifndef RAINYDAY_ASM_SETUP_H
#define RAINYDAY_ASM_SETUP_H

void arch_init_early(void);     /* after the loader's information: the screen console, the CPU */
void arch_init_clock(void);     /* before random_init: the clocks run */
void arch_init_devices(void);   /* interrupts, the keyboard, the FPU, the other CPUs */
int arch_param(const char *w);
void arch_start_threads(void);        /* once init runs: the kernel threads an arch has of its own */
/* selftest.probe: kind 0 SMAP (read va), 1 SMEP (call va), 2 a stack
   buffer overflowed (the stack protector panics), 3 a double fault (its
   own stack: a panic, not a reset); never returns 0 when
   the protection works, -ENODEV where it is off */
long arch_probe(int kind, uint64_t va);  /* a command-line word the arch takes: 1, else 0 */
void machine_halt(int code) __attribute__((noreturn));
void machine_restart(void);     /* returns if it could not */
void machine_stop_others(void); /* power off, restart, panic: the other CPUs halted */
#include "config.h"
struct blkdev;
#if defined CONFIG_AML && !defined __i386__
int arch_can_suspend(void);     /* suspend to RAM (ACPI S3) is there */
int arch_suspend(void);         /* 0: slept and woke; -errno (on CPU 0 only) */
int arch_suspend_cpu(void);     /* the CPU this runs on (the call must move to 0) */
int arch_can_hibernate(void);   /* hibernation (an image to disk, then off) is there */
int arch_hibernate(struct blkdev *d);   /* 0: back from the image; -errno: it did not go */
void hib_load(struct blkdev *d);        /* (hibimage.c) */
static inline void arch_hib_resume(struct blkdev *d) { hib_load(d); }   /* at boot: an image on d taken back (no return), else nothing */
void arch_hib_mark(void);       /* first thing at boot: the kernel's sum (an image comes back only into it) */
#else                                   /* (i686: suspend.c is 64-bit) */
static inline int arch_can_suspend(void) { return 0; }
static inline int arch_suspend(void) { return -19; }
static inline int arch_suspend_cpu(void) { return 0; }
static inline int arch_can_hibernate(void) { return 0; }
static inline int arch_hibernate(struct blkdev *d) { (void)d; return -19; }
static inline void arch_hib_resume(struct blkdev *d) { (void)d; }
static inline void arch_hib_mark(void) {}
#endif
#ifdef CONFIG_AML
/* the firmware's ACPI tables as Linux's /sys/firmware/acpi/tables names
   them (a signature, numbered from 1 when there are several): the i-th; 1 none at i; -1 past the last */
int arch_acpi_table(int i, char name[8], const void **p, uint32_t *len);
/* SMBIOS's entry point and structure table (/sys/firmware/dmi/tables); 0 found, -1 none */
int arch_smbios(const void **ep, uint32_t *eplen, const void **table, uint32_t *tlen);
#else
static inline int arch_smbios(const void **ep, uint32_t *eplen, const void **table, uint32_t *tlen)
{
    (void)ep, (void)eplen, (void)table, (void)tlen;
    return -1;
}
static inline int arch_acpi_table(int i, char name[8], const void **p, uint32_t *len)
{ (void)i; (void)name; (void)p; (void)len; return -1; }
#endif

void vm_protect_image(void);            /* vm.c: the kernel image W^X (0194) */
int vm_image_wx_ok(void);
int x86_ktest(const char *name);
static inline int arch_ktest(const char *name) { return x86_ktest(name); }
int arch_watchdog_running(void);           /* a hardware watchdog started (sp5100_tco.c) */
#endif
