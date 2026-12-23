# What the 64-bit machines with an MMU and a device tree share (common.h)
ARCH_SRCS += arch/common/vm.c arch/common/smp.c arch/common/timer.c arch/common/dtb.c arch/common/rtc.c \
        lib/fdt.c $(call unit,PCI,arch/common/pci.c) $(call unit,SCREEN,arch/common/bootfb.c)
# an arch with its own console, or way to PCI's configuration space, says so before
ifndef ARCH_CONSOLE
ARCH_SRCS += arch/common/serial.c
endif
ifndef ARCH_PCI_HOST
ARCH_SRCS += $(call unit,PCI,arch/common/ecam.c)
endif
INCLUDES += -Iarch/$(ARCH)
