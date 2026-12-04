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

static inline int arch_can_suspend(void) { return 0; }
static inline int arch_suspend_cpu(void) { return 0; }
static inline int arch_suspend(void) { return -19; }   /* (-ENODEV) */
struct blkdev;
static inline int arch_can_hibernate(void) { return 0; }
static inline int arch_hibernate(struct blkdev *d) { (void)d; return -19; }
static inline void arch_hib_resume(struct blkdev *d) { (void)d; }
static inline void arch_hib_mark(void) {}
int arch_ktest(const char *name);       /* ktest=NAME of this arch's (osi: wifi_osi.c); 0: none such */
static inline int arch_watchdog_running(void) { return 0; }   /* (start.c turns its watchdogs off) */
#endif
