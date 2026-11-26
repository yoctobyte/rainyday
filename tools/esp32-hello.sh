#!/bin/bash
# Rainyday on the ESP32-S3 with tests/xtensa/hello.c as init (ticket 0014):
# builds the program (gcc, PIE), the initramfs, the kernel, and boots it
# in QEMU.   tools/esp32-hello.sh [program.c] [seconds]
#   TOOLCHAIN=pxx (and PXX=...): the kernel built by pxx (the program stays gcc's)
set -euo pipefail
cd "$(dirname "$0")/.."
cc=$(ls ~/.espressif/tools/xtensa-esp-elf/*/xtensa-esp-elf/bin/xtensa-esp32s3-elf-gcc | head -1)
tc=${TOOLCHAIN:-gcc}
b=kernel/build/$tc-esp32s3-hello
mkdir -p "$b"
src=tests/xtensa/hello.c
case "${1:-}" in *.c) src=$1; shift;; esac
"$cc" -Os -fno-builtin -fPIE -pie -Wl,--no-dynamic-linker -Wl,-T,tests/xtensa/prog.ld -nostdlib -o "$b/hello" "$src"
tools/mkcpio.py --page-align "$b/hello.cpio" init="$b/hello" tmp/ >/dev/null
make -s -C kernel -j3 TOOLCHAIN="$tc" ${PXX:+PXX="$PXX"} PROFILE=esp32s3 BUILD="build/$tc-esp32s3-hello" INITRAMFS="build/$tc-esp32s3-hello/hello.cpio"
tools/esp32run.sh "$b/rainyday.elf" "${1:-10}"
