#!/usr/bin/env bash
# What a Raspberry Pi 1 or Zero (W) starts Rainyday from: a directory to copy
# to the SD card's first partition (FAT), or for rpiboot -d (a Zero takes it
# over its USB port, without a card).
#   tools/mkpi.sh DIR FIRMWARE INITRAMFS [IMAGE]
# FIRMWARE: a directory with the Raspberry Pi's own bootcode.bin, start.elf,
# fixup.dat and the board's bcm2708-rpi-*.dtb (a Raspberry Pi OS or Alpine
# boot partition has them; they are not ours to give). IMAGE: default
# kernel/build/gcc-armv6/Image. CMDLINE=: the kernel's command line.
# The console is on the pins, 115200 baud: GPIO 14 (pin 8) its output, 15 (pin
# 10) its input, 3.3 V only, ground on pin 6; and the screen, if there is one.
# Nothing there: make -C kernel TOOLCHAIN=gcc PROFILE=armv6 CONFIG_EARLY_SERIAL=y
# has a letter for each first step (arch/armv6/boot.S).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
[[ $# -ge 3 ]] || { sed -n '2,/^set/p' "$0" | grep '^#' | cut -c3-; exit 2; }
out=$1 fw=$2 initramfs=$3 image=${4:-$here/../kernel/build/gcc-armv6/Image}
for f in bootcode.bin start.elf fixup.dat; do [[ -s $fw/$f ]] || { echo "mkpi: no $fw/$f"; exit 1; }; done
compgen -G "$fw/bcm2708-rpi-*.dtb" > /dev/null || { echo "mkpi: no device tree (bcm2708-rpi-*.dtb) in $fw"; exit 1; }
# the header of a zImage, as the kernel's armv6 image has it
[[ $(od -An -tx4 -j36 -N4 "$image" | tr -d ' ') == 016f2818 ]] || { echo "mkpi: $image is no ARM kernel image"; exit 1; }
mkdir -p "$out"
cp "$fw"/{bootcode.bin,start.elf,fixup.dat} "$fw"/bcm2708-rpi-*.dtb "$out/"
cp "$image" "$out/rainyday.img"
cp "$initramfs" "$out/initramfs"
echo "${CMDLINE:-}" > "$out/cmdline.txt"
cat > "$out/config.txt" <<'EOC'
# Rainyday (tools/mkpi.sh)
kernel=rainyday.img
# (not "followkernel": the kernel's own zeroed memory is there)
initramfs initramfs 0x02000000
enable_uart=1
gpu_mem=64
disable_splash=1
boot_delay=0
EOC
echo "mkpi: $out: $(du -sh "$out" | cut -f1)"
