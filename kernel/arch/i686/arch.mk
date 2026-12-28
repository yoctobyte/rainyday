# Rainyday i686: a 32-bit PC (its CPU with PAE and FXSR: a Pentium II or
# newer), its own files and how it is built (included by the Makefile after
# the profile). The PC's devices, interrupts, clock and other CPUs are
# arch/x86_64's files, compiled for 32 bits. TOOLCHAIN=gcc only, for now.
X := arch/x86_64
ARCH_SRCS := lib/lz.c arch/i686/boot.S arch/i686/entry.S arch/i686/uaccess.S arch/i686/div.c arch/i686/atomic64.c arch/i686/cpu.c arch/i686/vm.c \
        arch/i686/thread.c arch/common/old32.c arch/i686/signal.c arch/i686/trampoline.S $(call unit,PTRACE,arch/i686/ptrace_regs.c) $(call unit,VDSO,arch/common/vdso32.c) arch/common/vm.c \
        $X/canary.c $X/serial.c $X/irq.c $X/acpi.c $X/apic.c $X/smp.c $X/tsc.c $X/sp5100_tco.c $X/itco.c $X/setup.c \
        $X/multiboot.c $X/cpuinfo.c $X/fpu.c $(call unit,SCREEN,$X/kbd.c) $(call unit,PCI,$X/pci.c) \
        $(call unit,AML,$X/acpi_aml.c $X/acpi_power.c $X/acpi_os.c $X/suspend.c arch/i686/hibmap.c arch/i686/s3ctx.S hibimage.c)
INCLUDES += -Iarch/i686

ifneq ($(TOOLCHAIN),gcc)
$(error i686 is built with TOOLCHAIN=gcc only, for now)
endif

# (-mno-red-zone and the like are 64-bit; 64-bit fields stay aligned to 4,
# as programs have them)
CFLAGS  := -m32 -march=i686 -mtune=generic -std=c11 -O2 -Wall -Wextra -ffreestanding -fno-pic -fstack-protector-strong \
           -mstack-protector-guard=global -mgeneral-regs-only -mpreferred-stack-boundary=2 -fno-omit-frame-pointer \
           -fno-asynchronous-unwind-tables -fno-builtin -DRAINYDAY_INLINE_STRING $(INCLUDES)
COMPILE  = $(CC) $(CFLAGS) -c $< -o $@
$(BUILD)/arch/x86_64/canary.o: CFLAGS += -fno-stack-protector   # (its frame is open while the guard changes)
LINK     = $(CC) -m32 -nostdlib -static -no-pie -Wl,--build-id=none \
           -Wl,-z,max-page-size=0x1000 -Wl,-T,arch/i686/kernel.ld -o $@ $(OBJS)
LINK_DEPS := arch/i686/kernel.ld
