# Rainyday mips: 32-bit big-endian MIPS32 release 2 (a 24K, as in many
# routers), its own files and how it is built (included by the Makefile after
# the profile). boot.S first. clang and lld (TOOLCHAIN=gcc) only.
# The kernel must not touch the FPU's registers (a program's are in them).
ARCH_SRCS := lib/lz.c arch/mips/boot.S arch/mips/entry.S arch/mips/uaccess.S arch/mips/malta_dtb.S arch/mips/canary.c arch/mips/div.c arch/riscv32/atomic64.c \
        arch/mips/cpu.c arch/mips/smp.c arch/mips/insn.c arch/mips/fpemu.c arch/common/softfp.c arch/mips/vm.c arch/mips/timer.c arch/mips/malta.c \
        arch/mips/setup.c arch/mips/thread.c arch/mips/signal.c arch/mips/abi.c arch/mips/cpuinfo.c \
        arch/mips/hibstub.S arch/mips/hibernate.c arch/common/hibernate.c hibimage.c \
        $(call unit,PTRACE,arch/mips/ptrace_regs.c) $(call unit,VDSO,arch/common/vdso32.c)
ARCH_PCI_HOST := arch/mips/malta.c
ARCH_SRCS += arch/common/tlb.c
include arch/common/common.mk

ifneq ($(TOOLCHAIN),gcc)
$(error mips is built with TOOLCHAIN=gcc (clang and lld) only, for now)
endif

MIPS_CC ?= clang --target=mips-linux-gnu -U__linux__     # (built for no system: a header may ask)
MIPS_LD ?= ld.lld
CFLAGS  := -std=c11 -O2 -g -Wall -Wextra -ffreestanding -fno-pic -mno-abicalls -G0 -fstack-protector-strong \
           -march=mips32r2 -mabi=32 -msoft-float -fno-omit-frame-pointer \
           -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-builtin $(INCLUDES)
COMPILE  = $(MIPS_CC) $(CFLAGS) -c $< -o $@
$(BUILD)/arch/mips/canary.o: CFLAGS += -fno-stack-protector
# (the vDSO's code is copied elsewhere: no j or jal)
$(BUILD)/arch/common/vdso32.o: CFLAGS := $(filter-out -fno-pic -mno-abicalls,$(CFLAGS)) -fpic -mabicalls
LINK     = $(MIPS_LD) -static -z max-page-size=0x1000 --build-id=none -T arch/mips/kernel.ld -o $@ $(OBJS)
LINK_DEPS := arch/mips/kernel.ld

# what boots: the ELF file (QEMU -kernel, and most routers' loaders after a mkimage)
all: $(BUILD)/rainyday.elf
