# Rainyday loongarch64: its own files and how it is built (included by the
# Makefile after the profile). clang and lld (TOOLCHAIN=gcc). pxx: not yet
# (ticket 0167).
# The kernel must not touch the floating-point registers (a program's are in
# them): the ABI without them; fpu.S alone names them.
ARCH_SRCS := arch/loongarch64/boot.S arch/loongarch64/entry.S arch/loongarch64/uaccess.S arch/loongarch64/fpu.S arch/loongarch64/canary.c \
        arch/loongarch64/cpu.c arch/loongarch64/vm.c arch/loongarch64/eiointc.c arch/loongarch64/timer.c arch/loongarch64/smp.c \
        arch/loongarch64/setup.c arch/loongarch64/thread.c arch/loongarch64/signal.c arch/loongarch64/cpuinfo.c \
        $(call unit,PTRACE,arch/loongarch64/ptrace_regs.c) $(call unit,VDSO,arch/loongarch64/vdso.S)
ARCH_SRCS += arch/common/tlb.c
include arch/common/common.mk

ifneq ($(TOOLCHAIN),gcc)
$(error loongarch64 is built with TOOLCHAIN=gcc (clang and lld) only, for now)
endif

LOONGARCH64_CC ?= clang --target=loongarch64-linux-gnusf
LOONGARCH64_LD ?= ld.lld
OBJCOPY    ?= $(firstword $(shell for o in llvm-objcopy llvm-objcopy-21 loongarch64-linux-gnu-objcopy; do command -v $$o; done) llvm-objcopy)
CFLAGS  := -std=c11 -O2 -g -Wall -Wextra -ffreestanding -fno-pic -fstack-protector-strong \
           -march=loongarch64 -mabi=lp64s -msoft-float -mno-relax -fno-omit-frame-pointer \
           -fno-asynchronous-unwind-tables -fno-builtin $(INCLUDES)
COMPILE  = $(LOONGARCH64_CC) $(CFLAGS) -c $< -o $@
$(BUILD)/arch/loongarch64/canary.o: CFLAGS += -fno-stack-protector
$(BUILD)/arch/loongarch64/fpu.o: CFLAGS := $(subst -msoft-float,-mfpu=64 -mlasx,$(CFLAGS))
LINK     = $(LOONGARCH64_LD) -static --no-relax -z max-page-size=0x1000 --build-id=none -T arch/loongarch64/kernel.ld -o $@ $(OBJS)
LINK_DEPS := arch/loongarch64/kernel.ld

# what boots: the ELF file (QEMU -kernel), without the debugger's part
all: $(BUILD)/Image
$(BUILD)/Image: $(BUILD)/rainyday.elf
	$(OBJCOPY) --strip-debug $< $@
