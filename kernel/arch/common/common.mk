# What the 64-bit machines with an MMU and a device tree share (common.h)
ARCH_SRCS += arch/common/vm.c arch/common/smp.c arch/common/timer.c arch/common/dtb.c arch/common/rtc.c arch/common/serial.c \
        lib/fdt.c $(call unit,PCI,arch/common/pci.c)
INCLUDES += -Iarch/$(ARCH)
