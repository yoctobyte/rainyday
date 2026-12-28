# Rainyday arm: ARMv7 with LPAE (Cortex-A7, A15, and ARMv8's 32-bit state),
# its own files and how it is built (included by the Makefile after the
# profile). boot.S first: the image's header leads. clang and lld
# (TOOLCHAIN=gcc) only: GCC sign-extends a pointer made a 64-bit integer. pxx:
# not yet (ticket 0167).
# The kernel must not touch the VFP registers (a program's are in them).
ARCH_SRCS := lib/lz.c arch/arm/boot.S arch/arm/entry.S arch/arm/psci.S arch/arm/kuser.S arch/arm/uaccess.S arch/arm/fpu.S arch/arm/aeabi.S arch/arm/div.c arch/arm/canary.c \
        arch/arm/cpu.c arch/arm/vm.c arch/common/gic.c arch/arm/timer.c arch/common/smp_psci.c \
        arch/arm/setup.c arch/arm/thread.c arch/common/old32.c arch/arm/signal.c arch/arm/cpuinfo.c arch/arm/flaws.c \
        arch/arm/hibstub.S arch/arm/hibernate.c arch/common/hibernate.c hibimage.c arch/common/gpio_keys.c \
        $(call unit,PTRACE,arch/arm/ptrace_regs.c) $(call unit,VDSO,arch/common/vdso32.c)
include arch/common/common.mk

ifneq ($(TOOLCHAIN),gcc)
$(error arm is built with TOOLCHAIN=gcc (clang and lld) only, for now)
endif

ARM_CC  ?= clang --target=arm-linux-gnueabi
ARM_LD  ?= ld.lld
OBJCOPY ?= $(firstword $(shell for o in llvm-objcopy llvm-objcopy-21 arm-linux-gnueabihf-objcopy; do command -v $$o; done) llvm-objcopy)
CFLAGS  := -std=c11 -O2 -g -Wall -Wextra -ffreestanding -fno-pic -fstack-protector-strong \
           -march=armv7ve -mfloat-abi=soft -mfpu=none -marm -fno-omit-frame-pointer \
           -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-builtin $(INCLUDES)
COMPILE  = $(ARM_CC) $(if $(filter %.S,$<),$(filter-out -mfpu=none -mfloat-abi=soft,$(CFLAGS)),$(CFLAGS)) -c $< -o $@
$(BUILD)/arch/arm/canary.o: CFLAGS += -fno-stack-protector
LINK     = $(ARM_LD) -static -z max-page-size=0x1000 --build-id=none -T arch/arm/kernel.ld -o $@ $(OBJS)
LINK_DEPS := arch/arm/kernel.ld

# what boots: the flat Image (QEMU -kernel; U-Boot's bootz and a Pi's firmware: it has a zImage's header)
all: $(BUILD)/Image
$(BUILD)/Image: $(BUILD)/rainyday.elf
	$(OBJCOPY) -O binary $< $@
