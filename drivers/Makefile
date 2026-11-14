# Gibux userland drivers. make [CC=gcc] ; the programs land in build/.
# (pxx builds them too once its headers have what <linux/vfio.h> needs.)
CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra
LDFLAGS ?= -static -pthread

all: build/vfiodev_test build/usbhid

build/vfiodev_test: lib/vfiodev_test.c lib/vfiodev.c lib/vfiodev.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ lib/vfiodev_test.c lib/vfiodev.c

build/usbhid: usbhid/usbhid.c usbhid/xhci.c usbhid/xhci.h usbhid/hid.c usbhid/hid.h \
              lib/vfiodev.c lib/vfiodev.h lib/uinputdev.c lib/uinputdev.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ usbhid/usbhid.c usbhid/xhci.c usbhid/hid.c lib/vfiodev.c lib/uinputdev.c

clean:
	rm -r -f build

.PHONY: all clean
