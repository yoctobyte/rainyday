# Rainyday kernel, x86-64. Two toolchains build the same sources:
#   make                 with pxx (the goal: no gcc, no as, no ld)
#   make TOOLCHAIN=gcc   with the GNU toolchain (the reference)
#   make TOOLCHAIN=gcc CC=clang   with clang and the GNU linker (also tested)
#   make run             boot build/<toolchain>/rainyday.elf in QEMU, serial console
#   make test            boot it with a pxx-built hello as /init and expect its
#                        output and QEMU exit status 33 (exit 0)
#   make selfhost        boot pxx's source tree and have pxx compile itself
#   make PROFILE=microvm another set of units (config/<profile>.mk; default pc)
#   make check-units     no #if on a CONFIG_ in .c files; ext2's disk fields always converted

TOOLCHAIN ?= pxx
PXX       ?= pascal26
CC        ?= gcc
QEMU      ?= qemu-system-x86_64

# The profile picks the arch and the units (config/<profile>.mk; see
# docs/design.md). A unit is whole files, chosen here; its header gives
# empty stubs when it is off, so callers need no #ifdef.
PROFILE   ?= pc
.DEFAULT_GOAL := all          # (arch.mk may add rules before the first target)
include config/$(PROFILE).mk
# Sizes: a profile may set them (a number); these are the defaults.
CONFIG_NPROC    ?= 512      # the process table's slots, threads included (an XFCE desktop peaks near 120; 19.5 MB at 4096; scans stop at the most used at once: 0043)
CONFIG_LOG_SIZE ?= 65536    # the kernel log's ring (dmesg), bytes
CONFIG_TTY_RING ?= 4096     # a terminal's input and output rings, bytes each
CONFIG_PIPE_SIZE ?= 65536   # a pipe's buffer, bytes (a power of two, at least 4096: PIPE_BUF)
CONFIG_NCONS    ?= 12       # consoles (/dev/tty1..N), each made when first used
CONFIG_PTIMERS  ?= 128      # POSIX timers, all processes together
CONFIG_BCACHE_HASH ?= 4096  # the block cache's hash buckets
CONFIG_NET_LOOP ?= 32       # frames to ourselves, queued
CONFIG_ARP_PENDING ?= 8     # frames waiting for an ARP answer
CONFIG_ND_MAX ?= 32         # IPv6 neighbours known
CONFIG_ND_PENDING ?= 4      # frames waiting for one IPv6 neighbour
CONFIG_NET_DGRAM ?= 65536   # the largest datagram sent whole (UDP, raw, ICMP): more is EMSGSIZE
CONFIG_KPROF_SLOTS ?= 1024  # the sampling profiler's distinct places
CONFIG_KPROF_REPORT ?= 65536    # its report's text, at most
CONFIG_SANDBOX_NS ?= y        # y: unprivileged sandbox-only user namespaces (0209, ns.c); n: none, as before
CONFIG_BIGLOCK  ?= y          # y: the big kernel lock alone (today's kernel); n: finer locks beside it (0192, spin.h)
BUILD     := build/$(TOOLCHAIN)$(if $(filter-out pc,$(PROFILE)),-$(PROFILE))
# include/: the kernel's own stdint.h (fixed widths the same on every arch);
# the portable code includes "asm/<name>.h" (the arch's interface) and
# "config.h" (the units that are on, generated from the profile)
INCLUDES  := -Iinclude -Iarch/$(ARCH)/include -I$(BUILD)/include -I../include/uapi
CONFIG_H  := $(BUILD)/include/config.h
unit = $(if $(filter y,$(strip $(CONFIG_$(1)))),$(2))

# The portable core; each arch adds its own files (arch/$(ARCH)/arch.mk:
# ARCH_SRCS, which lead the image, and how its toolchains compile and link).
CORE_SRCS := main.c kprintf.c lib/string.c lib/crc32c.c uaccess.c mm/pmm.c mm/kmalloc.c $(call unit,MMU,mm/vmalloc.c) mm/vma.c $(call unit,MMU,mm/uvm.c) $(call unit,MMU,mm/oom.c) $(call unit,INVARIANTS,mm/invariants.c) $(call unit,KEYS,keys.c) \
        fs/ramfs.c fs/xattr.c fs/acl.c fs/file.c fs/initramfs.c fs/pipe.c fs/procfs.c tty.c \
        $(call unit,PCI,dev/pci.c dev/hotplug.c) $(call unit,SCREEN,dev/font.c dev/screen.c dev/keys.c) $(call unit,VIRTIO,net/virtio_net.c) $(call unit,E1000,net/e1000.c) net/net.c net/tcp.c net/socket.c net/unix.c dev/blk.c dev/loop.c \
        $(call unit,VIRTIO,$(if $(filter s390x,$(ARCH)),,dev/virtio.c) dev/virtio_blk.c) $(call unit,AHCI,dev/ahci.c) $(call unit,NVME,dev/nvme.c) $(call unit,SDHCI,dev/sdhci.c) $(call unit,NBD,dev/nbd.c) dev/bcache.c fs/ext2.c fs/mount.c $(call unit,OVERLAY,fs/overlay.c) $(call unit,MMU,elf.c) proc.c power.c ktest.c pstore.c rtos.c landlock.c sysrq.c signal.c syscall.c cred.c fs/lock.c dev/blkdev.c dev/rtc.c $(call unit,FB,dev/fb.c) $(call unit,INPUT,dev/input.c dev/uinput.c $(call unit,VIRTIO,dev/virtio_input.c)) $(call unit,VFIO,dev/vfio.c) $(call unit,VFIO_PLATFORM,dev/vfio_platform.c) $(call unit,DRI,dev/dri.c dev/dribuf.c) $(call unit,USBFS,dev/usbfs.c) $(call unit,RULSW,rulsw.c) $(call unit,NTSYNC,ntsync.c) $(call unit,VDSO,vdso.c) net/netlink.c net/fib.c net/addr4.c net/nexthop.c net/ipv6.c net/frag.c net/bridge.c net/veth.c net/vlan.c $(call unit,NFTABLES,net/nft.c) net/packet.c net/sockopt.c net/igmp.c net/tun.c $(call unit,SYSFS,fs/sysfs.c) $(call unit,FUSE,fs/fuse.c) fs/autofs.c fs/event.c fs/inotify.c ptimer.c kprof.c ipc.c pidfd.c $(call unit,PTRACE,ptrace.c) $(call unit,COREDUMP,coredump.c) procvm.c prctl.c bpf.c \
        $(call unit,SECCOMP,seccomp.c) $(call unit,AML,acpi/aml.c acpi/aml_stack.S acpi/acpi_ns.c acpi/ec.c) mqueue.c cgroup.c psi.c $(call unit,BPFDEV,bpfdev.c) $(call unit,MEMCG,memcg.c) $(call unit,SWAP,mm/swap.c) timex.c futex.c madvise.c numa.c random.c ns.c
include arch/$(ARCH)/arch.mk
MEM_SRCS ?= lib/memcpy.c          # (memset, memcpy: an arch.mk may name its own)
SRCS := $(ARCH_SRCS) $(CORE_SRCS) $(MEM_SRCS)
OBJS := $(patsubst %,$(BUILD)/%.o,$(basename $(SRCS)))
HDRS := $(wildcard *.h include/*.h lib/*.h mm/*.h arch/*/*.h arch/*/include/asm/*.h net/*.h dev/*.h acpi/*.h) $(CONFIG_H)


all: $(BUILD)/rainyday.elf

# config.h: one #define per unit that is on (1), and per size its value
$(CONFIG_H): config/$(PROFILE).mk Makefile FORCE   # (written only when it differs: CONFIG_X=y on the command line counts too)
	@mkdir -p $(dir $@)
	@{ echo '/* generated from config/$(PROFILE).mk: the units that are on, the sizes */'; \
	   echo '#define RAINYDAY_TOOLCHAIN "$(TOOLCHAIN)"'; \
	   $(foreach v,$(sort $(filter CONFIG_%,$(.VARIABLES))),$(if $(filter y,$(strip $($(v)))),echo '#define $(v) 1';,$(if $(filter-out n,$(strip $($(v)))),echo '#define $(v) $(strip $($(v)))';))) } > $@.tmp && \
	   { cmp -s $@.tmp $@ && rm -f $@.tmp || mv $@.tmp $@; }

.PHONY: FORCE
FORCE:

$(BUILD)/%.o: %.c $(HDRS) $(TOOL)
	@mkdir -p $(dir $@)
	$(COMPILE)

$(BUILD)/%.o: %.S $(HDRS) $(TOOL)
	@mkdir -p $(dir $@)
	$(COMPILE)

$(BUILD)/rainyday.elf: $(OBJS) $(LINK_DEPS) $(TOOL)
	$(LINK)
	$(LINK_CHECK)
	@ln -sfn rainyday.elf $(BUILD)/nilix.elf    # (the name before 2026-11-18, for scripts that copy it)

# The first program: a pxx-built static hello (userland is always pxx's).
USER_BUILD := build/user
$(USER_BUILD)/hello: ../user/hello.pas
	@mkdir -p $(dir $@)
	$(PXX) $< $@ > /dev/null

# A root filesystem is a newc cpio archive, handed over as the -initrd module.
# The hello root holds the program as /init.
$(USER_BUILD)/hello.cpio: $(USER_BUILD)/hello ../tools/mkcpio.py
	../tools/mkcpio.py $@ init=$< tmp/

QEMU_FLAGS = -kernel $(BUILD)/rainyday.elf -m 1G -serial stdio -display none -no-reboot \
             -device isa-debug-exit,iobase=0xf4,iosize=0x04

run: $(BUILD)/rainyday.elf $(USER_BUILD)/hello.cpio
	$(QEMU) $(QEMU_FLAGS) -initrd $(USER_BUILD)/hello.cpio

test: $(BUILD)/rainyday.elf $(USER_BUILD)/hello.cpio
	@out=$$(timeout 60 $(QEMU) $(QEMU_FLAGS) -initrd $(USER_BUILD)/hello.cpio); rc=$$?; \
	 printf '%s\n' "$$out"; \
	 if echo "$$out" | grep -q 'Hello from user space' && [ $$rc -eq 33 ]; \
	 then echo 'rainyday: PASS ($(TOOLCHAIN))'; \
	 else echo "rainyday: FAIL ($(TOOLCHAIN), qemu status $$rc)"; exit 1; fi

# busybox ash runs tests/sh-basics.sh as init (BUSYBOX: a static pxx-built one)
RAINYDAY_PAYLOAD ?= $(HOME)/rainyday-payload   # (the test payloads: busybox builds, Alpine, ESP-IDF parts)
BUSYBOX ?= $(RAINYDAY_PAYLOAD)/busybox
$(USER_BUILD)/sh.cpio: $(BUSYBOX) ../tests/sh-basics.sh ../tools/mkroot-busybox.sh
	@mkdir -p $(dir $@)
	../tools/mkroot-busybox.sh $@ $(BUSYBOX) ../tests/sh-basics.sh

test-sh: $(BUILD)/rainyday.elf $(USER_BUILD)/sh.cpio
	@out=$$(timeout 60 $(QEMU) $(QEMU_FLAGS) -initrd $(USER_BUILD)/sh.cpio < /dev/null); rc=$$?; \
	 printf '%s\n' "$$out"; \
	 if echo "$$out" | grep -q 'SH-BASICS-DONE' && [ $$rc -eq 33 ]; \
	 then echo 'rainyday: sh PASS ($(TOOLCHAIN))'; \
	 else echo "rainyday: sh FAIL ($(TOOLCHAIN), qemu status $$rc)"; exit 1; fi

# pxx compiles itself on Rainyday; see ../tools/selfhost.sh.
selfhost: $(BUILD)/rainyday.elf
	../tools/selfhost.sh $(BUILD)/rainyday.elf

# the rule from docs/design.md: no #if on a CONFIG_ in a .c file (units are
# chosen as whole files; headers give the stubs). An exception carries
# "unit-ifdef-ok" and a reason on the same line, and its file includes
# "config.h" itself: else the #ifdef sees nothing defined and quietly takes
# the "off" side (mm/kmalloc.c's large-block cache was off so, ticket 0060).
check-units: $(CONFIG_H)
	@bad=$$(grep -nE '^[[:space:]]*#[[:space:]]*(if|ifdef|ifndef|elif)\b.*CONFIG_' $$(find . -name '*.c' -not -path './build/*') | grep -v unit-ifdef-ok); \
	 if [ -n "$$bad" ]; then echo "$$bad"; echo 'check-units: #if on CONFIG_ in .c files (see docs/design.md)'; exit 1; fi; \
	 for f in $$(grep -lE '^[[:space:]]*#[[:space:]]*(if|ifdef|ifndef|elif)\b.*CONFIG_' $$(find . -name '*.c' -not -path './build/*')); do \
	   grep -q '^#include "config.h"' $$f || { echo "$$f: a CONFIG_ #if without its own #include \"config.h\""; exit 1; }; done; \
	 $(CC) -std=gnu11 -ffreestanding -fsyntax-only -w -DDISK_CHECK -I$(BUILD)/include -Iinclude -Iarch/x86_64/include -Iarch/x86_64 -I../include/uapi fs/ext2.c || \
	   { echo 'fs/ext2.c: a disk field used without ld16/ld32/dsk16/dsk32'; exit 1; }; \
	 CC="$(CC)" ../tools/nospec-check.sh $(CURDIR)/$(BUILD)/include || exit 1; \
	 echo 'check-units: ok'

clean:
	rm -rf build

.PHONY: all run test test-sh selfhost check-units clean
