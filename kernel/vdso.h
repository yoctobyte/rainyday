/* Rainyday: the vDSO (vdso.c, the arch's vdso.S; the unit CONFIG_VDSO;
   ticket 0096). Every program gets two pages: a vvar page the kernel keeps
   current, with the clock's base, and below it the vDSO, a small ELF
   (AT_SYSINFO_EHDR) whose clock_gettime, gettimeofday and time read the
   clock without a system call. musl and glibc find it themselves.
   Off: no AT_SYSINFO_EHDR, and every clock read is a system call. */
#ifndef RAINYDAY_VDSO_H
#define RAINYDAY_VDSO_H
#include <stdint.h>
#include "config.h"

struct proc;
struct vma;

/* the vvar page as vdso.S reads it (by offset: keep the two in step) */
struct vvar {
    uint32_t seq;               /* odd while the kernel writes */
    uint32_t mode;              /* (VDSO_MODE, asm/vdso.h: 1) 0: the system call (no fast clock, or a time namespace) */
    uint64_t tsc_base, tsc_hz;  /* the arch's counter: clock_ns()'s base and rate (0: ticks only) */
    uint64_t epoch_sec, epoch_ns;   /* the boot time on the realtime clock */
    uint64_t ticks, tick_ns;    /* the coarse clocks */
};

/* vdso=0 on the command line (Linux's): no process gets one. For programs
   built before it that it breaks (a static rumpnic before 50e37bb took its
   link-map entry for a dynamic program and crashed: ford's pixx image had
   no network, 0086) */
extern int vdso_off;
extern int vdso_slow;                   /* vdso.fast=0: the vDSO there, its reads all system calls (a check) */
#ifdef CONFIG_VDSO
void vdso_init(void);           /* after the clocks are set up */
void vdso_update(void);         /* the realtime base or the counter's base moved */
void vdso_tick(uint64_t ticks); /* ticks moved on */
uint64_t vdso_map(struct proc *p);  /* exec: the two pages; the vDSO's address, or 0 */
void vdso_timens(struct proc *p);   /* p's time namespace changed: the vvar page that fits */
uint64_t vdso_sysinfo(struct proc *p);  /* (an arch that gives AT_SYSINFO: its function for system calls) */
uint64_t vdso_code_at(struct proc *p, const char *fn);  /* where p has vdso.S's fn; 0: it has no vDSO */
const char *vdso_name(const struct vma *v);     /* "[vdso]", "[vvar]", or 0 (/proc/PID/maps) */
#else
static inline void vdso_init(void) {}
static inline void vdso_update(void) {}
static inline void vdso_tick(uint64_t ticks) { (void)ticks; }
static inline uint64_t vdso_map(struct proc *p) { (void)p; return 0; }
static inline void vdso_timens(struct proc *p) { (void)p; }
static inline uint64_t vdso_code_at(struct proc *p, const char *fn) { (void)p; (void)fn; return 0; }
static inline uint64_t vdso_sysinfo(struct proc *p) { (void)p; return 0; }
static inline const char *vdso_name(const struct vma *v) { (void)v; return 0; }
#endif

#endif
