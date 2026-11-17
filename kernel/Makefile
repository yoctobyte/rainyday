# Gibux kernel, x86-64. Two toolchains build the same sources:
#   make                 with pxx (the goal: no gcc, no as, no ld)
#   make TOOLCHAIN=gcc   with the GNU toolchain (the reference)
#   make TOOLCHAIN=gcc CC=clang   with clang and the GNU linker (also tested)
#   make run             boot build/<toolchain>/gibux.elf in QEMU, serial console
#   make test            boot it with a pxx-built hello as /init and expect its
#                        output and QEMU exit status 33 (exit 0)
#   make selfhost        boot pxx's source tree and have pxx compile itself
#   make PROFILE=microvm another set of units (config/<profile>.mk; default pc)
#   make check-units     no #if on a CONFIG_ in .c files

TOOLCHAIN ?= pxx
PXX       ?= pascal26
CC        ?= gcc
QEMU      ?= qemu-system-x86_64

# The profile picks the arch and the units (config/<profile>.mk; see
# docs/design.md). A unit is whole files, chosen here; its header gives
# empty stubs when it is off, so callers need no #ifdef.
PROFILE   ?= pc
include config/$(PROFILE).mk
# Sizes: a profile may set them (a number); these are the defaults.
CONFIG_NPROC    ?= 128      # the process table's slots
CONFIG_LOG_SIZE ?= 65536    # the kernel log's ring (dmesg), bytes
BUILD     := build/$(TOOLCHAIN)$(if $(filter-out pc,$(PROFILE)),-$(PROFILE))
# include/: the kernel's own stdint.h (fixed widths the same on every arch);
# the portable code includes "asm/<name>.h" (the arch's interface) and
# "config.h" (the units that are on, generated from the profile)
INCLUDES  := -Iinclude -Iarch/$(ARCH)/include -I$(BUILD)/include -I../include/uapi
CONFIG_H  := $(BUILD)/include/config.h
unit = $(if $(filter y,$(strip $(CONFIG_$(1)))),$(2))

# boot.S first: its .multiboot section must land in the first 8 KiB.
SRCS := arch/x86_64/boot.S arch/x86_64/entry.S arch/x86_64/cpu.c arch/x86_64/serial.c arch/x86_64/irq.c arch/x86_64/acpi.c arch/x86_64/apic.c arch/x86_64/smp.c arch/x86_64/trampoline.S arch/x86_64/tsc.c \
        $(call unit,SCREEN,arch/x86_64/screen.c arch/x86_64/kbd.c) arch/x86_64/setup.c $(call unit,SCREEN,dev/font.c) \
        main.c boot.c kprintf.c lib/string.c mm/pmm.c arch/x86_64/vm.c mm/kmalloc.c mm/vmalloc.c mm/vma.c mm/uvm.c \
        fs/ramfs.c fs/xattr.c fs/acl.c fs/file.c fs/initramfs.c fs/pipe.c fs/procfs.c tty.c \
        $(call unit,PCI,arch/x86_64/pci.c dev/pci.c) arch/x86_64/cpuinfo.c arch/x86_64/fpu.c $(call unit,VIRTIO,net/virtio_net.c) $(call unit,E1000,net/e1000.c) net/net.c net/tcp.c net/socket.c net/unix.c dev/blk.c dev/loop.c \
        $(call unit,VIRTIO,dev/virtio.c dev/virtio_blk.c) $(call unit,AHCI,dev/ahci.c) $(call unit,NVME,dev/nvme.c) $(call unit,NBD,dev/nbd.c) dev/bcache.c fs/ext2.c fs/mount.c elf.c proc.c signal.c syscall.c cred.c fs/lock.c dev/blkdev.c dev/rtc.c $(call unit,FB,dev/fb.c) $(call unit,INPUT,dev/input.c dev/uinput.c) $(call unit,VFIO,dev/vfio.c) $(call unit,IOMMU,arch/x86_64/vtd.c) net/netlink.c net/packet.c net/tun.c fs/sysfs.c fs/event.c fs/inotify.c ptimer.c ipc.c pidfd.c ptrace.c prctl.c bpf.c \
        $(call unit,SECCOMP,seccomp.c) $(call unit,AML,acpi/aml.c acpi/acpi_ns.c acpi/ec.c arch/x86_64/acpi_aml.c arch/x86_64/acpi_os.c) mqueue.c timex.c futex.c madvise.c numa.c random.c ns.c
OBJS := $(patsubst %,$(BUILD)/%.o,$(basename $(SRCS)))
HDRS := $(wildcard *.h include/*.h lib/*.h mm/*.h arch/$(ARCH)/*.h arch/$(ARCH)/include/asm/*.h net/*.h dev/*.h acpi/*.h) $(CONFIG_H)

ifeq ($(TOOLCHAIN),gcc)
CFLAGS  := -std=c11 -O2 -Wall -Wextra -ffreestanding -fno-pic -fno-stack-protector \
           -mno-red-zone -mcmodel=kernel -mgeneral-regs-only \
           -fno-asynchronous-unwind-tables -fno-builtin $(INCLUDES)
COMPILE  = $(CC) $(CFLAGS) -c $< -o $@
LINK     = $(CC) -nostdlib -static -no-pie -Wl,--build-id=none \
           -Wl,-z,max-page-size=0x1000 -Wl,-T,arch/x86_64/gnu.ld -o $@ $(OBJS)
else
# --freestanding: no C runtime pulled into the objects, only the freestanding
# headers (stdint.h, stddef.h, stdarg.h); --link with it supplies no _start.
# The kernel must not touch SSE registers (user state lives there) and lives
# in the top 2 GiB (-mcmodel=kernel); pxx's equivalents are still to come.
COMPILE  = $(PXX) --emit-obj --freestanding $(INCLUDES) $< $@
# a new compiler rebuilds everything (make sees only the sources otherwise)
TOOL    := $(wildcard $(PXX))
LINK     = $(PXX) --link --freestanding --image-base=0xFFFFFFFF80100000 --load-offset=0xFFFFFFFF80000000 \
           -e start32 -o $@ $(OBJS)
endif

all: $(BUILD)/gibux.elf

# config.h: one #define per unit that is on (1), and per size its value
$(CONFIG_H): config/$(PROFILE).mk Makefile
	@mkdir -p $(dir $@)
	@{ echo '/* generated from config/$(PROFILE).mk: the units that are on, the sizes */'; \
	   $(foreach v,$(sort $(filter CONFIG_%,$(.VARIABLES))),$(if $(filter y,$(strip $($(v)))),echo '#define $(v) 1';,$(if $(filter-out n,$(strip $($(v)))),echo '#define $(v) $(strip $($(v)))';))) } > $@.tmp && mv $@.tmp $@

$(BUILD)/%.o: %.c $(HDRS) $(TOOL)
	@mkdir -p $(dir $@)
	$(COMPILE)

$(BUILD)/%.o: %.S $(HDRS) $(TOOL)
	@mkdir -p $(dir $@)
	$(COMPILE)

$(BUILD)/gibux.elf: $(OBJS) arch/x86_64/gnu.ld $(TOOL)
	$(LINK)

# The first program: a pxx-built static hello (userland is always pxx's).
USER_BUILD := build/user
$(USER_BUILD)/hello: ../user/hello.pas
	@mkdir -p $(dir $@)
	$(PXX) $< $@ > /dev/null

# A root filesystem is a newc cpio archive, handed over as the -initrd module.
# The hello root holds the program as /init.
$(USER_BUILD)/hello.cpio: $(USER_BUILD)/hello ../tools/mkcpio.py
	../tools/mkcpio.py $@ init=$< tmp/

QEMU_FLAGS = -kernel $(BUILD)/gibux.elf -m 1G -serial stdio -display none -no-reboot \
             -device isa-debug-exit,iobase=0xf4,iosize=0x04

run: $(BUILD)/gibux.elf $(USER_BUILD)/hello.cpio
	$(QEMU) $(QEMU_FLAGS) -initrd $(USER_BUILD)/hello.cpio

test: $(BUILD)/gibux.elf $(USER_BUILD)/hello.cpio
	@out=$$(timeout 60 $(QEMU) $(QEMU_FLAGS) -initrd $(USER_BUILD)/hello.cpio); rc=$$?; \
	 printf '%s\n' "$$out"; \
	 if echo "$$out" | grep -q 'Hello from user space' && [ $$rc -eq 33 ]; \
	 then echo 'gibux: PASS ($(TOOLCHAIN))'; \
	 else echo "gibux: FAIL ($(TOOLCHAIN), qemu status $$rc)"; exit 1; fi

# busybox ash runs tests/sh-basics.sh as init (BUSYBOX: a static pxx-built one)
BUSYBOX ?= $(HOME)/gibux-payload/busybox
$(USER_BUILD)/sh.cpio: $(BUSYBOX) ../tests/sh-basics.sh ../tools/mkroot-busybox.sh
	@mkdir -p $(dir $@)
	../tools/mkroot-busybox.sh $@ $(BUSYBOX) ../tests/sh-basics.sh

test-sh: $(BUILD)/gibux.elf $(USER_BUILD)/sh.cpio
	@out=$$(timeout 60 $(QEMU) $(QEMU_FLAGS) -initrd $(USER_BUILD)/sh.cpio < /dev/null); rc=$$?; \
	 printf '%s\n' "$$out"; \
	 if echo "$$out" | grep -q 'SH-BASICS-DONE' && [ $$rc -eq 33 ]; \
	 then echo 'gibux: sh PASS ($(TOOLCHAIN))'; \
	 else echo "gibux: sh FAIL ($(TOOLCHAIN), qemu status $$rc)"; exit 1; fi

# pxx compiles itself on Gibux; see ../tools/selfhost.sh.
selfhost: $(BUILD)/gibux.elf
	../tools/selfhost.sh $(BUILD)/gibux.elf

# the rule from docs/design.md: no #if on a CONFIG_ in a .c file (units are
# chosen as whole files; headers give the stubs). An exception carries
# "unit-ifdef-ok" and a reason on the same line.
check-units:
	@bad=$$(grep -nE '^[[:space:]]*#[[:space:]]*(if|ifdef|ifndef|elif)\b.*CONFIG_' $$(find . -name '*.c' -not -path './build/*') | grep -v unit-ifdef-ok); \
	 if [ -n "$$bad" ]; then echo "$$bad"; echo 'check-units: #if on CONFIG_ in .c files (see docs/design.md)'; exit 1; fi; \
	 echo 'check-units: ok'

clean:
	rm -rf build

.PHONY: all run test test-sh selfhost check-units clean
