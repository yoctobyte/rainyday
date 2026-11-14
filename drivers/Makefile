# Gibux userland drivers. make [CC=gcc] ; the programs land in build/.
# (pxx builds them too once its headers have what <linux/vfio.h> needs.)
CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra
LDFLAGS ?= -static -pthread

all: build/vfiodev_test

build/vfiodev_test: lib/vfiodev_test.c lib/vfiodev.c lib/vfiodev.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ lib/vfiodev_test.c lib/vfiodev.c

clean:
	rm -r -f build

.PHONY: all clean
