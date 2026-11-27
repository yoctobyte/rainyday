/* Rainyday: system sleep (power.c). */
#ifndef RAINYDAY_POWER_H
#define RAINYDAY_POWER_H
int pm_can_suspend(void);       /* suspend to RAM is there */
long pm_suspend(void);          /* 0: slept and woke; -errno */
#endif
