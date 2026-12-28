# Rainyday armv6: an ARM1176 (a Raspberry Pi 1 or Zero), its own files and
# arm's (arch/arm), and how it is built. boot.S first: the image's header
# leads. clang and lld (TOOLCHAIN=gcc) only, as arm.
ARCH_SRCS := lib/lz.c arch/armv6/boot.S arch/arm/entry.S arch/arm/kuser.S arch/arm/uaccess.S arch/arm/fpu.S arch/arm/aeabi.S arch/armv6/div32.S arch/arm/div.c \
        arch/arm/canary.c arch/arm/cpu.c arch/armv6/vm.c arch/armv6/bcm2835.c arch/armv6/vfp11.c arch/armv6/setup.c \
        arch/arm/thread.c arch/common/old32.c arch/arm/signal.c arch/arm/cpuinfo.c arch/arm/flaws.c \
        arch/armv6/hibstub.S arch/armv6/hibernate.c arch/common/hibernate.c hibimage.c \
        arch/common/smp.c arch/common/timer.c arch/common/dtb.c arch/common/rtc.c arch/common/serial.c lib/fdt.c \
        $(call unit,SCREEN,arch/common/bootfb.c) $(call unit,PTRACE,arch/arm/ptrace_regs.c)

ifneq ($(TOOLCHAIN),gcc)
$(error armv6 is built with TOOLCHAIN=gcc (clang and lld) only, for now)
endif

ARM_CC  ?= clang --target=arm-linux-gnueabi
ARM_LD  ?= ld.lld
OBJCOPY ?= $(firstword $(shell for o in llvm-objcopy llvm-objcopy-21 arm-linux-gnueabihf-objcopy; do command -v $$o; done) llvm-objcopy)
CFLAGS  := -std=c11 -O2 -g -Wall -Wextra -ffreestanding -fno-pic -fstack-protector-strong \
           -march=armv6k -mfloat-abi=soft -mfpu=none -marm -fno-omit-frame-pointer \
           -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-builtin $(INCLUDES)
COMPILE  = $(ARM_CC) $(if $(filter %.S,$<),$(filter-out -mfpu=none -mfloat-abi=soft,$(CFLAGS)),$(CFLAGS)) -c $< -o $@
$(BUILD)/arch/arm/canary.o: CFLAGS += -fno-stack-protector
LINK     = $(ARM_LD) -static -z max-page-size=0x1000 --build-id=none -T arch/arm/kernel.ld -o $@ $(OBJS)
LINK_DEPS := arch/arm/kernel.ld

# what boots: the flat Image (QEMU -kernel; a Raspberry Pi's kernel.img)
all: $(BUILD)/Image
$(BUILD)/Image: $(BUILD)/rainyday.elf
	$(OBJCOPY) -O binary $< $@
