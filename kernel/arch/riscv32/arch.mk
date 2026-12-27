# Rainyday riscv32: a 32-bit RISC-V with Sv32: its own files and riscv64's
# (arch/riscv64), and how it is built. boot.S first: the Image's header
# leads. clang and lld (TOOLCHAIN=gcc) only, as arm.
# The kernel must not touch the F registers (a program's are in them); no
# linker relaxation, so gp stays the program's too.
ARCH_SRCS := lib/lz.c arch/riscv32/boot.S arch/riscv64/entry.S arch/riscv64/uaccess.S arch/riscv64/fpu.S arch/riscv64/canary.c \
        arch/mips/div.c arch/riscv32/atomic64.c arch/riscv32/ram.c \
        arch/riscv64/cpu.c arch/riscv64/vm.c arch/riscv64/plic.c arch/riscv64/aia.c arch/riscv64/timer.c arch/riscv64/smp.c \
        arch/riscv64/setup.c arch/riscv64/thread.c arch/riscv64/signal.c arch/riscv64/cpuinfo.c \
        arch/riscv64/hibstub.S arch/riscv64/hibernate.c arch/common/hibernate.c hibimage.c \
        $(call unit,PTRACE,arch/riscv64/ptrace_regs.c) $(call unit,VDSO,arch/riscv32/vdso.S)
include arch/common/common.mk

ifneq ($(TOOLCHAIN),gcc)
$(error riscv32 is built with TOOLCHAIN=gcc (clang and lld) only, for now)
endif

RISCV32_CC ?= clang --target=riscv32-linux-gnu
RISCV32_LD ?= ld.lld
OBJCOPY    ?= $(firstword $(shell for o in llvm-objcopy llvm-objcopy-21; do command -v $$o; done) llvm-objcopy)
CFLAGS  := -std=c11 -O2 -g -Wall -Wextra -ffreestanding -fno-pic -fstack-protector-strong \
           -march=rv32imac_zicsr_zifencei -mabi=ilp32 -mcmodel=medany -mno-relax -fno-omit-frame-pointer \
           -fno-asynchronous-unwind-tables -fno-builtin -Wno-atomic-alignment $(INCLUDES)
COMPILE  = $(RISCV32_CC) $(CFLAGS) -c $< -o $@
$(BUILD)/arch/riscv64/canary.o: CFLAGS += -fno-stack-protector
LINK     = $(RISCV32_LD) -static -z max-page-size=0x1000 --build-id=none -T arch/riscv32/kernel.ld -o $@ $(OBJS)
LINK_DEPS := arch/riscv32/kernel.ld

# what boots: the flat Image (QEMU -kernel, U-Boot's booti)
all: $(BUILD)/Image
$(BUILD)/Image: $(BUILD)/rainyday.elf
	$(OBJCOPY) -O binary $< $@
