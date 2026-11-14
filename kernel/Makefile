# Gibux kernel, x86-64. Two toolchains build the same sources:
#   make                 with pxx (the goal: no gcc, no as, no ld)
#   make TOOLCHAIN=gcc   with the GNU toolchain (the reference)
#   make TOOLCHAIN=gcc CC=clang   with clang and the GNU linker (also tested)
#   make run             boot build/<toolchain>/gibux.elf in QEMU, serial console
#   make test            boot it with a pxx-built hello as /init and expect its
#                        output and QEMU exit status 33 (exit 0)
#   make selfhost        boot pxx's source tree and have pxx compile itself

TOOLCHAIN ?= pxx
PXX       ?= pascal26
CC        ?= gcc
QEMU      ?= qemu-system-x86_64
BUILD     := build/$(TOOLCHAIN)
# the portable code includes "asm/<name>.h": the arch's interface
INCLUDES  := -Iarch/x86_64/include

# boot.S first: its .multiboot section must land in the first 8 KiB.
SRCS := arch/x86_64/boot.S arch/x86_64/entry.S arch/x86_64/cpu.c arch/x86_64/serial.c arch/x86_64/irq.c arch/x86_64/acpi.c arch/x86_64/apic.c arch/x86_64/smp.c arch/x86_64/trampoline.S arch/x86_64/tsc.c arch/x86_64/screen.c arch/x86_64/kbd.c arch/x86_64/setup.c dev/font.c \
        main.c boot.c kprintf.c lib/string.c mm/pmm.c arch/x86_64/vm.c mm/kmalloc.c mm/uvm.c \
        fs/ramfs.c fs/xattr.c fs/acl.c fs/file.c fs/initramfs.c fs/pipe.c fs/procfs.c tty.c \
        arch/x86_64/pci.c dev/pci.c arch/x86_64/cpuinfo.c arch/x86_64/fpu.c net/virtio_net.c net/e1000.c net/net.c net/tcp.c net/socket.c net/unix.c dev/blk.c dev/loop.c dev/virtio.c dev/virtio_blk.c dev/ahci.c dev/nvme.c dev/bcache.c fs/ext2.c fs/mount.c elf.c proc.c signal.c syscall.c cred.c fs/lock.c dev/blkdev.c dev/rtc.c net/netlink.c net/packet.c fs/sysfs.c fs/event.c fs/inotify.c ptimer.c ipc.c pidfd.c ptrace.c prctl.c bpf.c seccomp.c mqueue.c timex.c futex.c madvise.c numa.c random.c ns.c
OBJS := $(patsubst %,$(BUILD)/%.o,$(basename $(SRCS)))
HDRS := $(wildcard *.h lib/*.h arch/x86_64/*.h arch/x86_64/include/asm/*.h net/*.h dev/*.h)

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

clean:
	rm -rf build

.PHONY: all run test test-sh selfhost clean
