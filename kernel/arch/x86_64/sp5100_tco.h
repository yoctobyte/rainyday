/* AMD's chipset watchdog (sp5100_tco.c) */
#ifndef RAINYDAY_SP5100_TCO_H
#define RAINYDAY_SP5100_TCO_H
int sp5100_tco_param(const char *v);    /* watchdog=N: seconds, 0 off; -1: not a number it takes */
void sp5100_tco_init(void);             /* found and started, its petting thread made (once init runs) */
void sp5100_tco_stop(void);
int sp5100_tco_seconds(void);           /* watchdog=N as parsed (also Intel's: itco.c) */             /* halt, power off */
#endif
