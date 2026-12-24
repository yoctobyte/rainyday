/* Rainyday armv6: the BCM2835's SD host controller, for dev/sdhci.c (bcm2835.c) */
#ifndef RAINYDAY_ASM_SDHCI_H
#define RAINYDAY_ASM_SDHCI_H

/* its registers, interrupt and clock, and the card's pins its; -1: none */
int arch_sdhci(volatile uint8_t **regs, int *irq, uint32_t *hz);

#endif
