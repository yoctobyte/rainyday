# Gibux userland drivers; the programs land in build/ (gcc) or build-pxx/.
#   make                         with gcc (CC=...: another)
#   make PXX=.../pascal26        with pxx alone (its own C library and linker)
CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra
# Gibux's own <linux/vfio.h>, uinput.h, seccomp.h, audit.h (the system's
# interface as Gibux implements it), before the C library's
UAPI := -I../include/uapi
LDFLAGS ?= -static -pthread

USBHID_SRC := usbhid/usbhid.c usbhid/storage.c lib/xhci.c lib/ehci.c lib/ohci.c lib/uhci.c lib/usb.c usbhid/hid.c lib/vfiodev.c lib/uinputdev.c lib/nbdkeeper.c
USBHID_HDR := lib/usb.h lib/usbhc.h usbhid/hid.h usbhid/storage.h lib/vfiodev.h lib/uinputdev.h lib/nbdkeeper.h
TEST_SRC   := lib/vfiodev_test.c lib/vfiodev.c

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
else
OUT := build
$(OUT)/usbhid: $(USBHID_SRC) $(USBHID_HDR)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(UAPI) $(LDFLAGS) -o $@ $(USBHID_SRC)
$(OUT)/vfiodev_test: $(TEST_SRC) lib/vfiodev.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(UAPI) $(LDFLAGS) -o $@ $(TEST_SRC)
endif

all: $(OUT)/vfiodev_test $(OUT)/usbhid

clean:
	rm -r -f build build-pxx

.PHONY: all clean
.DEFAULT_GOAL := all
