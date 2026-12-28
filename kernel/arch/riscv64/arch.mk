# Rainyday riscv64: its own files and how it is built (included by the
# Makefile after the profile). boot.S first: the Image's header leads.
# clang and lld (TOOLCHAIN=gcc): any riscv64 GCC does too, with
# RISCV64_CC=riscv64-linux-gnu-gcc. pxx: not yet (ticket 0167).
# The kernel must not touch the F registers (a program's are in them); no
# linker relaxation, so gp stays the program's too.
ARCH_SRCS := lib/lz.c arch/riscv64/boot.S arch/riscv64/entry.S arch/riscv64/uaccess.S arch/riscv64/fpu.S arch/riscv64/canary.c \
        arch/riscv64/cpu.c arch/riscv64/vm.c arch/riscv64/plic.c arch/riscv64/aia.c arch/riscv64/timer.c arch/riscv64/smp.c \
        arch/riscv64/hibstub.S arch/riscv64/hibernate.c arch/common/hibernate.c hibimage.c \
        arch/common/efi_stub.c arch/common/firmware.c arch/riscv64/efi_acpi.c $(call unit,AML,arch/common/acpi_aml.c) $(call unit,IOMMU,arch/common/iommu.c arch/riscv64/iommu.c) arch/riscv64/setup.c arch/riscv64/thread.c arch/riscv64/signal.c arch/riscv64/cpuinfo.c \
        $(call unit,PTRACE,arch/riscv64/ptrace_regs.c) $(call unit,VDSO,arch/riscv64/vdso.S)
include arch/common/common.mk

ifneq ($(TOOLCHAIN),gcc)
$(error riscv64 is built with TOOLCHAIN=gcc (clang and lld) only, for now)
endif

RISCV64_CC ?= clang --target=riscv64-linux-gnu
RISCV64_LD ?= ld.lld
OBJCOPY    ?= $(firstword $(shell for o in llvm-objcopy llvm-objcopy-21 riscv64-linux-gnu-objcopy; do command -v $$o; done) llvm-objcopy)
CFLAGS  := -std=c11 -O2 -g -Wall -Wextra -ffreestanding -fno-pic -fstack-protector-strong \
           -march=rv64imac_zicsr_zifencei -mabi=lp64 -mcmodel=medany -mno-relax -fno-omit-frame-pointer \
           -fno-asynchronous-unwind-tables -fno-builtin $(INCLUDES)
COMPILE  = $(RISCV64_CC) $(CFLAGS) -c $< -o $@
$(BUILD)/arch/riscv64/canary.o: CFLAGS += -fno-stack-protector
# (they run where the firmware puts them: no tables of addresses)
$(BUILD)/arch/common/efi_stub.o $(BUILD)/arch/riscv64/efi_acpi.o: CFLAGS += -fno-stack-protector -fno-jump-tables
LINK     = $(RISCV64_LD) -static -z max-page-size=0x1000 --build-id=none -T arch/riscv64/kernel.ld -o $@ $(OBJS)
LINK_DEPS := arch/riscv64/kernel.ld

# what boots: the flat Image (QEMU -kernel, U-Boot's booti)
all: $(BUILD)/Image
$(BUILD)/Image: $(BUILD)/rainyday.elf
	$(OBJCOPY) -O binary $< $@
