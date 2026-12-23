# Rainyday aarch64: its own files and how it is built (included by the
# Makefile after the profile). boot.S first: the Image's header leads.
# clang and lld (TOOLCHAIN=gcc): any aarch64 GCC does too, with
# AARCH64_CC=aarch64-linux-gnu-gcc. pxx cannot yet (ticket 0167: its aarch64
# code uses FP registers, and its assembler lacks the system instructions).
# The kernel must not touch the FP/SIMD registers (a program's are in them).
ARCH_SRCS := arch/aarch64/boot.S arch/aarch64/entry.S arch/aarch64/uaccess.S arch/aarch64/fpu.S arch/aarch64/canary.c \
        arch/aarch64/cpu.c arch/aarch64/vm.c arch/common/gic.c arch/aarch64/its.c arch/aarch64/timer.c arch/common/smp_psci.c \
        arch/common/efi_stub.c arch/aarch64/efi_acpi.c arch/aarch64/setup.c arch/aarch64/thread.c arch/aarch64/signal.c arch/aarch64/cpuinfo.c \
        $(call unit,AML,arch/aarch64/acpi_aml.c) $(call unit,PTRACE,arch/aarch64/ptrace_regs.c) $(call unit,VDSO,arch/aarch64/vdso.S)
include arch/common/common.mk
MEM_SRCS := arch/aarch64/memcpy.S

ifneq ($(TOOLCHAIN),gcc)
$(error aarch64 is built with TOOLCHAIN=gcc (clang and lld) only, for now)
endif

AARCH64_CC ?= clang --target=aarch64-linux-gnu
AARCH64_LD ?= ld.lld
OBJCOPY    ?= $(firstword $(shell for o in llvm-objcopy llvm-objcopy-21 aarch64-linux-gnu-objcopy; do command -v $$o; done) llvm-objcopy)
CFLAGS  := -std=c11 -O2 -g -Wall -Wextra -ffreestanding -fno-pic -fstack-protector-strong \
           -march=armv8-a -mgeneral-regs-only -mno-outline-atomics -mcmodel=small -fno-omit-frame-pointer \
           -fno-asynchronous-unwind-tables -fno-builtin $(INCLUDES)
COMPILE  = $(AARCH64_CC) $(if $(filter %.S,$<),$(filter-out -mgeneral-regs-only,$(CFLAGS)),$(CFLAGS)) -c $< -o $@
$(BUILD)/arch/aarch64/canary.o: CFLAGS += -fno-stack-protector
$(BUILD)/arch/common/efi_stub.o $(BUILD)/arch/aarch64/efi_acpi.o: CFLAGS += -fno-stack-protector -ffixed-x18     # (x18: the firmware's)
LINK     = $(AARCH64_LD) -static -z max-page-size=0x1000 --build-id=none -T arch/aarch64/kernel.ld -o $@ $(OBJS)
LINK_DEPS := arch/aarch64/kernel.ld

# what boots: the flat Image (QEMU -kernel, U-Boot's booti, a Pi's firmware)
all: $(BUILD)/Image
$(BUILD)/Image: $(BUILD)/rainyday.elf
	$(OBJCOPY) -O binary $< $@
