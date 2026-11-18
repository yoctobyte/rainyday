/* Rainyday: what each arch provides to start and stop the machine (setup.c). */
#ifndef RAINYDAY_ASM_SETUP_H
#define RAINYDAY_ASM_SETUP_H

void arch_init_early(void);     /* after the loader's information: the screen console, the CPU */
void arch_init_clock(void);     /* before random_init: the clocks run */
void arch_init_devices(void);   /* interrupts, the keyboard, the FPU, the other CPUs */
void machine_halt(int code) __attribute__((noreturn));
void machine_restart(void);     /* returns if it could not */

#endif
