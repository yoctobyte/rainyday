# Rainyday loongarch64: its own files and how it is built (included by the
# Makefile after the profile). clang and lld (TOOLCHAIN=gcc). pxx: not yet
# (ticket 0167).
# The kernel must not touch the floating-point registers (a program's are in
# them): the ABI without them; fpu.S alone names them.
ARCH_SRCS := lib/lz.c arch/loongarch64/boot.S arch/loongarch64/entry.S arch/loongarch64/uaccess.S arch/loongarch64/fpu.S arch/loongarch64/canary.c \
        arch/loongarch64/cpu.c arch/loongarch64/vm.c arch/loongarch64/eiointc.c arch/loongarch64/timer.c arch/loongarch64/smp.c \
        arch/loongarch64/setup.c arch/loongarch64/thread.c arch/loongarch64/signal.c arch/loongarch64/cpuinfo.c \
        arch/common/efi_stub.c arch/common/firmware.c arch/loongarch64/efi_acpi.c $(call unit,AML,arch/common/acpi_aml.c) \
        $(call unit,PTRACE,arch/loongarch64/ptrace_regs.c) $(call unit,VDSO,arch/loongarch64/vdso.S)
ARCH_SRCS += arch/common/tlb.c arch/loongarch64/hibstub.S arch/loongarch64/hibernate.c arch/common/hibernate.c hibimage.c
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
# (they run where the firmware puts them: no tables of addresses)
$(BUILD)/arch/common/efi_stub.o $(BUILD)/arch/loongarch64/efi_acpi.o: CFLAGS += -fno-stack-protector -fno-jump-tables
$(BUILD)/arch/loongarch64/fpu.o: CFLAGS := $(subst -msoft-float,-mfpu=64 -mlasx,$(CFLAGS))
LINK     = $(LOONGARCH64_LD) -static --no-relax -z max-page-size=0x1000 --build-id=none -T arch/loongarch64/kernel.ld -o $@ $(OBJS)
LINK_DEPS := arch/loongarch64/kernel.ld

# what boots: Linux's Image for this architecture, by UEFI or QEMU's -kernel (from 10.0 on; the ELF file with any)
all: $(BUILD)/Image
$(BUILD)/Image: $(BUILD)/rainyday.elf
	$(OBJCOPY) -O binary --pad-to 0x9000000000900000 $< $@
