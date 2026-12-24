# Rainyday userland drivers; the programs land in build/ (gcc) or build-pxx/.
#   make                         with gcc (CC=...: another)
#   make PXX=.../pascal26        with pxx alone (its own C library and linker)
CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra
# Rainyday's own <linux/vfio.h>, uinput.h, seccomp.h, audit.h (the system's
# interface as Rainyday implements it), before the C library's
UAPI := -I../include/uapi
LDFLAGS ?= -static -pthread

USBHID_SRC := usbhid/usbhid.c usbhid/acm.c usbhid/uvc.c usbhid/uac.c lib/alsa.c lib/usbfs.c usbhid/storage.c usbhid/ether.c lib/xhci.c lib/ehci.c lib/ohci.c lib/uhci.c lib/dwc2.c lib/usb.c usbhid/hid.c lib/vfiodev.c lib/uinputdev.c lib/nbdkeeper.c lib/confine.c
USBHID_HDR := lib/usb.h lib/usbfs.h usbhid/acm.h usbhid/uvc.h usbhid/uac.h lib/alsa.h lib/usbhc.h usbhid/hid.h usbhid/storage.h usbhid/ether.h lib/vfiodev.h lib/uinputdev.h lib/nbdkeeper.h lib/confine.h
TEST_SRC   := lib/vfiodev_test.c lib/vfiodev.c
ISOFS_SRC  := isofs/isofs.c lib/confine.c
FATFS_SRC  := fatfs/fatfs.c lib/confine.c
CONFINE_TEST_SRC := lib/confine_test.c lib/confine.c lib/vfiodev.c

ifdef PXX
OUT := build-pxx
# pxx: one object per source (in obj/) (--threadsafe: the library's pthread use), linked by pxx
$(OUT)/obj/%.o: %.c $(USBHID_HDR)
	@mkdir -p $(dir $@)
	$(PXX) --emit-obj --threadsafe $(UAPI) $< $@ > /dev/null
$(OUT)/usbhid: $(addprefix $(OUT)/obj/,$(USBHID_SRC:.c=.o))
	$(PXX) --link --threadsafe -o $@ $^ > /dev/null
$(OUT)/vfiodev_test: $(addprefix $(OUT)/obj/,$(TEST_SRC:.c=.o))
	$(PXX) --link --threadsafe -o $@ $^ > /dev/null
$(OUT)/isofs: $(addprefix $(OUT)/obj/,$(ISOFS_SRC:.c=.o))
	$(PXX) --link --threadsafe -o $@ $^ > /dev/null
$(OUT)/fatfs: $(addprefix $(OUT)/obj/,$(FATFS_SRC:.c=.o))
	$(PXX) --link --threadsafe -o $@ $^ > /dev/null
$(OUT)/confine_test: $(addprefix $(OUT)/obj/,$(CONFINE_TEST_SRC:.c=.o))
	$(PXX) --link --threadsafe -o $@ $^ > /dev/null
else
OUT := build
$(OUT)/usbhid: $(USBHID_SRC) $(USBHID_HDR)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(UAPI) $(LDFLAGS) -o $@ $(USBHID_SRC)
$(OUT)/vfiodev_test: $(TEST_SRC) lib/vfiodev.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(UAPI) $(LDFLAGS) -o $@ $(TEST_SRC)
# isofs: an ISO 9660 disc over FUSE (ticket 0173): the install disc's reader
$(OUT)/isofs: $(ISOFS_SRC) lib/confine.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(UAPI) $(LDFLAGS) -o $@ $(ISOFS_SRC)
# fatfs: FAT12, 16 and 32, read and written, over FUSE (ticket 0181)
$(OUT)/fatfs: $(FATFS_SRC) lib/confine.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(UAPI) $(LDFLAGS) -o $@ $(FATFS_SRC)
$(OUT)/confine_test: $(CONFINE_TEST_SRC) lib/vfiodev.h lib/confine.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(UAPI) $(LDFLAGS) -o $@ $(CONFINE_TEST_SRC)
endif

# rumpnic: NetBSD's wm, igc, re, rge, pcn and vioif (virtio-net) in a rump kernel (drivers/rumpnic), with gcc
# for now, and only when RUMP= names a buildrump.sh obj directory with
# those components built (see docs/rump-nic.md); rumpnic's own hypercalls
# (PCI over vfiodev, the kernel's memory) come before librumpuser.
RUMP_LIBS := sys/rump/dev/lib/libpci_if_wm/librumpdev_pci_if_wm.a sys/rump/dev/lib/libpci_if_pcn/librumpdev_pci_if_pcn.a \
	sys/rump/dev/lib/libpci_if_re/librumpdev_pci_if_re.a sys/rump/dev/lib/libpci_if_rge/librumpdev_pci_if_rge.a \
	sys/rump/dev/lib/libpci_if_igc/librumpdev_pci_if_igc.a \
	sys/rump/dev/lib/libvirtio_if_vioif/librumpdev_virtio_if_vioif.a sys/rump/dev/lib/libpci_virtio/librumpdev_pci_virtio.a \
	sys/rump/dev/lib/libmiiphy/librumpdev_miiphy.a sys/rump/dev/lib/libpci/librumpdev_pci.a \
	sys/rump/net/lib/libbridge/librumpnet_bridge.a sys/rump/net/lib/libvirtif/librumpnet_virtif.a \
	sys/rump/net/lib/liblocal/librumpnet_local.a sys/rump/net/lib/libnetinet/librumpnet_netinet.a \
	sys/rump/net/lib/libnet/librumpnet_net.a \
	lib/librumpnet/librumpnet.a lib/librumpdev/librumpdev.a sys/rump/fs/lib/libnofifovfs/librumpvfs_nofifofs.a \
	lib/librumpvfs/librumpvfs.a lib/librump/librump.a
# RUMPNIC=PATH: where it goes (tools/rump-pxx-build.sh: the one with a pxx-built rump kernel)
RUMPNIC ?= $(OUT)/rumpnic
ifdef RUMP
ifndef PXX
$(RUMPNIC): rumpnic/rumpnic.c lib/rumphost.c lib/rumphost.h lib/vfiodev.c lib/vfiodev.h lib/confine.c lib/confine.h $(addprefix $(RUMP)/,$(RUMP_LIBS))
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I$(RUMP)/dest.stage/usr/include $(UAPI) $(LDFLAGS) -o $@ rumpnic/rumpnic.c lib/rumphost.c lib/vfiodev.c lib/confine.c \
	  -Wl,--whole-archive $(addprefix $(RUMP)/,$(RUMP_LIBS)) -Wl,--no-whole-archive $(RUMP)/lib/librumpuser/librumpuser.a -Wl,--wrap=dlopen
rumpnic: $(RUMPNIC)
endif
endif
# rumpusb: NetBSD's USB stack (xhci, ehci, ohci, uhci, hubs) in a rump kernel (drivers/rumpusb;
# ticket 0080), with gcc; RUMP= as for rumpnic, with libusb and libpci_usbhc built
RUMPUSB_LIBS := sys/rump/dev/lib/libpci_usbhc/librumpdev_pci_usbhc.a sys/rump/dev/lib/libusb/librumpdev_usb.a \
	sys/rump/dev/lib/libpci/librumpdev_pci.a sys/rump/dev/lib/libdisk/librumpdev_disk.a lib/librumpdev/librumpdev.a \
	sys/rump/fs/lib/libnofifovfs/librumpvfs_nofifofs.a lib/librumpvfs/librumpvfs.a lib/librump/librump.a
RUMPUSB ?= $(OUT)/rumpusb
ifdef RUMP
ifndef PXX
$(RUMPUSB): rumpusb/rumpusb.c lib/rumphost.c lib/rumphost.h lib/vfiodev.c lib/vfiodev.h $(addprefix $(RUMP)/,$(RUMPUSB_LIBS))
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I$(RUMP)/dest.stage/usr/include $(UAPI) $(LDFLAGS) -o $@ rumpusb/rumpusb.c lib/rumphost.c lib/vfiodev.c \
	  -Wl,--whole-archive $(addprefix $(RUMP)/,$(RUMPUSB_LIBS)) -Wl,--no-whole-archive $(RUMP)/lib/librumpuser/librumpuser.a -Wl,--wrap=dlopen
rumpusb: $(RUMPUSB)
endif
endif
# rumpfs: removable media's filesystems (NetBSD's cd9660, msdosfs, udf) in a rump kernel, served
# over FUSE (drivers/rumpfs; ticket 0126), with gcc; RUMP= as for rumpnic, with the three built
RUMPFS_LIBS := sys/rump/fs/lib/libcd9660/librumpfs_cd9660.a sys/rump/fs/lib/libmsdos/librumpfs_msdos.a \
	sys/rump/fs/lib/libudf/librumpfs_udf.a sys/rump/fs/lib/libnofifovfs/librumpvfs_nofifofs.a sys/rump/dev/lib/libdisk/librumpdev_disk.a lib/librumpdev/librumpdev.a \
	lib/librumpvfs/librumpvfs.a lib/librump/librump.a
RUMPFS ?= $(OUT)/rumpfs
ifdef RUMP
ifndef PXX
$(RUMPFS): rumpfs/rumpfs.c lib/confine.c lib/confine.h $(addprefix $(RUMP)/,$(RUMPFS_LIBS))
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I$(RUMP)/dest.stage/usr/include $(UAPI) $(LDFLAGS) -o $@ rumpfs/rumpfs.c lib/confine.c \
	  -Wl,--whole-archive $(addprefix $(RUMP)/,$(RUMPFS_LIBS)) -Wl,--no-whole-archive $(RUMP)/lib/librumpuser/librumpuser.a -Wl,--wrap=dlopen
rumpfs: $(RUMPFS)
endif
endif
# the archives rumpnic links, obj-relative (for tools/rump-pxx-build.sh)
rump-libs:
	@echo $(RUMP_LIBS)

all: $(OUT)/vfiodev_test $(OUT)/confine_test $(OUT)/usbhid $(OUT)/isofs $(OUT)/fatfs

clean:
	rm -r -f build build-pxx

.PHONY: all clean rumpnic rumpusb rumpfs rump-libs
.DEFAULT_GOAL := all
