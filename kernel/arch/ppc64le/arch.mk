# Rainyday ppc64le: its own files and how it is built (included by the
# Makefile after the profile). clang and lld (TOOLCHAIN=gcc). pxx: not yet
# (ticket 0167).
# The kernel must not touch the floating-point and vector registers (a
# program's are in them): fpu.S alone names them. (The target is no Linux:
# there clang takes the stack protector's guard from the thread's area, r13.)
ARCH_SRCS := lib/lz.c arch/ppc64le/boot.S arch/ppc64le/entry.S arch/ppc64le/uaccess.S arch/ppc64le/fpu.S arch/ppc64le/canary.c \
        arch/ppc64le/prom.c arch/ppc64le/rtas.c arch/ppc64le/cpu.c arch/ppc64le/vm.c arch/ppc64le/xics.c arch/ppc64le/timer.c \
        arch/ppc64le/smp.c arch/ppc64le/setup.c arch/ppc64le/thread.c arch/ppc64le/signal.c arch/ppc64le/cpuinfo.c \
        arch/ppc64le/hvterm.c arch/ppc64le/abi.c arch/common/tlb.c \
        arch/ppc64le/hibstub.S arch/ppc64le/hibernate.c arch/common/hibernate.c hibimage.c \
        $(call unit,PTRACE,arch/ppc64le/ptrace_regs.c) $(call unit,VDSO,arch/ppc64le/vdso.S)
ARCH_CONSOLE := hvterm
ARCH_PCI_HOST := rtas
include arch/common/common.mk

ifneq ($(TOOLCHAIN),gcc)
$(error ppc64le is built with TOOLCHAIN=gcc (clang and lld) only, for now)
endif

PPC64LE_CC ?= clang --target=powerpc64le-unknown-none-elf
PPC64LE_LD ?= ld.lld
OBJCOPY    ?= $(firstword $(shell for o in llvm-objcopy llvm-objcopy-21 powerpc64le-linux-gnu-objcopy; do command -v $$o; done) llvm-objcopy)
CFLAGS  := -std=c11 -O2 -g -Wall -Wextra -ffreestanding -fno-pic -fstack-protector-strong \
           -mcpu=power9 -mabi=elfv2 -msoft-float -mno-altivec -mno-vsx -fno-omit-frame-pointer \
           -fno-asynchronous-unwind-tables -fno-builtin $(INCLUDES)
COMPILE  = $(PPC64LE_CC) $(CFLAGS) -c $< -o $@
$(BUILD)/arch/ppc64le/canary.o: CFLAGS += -fno-stack-protector
$(BUILD)/arch/ppc64le/fpu.o: CFLAGS := $(filter-out -msoft-float -mno-altivec -mno-vsx,$(CFLAGS))
LINK     = $(PPC64LE_LD) -static -z max-page-size=0x1000 --build-id=none -T arch/ppc64le/kernel.ld -o $@ $(OBJS)
LINK_DEPS := arch/ppc64le/kernel.ld

# what boots: the ELF file (QEMU -kernel), without the debugger's part
all: $(BUILD)/Image
$(BUILD)/Image: $(BUILD)/rainyday.elf
	$(OBJCOPY) --strip-debug $< $@
