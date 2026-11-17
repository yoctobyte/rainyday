#!/bin/bash
# Gibux on the ESP32-S3 in Espressif's QEMU (ticket 0014). Turns the kernel
# ELF into an ESP-IDF app image, puts it in a 4 MB flash file after the
# stock ESP-IDF 2nd-stage bootloader and partition table, and boots it.
#   tools/esp32run.sh KERNEL.elf [seconds]     (default 20)
# Needs: ESP-IDF's tools (esptool, qemu-xtensa) in ~/.espressif; the
# bootloader and partition table of an ESP-IDF v6.0.1 S3 build
# (ESP_BL, default ~/gibux-payload/esp32/idf-v6.0.1). ESP_PARTS: another
# partition table (a larger app partition: the pxx-built kernel is over 1 MB).
set -euo pipefail
elf=$1; secs=${2:-20}
bl=${ESP_BL:-$HOME/gibux-payload/esp32/idf-v6.0.1}
parts=${ESP_PARTS:-$bl/partition-table.bin}
esptool=$(ls ~/.espressif/python_env/*/bin/esptool | head -1)
qemu=$(ls ~/.espressif/tools/qemu-xtensa/*/qemu/bin/qemu-system-xtensa | head -1)
work=$(mktemp -d "${TMPDIR:-/tmp}/gibux-esp32.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
"$esptool" --chip esp32s3 elf2image --flash-mode dio --flash-size 4MB -o "$work/app.bin" "$elf" >/dev/null
"$esptool" --chip esp32s3 merge-bin --fill-flash-size 4MB -o "$work/flash.bin" \
  0x0 "$bl/bootloader.bin" 0x8000 "$parts" 0x10000 "$work/app.bin" >/dev/null
timeout "$secs" "$qemu" -M esp32s3 -m ${PSRAM:-4M} -drive file="$work/flash.bin",if=mtd,format=raw \
  -nographic -serial mon:stdio -monitor none ${QEMU_EXTRA:-} 2>&1 | tr -d '\r' || true
