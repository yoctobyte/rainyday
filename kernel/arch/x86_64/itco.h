/* Intel's chipset watchdog, TCO v2 (itco.c) */
#ifndef RAINYDAY_ITCO_H
#define RAINYDAY_ITCO_H
void itco_set_seconds(int s);           /* watchdog=N (sp5100_tco_param parses it): 0 off */
void itco_init(void);                   /* found and started, its petting thread made */
void itco_stop(void);                   /* halt, power off */
int itco_running(void);
#endif
