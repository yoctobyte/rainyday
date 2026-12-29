# Rainyday aarch64: its own files and how it is built (included by the
# Makefile after the profile). boot.S first: the Image's header leads.
# clang and lld (TOOLCHAIN=gcc): any aarch64 GCC does too, with
# AARCH64_CC=aarch64-linux-gnu-gcc. pxx: from e911a838e4 on (PXX=...).
# The kernel must not touch the FP/SIMD registers (a program's are in them).
ARCH_SRCS := lib/lz.c arch/aarch64/boot.S arch/aarch64/entry.S arch/aarch64/uaccess.S arch/aarch64/fpu.S arch/aarch64/hyp.S arch/aarch64/canary.c \
        arch/aarch64/cpu.c arch/aarch64/vm.c arch/common/gic.c arch/aarch64/its.c arch/aarch64/timer.c arch/common/smp_psci.c \
        arch/common/efi_stub.c arch/common/firmware.c arch/aarch64/efi_acpi.c arch/aarch64/setup.c arch/aarch64/thread.c arch/aarch64/signal.c arch/aarch64/cpuinfo.c \
        arch/aarch64/hibstub.S arch/aarch64/hibernate.c arch/common/hibernate.c hibimage.c arch/common/gpio_keys.c \
        $(call unit,AML,arch/common/acpi_aml.c) $(call unit,IOMMU,arch/common/iommu.c arch/aarch64/smmu.c) $(call unit,KVM,arch/aarch64/kvm.c arch/aarch64/vgic.c arch/aarch64/vits.c) $(call unit,PTRACE,arch/aarch64/ptrace_regs.c) $(call unit,VDSO,arch/aarch64/vdso.S)
include arch/common/common.mk
MEM_SRCS := arch/aarch64/memcpy.S

OBJCOPY    ?= $(firstword $(shell for o in llvm-objcopy llvm-objcopy-21 aarch64-linux-gnu-objcopy; do command -v $$o; done) llvm-objcopy)
ifeq ($(TOOLCHAIN),gcc)
AARCH64_CC ?= clang --target=aarch64-linux-gnu
AARCH64_LD ?= ld.lld
CFLAGS  := -std=c11 -O2 -g -Wall -Wextra -ffreestanding -fno-pic -fstack-protector-strong \
           -march=armv8-a -mgeneral-regs-only -mno-outline-atomics -mcmodel=small -fno-omit-frame-pointer \
           -fno-asynchronous-unwind-tables -fno-builtin $(INCLUDES)
COMPILE  = $(AARCH64_CC) $(if $(filter %.S,$<),$(filter-out -mgeneral-regs-only,$(CFLAGS)),$(CFLAGS)) -c $< -o $@
$(BUILD)/arch/aarch64/canary.o: CFLAGS += -fno-stack-protector
$(BUILD)/arch/common/efi_stub.o $(BUILD)/arch/aarch64/efi_acpi.o: CFLAGS += -fno-stack-protector -ffixed-x18     # (x18: the firmware's)
LINK     = $(AARCH64_LD) -static -z max-page-size=0x1000 --build-id=none -T arch/aarch64/kernel.ld -o $@ $(OBJS)
LINK_DEPS := arch/aarch64/kernel.ld
else
# The ELF headers are in the image's first page, so its base is a page below
# KERNEL_VMA; the names are kernel.ld's
SSPFLAGS := -fstack-protector-strong
$(BUILD)/arch/aarch64/canary.o $(BUILD)/arch/common/efi_stub.o $(BUILD)/arch/aarch64/efi_acpi.o: SSPFLAGS := -fno-stack-protector
PXXOPT  ?=
COMPILE  = $(PXX) --target=aarch64 --emit-obj --freestanding $(PXXOPT) $(SSPFLAGS) $(INCLUDES) $< $@
LINK     = $(PXX) --target=aarch64 --link --freestanding --image-base=0xFFFFFFFF7FFFF000 -e _start \
           --defsym=_image_size=_end-_start --defsym=_pe_entry=efi_entry-_start --defsym=_pe_data=__data_start-_start \
           --defsym=_pe_text_size=__data_start-_start-0x1000 --defsym=_pe_data_size=__bss_start-__data_start \
           --defsym=_pe_data_all=_end-__data_start -o $@ $(OBJS)
# (before a939a71553 it loaded d0..d3 at a structure's return: a program's
# v0..v3 lost their upper halves. FP_CHECK=n builds it all the same)
FP_CHECK ?= y
ifeq ($(FP_CHECK),y)
LINK_CHECK = @sh arch/aarch64/fp-check.sh $(patsubst %.c,$(BUILD)/%.o,$(filter %.c,$(SRCS))) || { rm -f $@; exit 1; }
endif
endif

# what boots: the flat Image (QEMU -kernel, U-Boot's booti, a Pi's firmware)
all: $(BUILD)/Image
$(BUILD)/Image: $(BUILD)/rainyday.elf
	$(OBJCOPY) -O binary $< $@
	@truncate -s %8192 $@   # (as kernel.ld ends the .data; the PE header tells it so: firmware refuses a file that ends before; pxx's .data does)
