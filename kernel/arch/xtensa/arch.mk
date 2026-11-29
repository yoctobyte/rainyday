# Rainyday Xtensa (ESP32-S3): its own files and how each toolchain builds it.
# The image is an ESP-IDF app: the stock 2nd-stage bootloader loads it
# (esp32s3.ld says where; ticket 0014).
ARCH_SRCS := arch/xtensa/vectors.S arch/xtensa/entry.S arch/xtensa/start.c arch/xtensa/uart.c \
        arch/xtensa/clock.c arch/xtensa/irq.c arch/xtensa/setup.c arch/xtensa/rtc.c arch/xtensa/thread.c arch/xtensa/signal.c \
        arch/xtensa/boot.c arch/xtensa/cpuinfo.c arch/xtensa/initramfs.S arch/xtensa/psram.c arch/xtensa/window.c arch/xtensa/uaccess.c arch/xtensa/openeth.c arch/xtensa/wifi_osi.c mm/nommu.c mm/nommu_exec.c

# Wi-Fi (0068): WIFI_BLOBS=dir, the directory tools/esp32-wifi-blobs.sh
# prints: Espressif's libraries linked in, their ROM symbols (rom-wifi.ld)
WIFI_BLOBS ?=
ifneq ($(WIFI_BLOBS),)
ARCH_SRCS += arch/xtensa/wifi.c arch/xtensa/wifi_regulatory.c arch/xtensa/wifi_phy_data.c lib/wcrypto.c lib/wpa.c
WIFI_LINK := -L$(WIFI_BLOBS) -Wl,--start-group -lnet80211 -lpp -lcore -lphy -Wl,--end-group $(WIFI_BLOBS)/rom-wifi.ld
else
ARCH_SRCS += arch/xtensa/wifi_none.c
endif

# the initramfs goes into the image (INITRAMFS=file.cpio)
INITRAMFS ?=
# and the command line (CMDLINE="init=/sh trace=all"): a bootloader that
# passes none (cmdline.txt changes only when CMDLINE does)
CMDLINE ?=
$(BUILD)/arch/xtensa/initramfs.o: $(INITRAMFS) $(BUILD)/cmdline.txt
$(BUILD)/arch/xtensa/initramfs.o: EXTRA_FLAGS = $(if $(INITRAMFS),-DINITRAMFS_FILE='"$(abspath $(INITRAMFS))"') \
        -DCMDLINE_FILE='"$(abspath $(BUILD)/cmdline.txt)"'
$(BUILD)/cmdline.txt: FORCE
	@mkdir -p $(@D); printf '%s' '$(CMDLINE)' > $@.new; cmp -s $@.new $@ || cp $@.new $@
.PHONY: FORCE
FORCE:

XTENSA_CC ?= $(firstword $(wildcard $(HOME)/.espressif/tools/xtensa-esp-elf/*/xtensa-esp-elf/bin/xtensa-esp32s3-elf-gcc))

ifeq ($(TOOLCHAIN),gcc)
# -mlongcalls: code in flash calls code in IRAM (and back), farther than CALLn
# reaches; -mtext-section-literals: a function's literals go with it, so IRAM
# code keeps them in IRAM
CFLAGS  := -std=c11 -O2 -Wall -Wextra -ffreestanding -fno-pic -fno-stack-protector \
           -mlongcalls -mtext-section-literals -fno-builtin -g $(INCLUDES)
COMPILE  = $(XTENSA_CC) $(CFLAGS) $(EXTRA_FLAGS) -c $< -o $@
LINK     = $(XTENSA_CC) -nostdlib -static -Wl,--gc-sections -Wl,-T,arch/xtensa/esp32s3.ld -o $@ $(OBJS) $(WIFI_LINK) -lgcc
LINK_DEPS := arch/xtensa/esp32s3.ld
else
# (the .S files go through the Xtensa toolchain's assembler until pxx has
# one for Xtensa)
COMPILE  = $(if $(filter %.S,$<),$(XTENSA_CC) $(INCLUDES) $(EXTRA_FLAGS) -c $< -o $@,$(PXX) --target=esp32s3 --emit-obj --freestanding $(INCLUDES) $< $@)
LINK     = $(XTENSA_CC) -nostdlib -static -Wl,-T,arch/xtensa/esp32s3.ld -o $@ $(OBJS) $(WIFI_LINK) -lgcc
LINK_DEPS := arch/xtensa/esp32s3.ld
endif
