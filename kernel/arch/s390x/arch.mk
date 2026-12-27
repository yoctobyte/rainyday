# Rainyday s390x: its own files and how it is built (included by the Makefile
# after the profile). clang and lld (TOOLCHAIN=gcc) only.
# The kernel must not touch the floating-point registers (a program's are in
# them); fpu.S alone names them. bootmap.c runs before the addresses the
# image is linked for are there.
ARCH_SRCS := lib/lz.c arch/s390x/boot.S arch/s390x/entry.S arch/s390x/uaccess.S arch/s390x/fpu.S arch/s390x/bootmap.c arch/s390x/canary.c \
        arch/s390x/cpu.c arch/s390x/vm.c arch/s390x/irq.c arch/s390x/sclp.c arch/s390x/timer.c arch/s390x/smp.c \
        arch/s390x/setup.c arch/s390x/thread.c arch/s390x/signal.c arch/s390x/cpuinfo.c \
        arch/s390x/hibstub.S arch/s390x/hibernate.c arch/common/hibernate.c hibimage.c \
        $(call unit,PTRACE,arch/s390x/ptrace_regs.c) $(call unit,VDSO,arch/s390x/vdso.S) $(call unit,VIRTIO,arch/s390x/virtio_ccw.c) \
        $(call unit,SCREEN,arch/common/bootfb.c) arch/common/smp.c arch/common/timer.c arch/common/rtc.c lib/fdt.c
INCLUDES += -Iarch/s390x

ifneq ($(TOOLCHAIN),gcc)
$(error s390x is built with TOOLCHAIN=gcc (clang and lld) only, for now)
endif

S390X_CC ?= clang --target=s390x-linux-gnu -U__linux__
S390X_LD ?= ld.lld
CFLAGS  := -std=c11 -O2 -g -Wall -Wextra -ffreestanding -fno-pic -fstack-protector-strong \
           -march=z13 -msoft-float -mbackchain -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-builtin $(INCLUDES)
COMPILE  = $(S390X_CC) $(CFLAGS) -c $< -o $@
$(BUILD)/arch/s390x/canary.o $(BUILD)/arch/s390x/bootmap.o: CFLAGS += -fno-stack-protector
LINK     = $(S390X_LD) -static -z max-page-size=0x1000 --build-id=none -T arch/s390x/kernel.ld -o $@ $(OBJS)
LINK_DEPS := arch/s390x/kernel.ld

# what boots: the ELF file (QEMU -kernel)
all: $(BUILD)/rainyday.elf
