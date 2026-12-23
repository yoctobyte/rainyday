/* Rainyday arm: the firmware's calls: long psci_hvc(fn, a, b, c), psci_smc
   (setup.c, psci()) */
        .syntax unified
        .arch   armv7-a
        .arch_extension virt
        .arch_extension sec
        .arm
        .text
        .globl  psci_hvc, psci_smc
psci_hvc:
        hvc     #0
        bx      lr
psci_smc:
        smc     #0
        bx      lr
