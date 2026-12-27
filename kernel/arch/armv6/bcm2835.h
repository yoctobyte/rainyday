/* Rainyday armv6: the BCM2835's parts (bcm2835.c), for setup.c. */
#ifndef RAINYDAY_ARMV6_BCM2835_H
#define RAINYDAY_ARMV6_BCM2835_H

int bcm2835_irq_init(void);             /* -1: the device tree has none */
void bcm2835_timer_ack(void);
void bcm2835_reset(int off);
void bcm2835_irqs_off(void);            /* all of them, and as they were again (hibernation) */
void bcm2835_irqs_on(void);

#endif
