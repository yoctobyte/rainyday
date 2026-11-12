# Gibux kernel, x86-64. Two toolchains build the same sources:
#   make                 with pxx (the goal: no gcc, no as, no ld)
#   make TOOLCHAIN=gcc   with the GNU toolchain (the reference)
#   make run / make test boot build/gibux.elf in QEMU on the serial console;
#                        test expects the hello line and QEMU exit status 33.

TOOLCHAIN ?= pxx
PXX       ?= pascal26
CC        ?= gcc
QEMU      ?= qemu-system-x86_64
BUILD     := build/$(TOOLCHAIN)
IMAGE_BASE := 0x100000

SRCS := arch/x86_64/boot.S main.c arch/x86_64/serial.c   # boot.S first
OBJS := $(patsubst %,$(BUILD)/%.o,$(notdir $(basename $(SRCS))))
HDRS := console.h arch/x86_64/io.h

ifeq ($(TOOLCHAIN),gcc)
CFLAGS  := -std=c11 -O2 -Wall -Wextra -ffreestanding -fno-pic -fno-stack-protector \
           -mno-red-zone -mcmodel=small -fno-asynchronous-unwind-tables
COMPILE  = $(CC) $(CFLAGS) -c $< -o $@
LINK     = $(CC) -nostdlib -static -no-pie -Wl,--build-id=none \
           -Wl,-z,max-page-size=0x1000 -Wl,-Ttext-segment=$(IMAGE_BASE) \
           -Wl,-T,arch/x86_64/gnu.ld -o $@ $(OBJS)
else
# --freestanding: no C runtime pulled into the objects, only the freestanding
# headers (stdint.h, stddef.h, ...); --link with it supplies no _start.
COMPILE  = $(PXX) --emit-obj --freestanding $< $@
LINK     = $(PXX) --link --freestanding --image-base=$(IMAGE_BASE) -o $@ $(OBJS)
endif

all: $(BUILD)/gibux.elf

$(BUILD):
	mkdir -p $@

$(BUILD)/boot.o: arch/x86_64/boot.S | $(BUILD)
	$(COMPILE)
$(BUILD)/main.o: main.c $(HDRS) | $(BUILD)
	$(COMPILE)
$(BUILD)/serial.o: arch/x86_64/serial.c $(HDRS) | $(BUILD)
	$(COMPILE)

$(BUILD)/gibux.elf: $(OBJS) arch/x86_64/gnu.ld
	$(LINK)

QEMU_FLAGS = -kernel $(BUILD)/gibux.elf -serial stdio -display none -no-reboot \
             -device isa-debug-exit,iobase=0xf4,iosize=0x04

run: $(BUILD)/gibux.elf
	$(QEMU) $(QEMU_FLAGS)

test: $(BUILD)/gibux.elf
	@out=$$(timeout 30 $(QEMU) $(QEMU_FLAGS)); rc=$$?; \
	 printf '%s\n' "$$out"; \
	 if echo "$$out" | grep -q 'Hello from Gibux' && [ $$rc -eq 33 ]; \
	 then echo 'gibux: PASS ($(TOOLCHAIN))'; \
	 else echo "gibux: FAIL ($(TOOLCHAIN), qemu status $$rc)"; exit 1; fi

clean:
	rm -rf build

.PHONY: all run test clean
