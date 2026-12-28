# Rainyday x86-64: its own files and how each toolchain builds it (included by
# the Makefile after the profile; unit() and the CONFIG_ values are set).
# boot.S first: its .multiboot section must land in the first 8 KiB.
ARCH_SRCS := lib/lz.c arch/x86_64/boot.S arch/x86_64/entry.S arch/x86_64/uaccess.S arch/x86_64/canary.c arch/x86_64/cpu.c arch/x86_64/serial.c arch/x86_64/irq.c arch/x86_64/acpi.c arch/x86_64/apic.c arch/x86_64/smp.c arch/x86_64/trampoline.S arch/x86_64/s3ctx.S arch/x86_64/tsc.c arch/x86_64/crc32c.S $(call unit,VDSO,arch/x86_64/vdso.S) arch/x86_64/sp5100_tco.c arch/x86_64/itco.c \
        $(call unit,SCREEN,arch/x86_64/kbd.c) arch/x86_64/setup.c arch/x86_64/multiboot.c arch/x86_64/efi.c arch/x86_64/vm.c \
        $(call unit,PCI,arch/x86_64/pci.c) arch/x86_64/cpuinfo.c arch/x86_64/fpu.c arch/x86_64/thread.c arch/x86_64/signal.c $(call unit,PTRACE,arch/x86_64/ptrace_regs.c) \
        $(call unit,KVM,arch/x86_64/kvm.c arch/x86_64/kvm_emul.c arch/x86_64/kvm_lapic.c arch/x86_64/kvm_irqchip.c arch/x86_64/vmx_entry.S) \
        $(call unit,IOMMU,arch/x86_64/vtd.c) $(call unit,AML,arch/x86_64/acpi_aml.c arch/x86_64/acpi_power.c arch/x86_64/acpi_os.c arch/x86_64/suspend.c arch/x86_64/hibmap.c hibimage.c)
MEM_SRCS := arch/x86_64/memcpy.S

ifeq ($(TOOLCHAIN),gcc)
# -fstack-protector-strong with the global guard: canary.c (ticket 0030)
CFLAGS  := -std=c11 -O2 -Wall -Wextra -ffreestanding -fno-pic -fstack-protector-strong -mstack-protector-guard=global \
           -mno-red-zone -mcmodel=kernel -mgeneral-regs-only \
           -fno-asynchronous-unwind-tables -fno-builtin -DRAINYDAY_INLINE_STRING $(INCLUDES)
# retpolines (0163: Spectre v2): indirect branches as calls to retpoline.S's thunks
RETPOLINE := $(if $(shell $(CC) --version 2>/dev/null | grep -i clang),-mretpoline-external-thunk,-mindirect-branch=thunk-extern -mindirect-branch-register)
CFLAGS  += $(RETPOLINE)
ARCH_SRCS += arch/x86_64/retpoline.S
COMPILE  = $(CC) $(CFLAGS) -c $< -o $@
$(BUILD)/arch/x86_64/canary.o: CFLAGS += -fno-stack-protector   # (its frame is open while the guard changes)
LINK     = $(CC) -nostdlib -static -no-pie -Wl,--build-id=none \
           -Wl,-z,max-page-size=0x1000 -Wl,-T,arch/x86_64/gnu.ld -o $@ $(OBJS)
LINK_DEPS := arch/x86_64/gnu.ld
# a multiboot loader copies the file flat (the header's load_addr to
# load_end_addr): each loaded segment's file offset less its address must
# be the same, or .data lands a page off and the boot faults at once
LINK_CHECK = @! command -v readelf >/dev/null || readelf -lW $@ | awk 'function h(x, i, v) { v = 0; x = tolower(substr(x, 3)); \
             for (i = 1; i <= length(x); i++) v = v * 16 + index("0123456789abcdef", substr(x, i, 1)) - 1; return v } \
             $$1 == "LOAD" { d = h($$2) - h($$4) % 4294967296; if (n++ && d != d0) { print "rainyday.elf: segments not flat in the file (a multiboot loader would misplace .data)"; bad = 1 } d0 = d } \
             END { exit bad }' || { rm -f $@; exit 1; }
else
ARCH_SRCS += arch/x86_64/noretpoline.c
# --freestanding: no C runtime pulled into the objects, only the freestanding
# headers (stdint.h, stddef.h, stdarg.h); --link with it supplies no _start.
# The kernel must not touch SSE registers (user state lives there) and lives
# in the top 2 GiB (-mcmodel=kernel); pxx's equivalents are still to come.
# the stack protector as gcc's (pxx latest-4fb6638f1f and later; canary.c)
SSPFLAGS := -fstack-protector-strong -mstack-protector-guard=global
$(BUILD)/arch/x86_64/canary.o: SSPFLAGS := -fno-stack-protector
PXXOPT  ?=
COMPILE  = $(PXX) --emit-obj --freestanding $(PXXOPT) $(SSPFLAGS) $(INCLUDES) $< $@
LINK     = $(PXX) --link --freestanding --image-base=0xFFFFFFFF80100000 --load-offset=0xFFFFFFFF80000000 \
           -e start32 -o $@ $(OBJS)
endif
# the read-only part's end, as vm_protect_image takes it (0194)
ifeq ($(LINK_CHECK),)
LINK_CHECK = @sh arch/x86_64/image-check.sh $@ || { rm -f $@; exit 1; }
else
LINK_CHECK += && sh arch/x86_64/image-check.sh $@ || { rm -f $@; exit 1; }
endif
