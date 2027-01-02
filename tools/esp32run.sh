#!/bin/bash
# Rainyday on the ESP32-S3 in Espressif's QEMU (ticket 0014). Turns the kernel
# ELF into an ESP-IDF app image, puts it in a 4 MB flash file after the
# stock ESP-IDF 2nd-stage bootloader and partition table, and boots it.
#   tools/esp32run.sh KERNEL.elf [seconds]     (default 20; UNTIL=REGEX: stop at a line matching it)
# Needs: ESP-IDF's tools (esptool, qemu-xtensa) in ~/.espressif; the
# bootloader and partition table of an ESP-IDF v6.0.1 S3 build
# (ESP_BL, default $RAINYDAY_PAYLOAD/esp32/idf-v6.0.1). ESP_PARTS: the
# partition table; default $RAINYDAY_PAYLOAD/esp32/partitions-big (a 0x1F0000
# app partition, as on the test board), else the stock one (1 MB).
set -euo pipefail
elf=$1; secs=${2:-20}
bl=${ESP_BL:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/esp32/idf-v6.0.1}
big=${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/esp32/partitions-big/partition-table.bin   # (the test board's table since 2026-11-17)
parts=${ESP_PARTS:-$( [ -f "$big" ] && echo "$big" || echo "$bl/partition-table.bin" )}
esptool=$(ls ~/.espressif/python_env/*/bin/esptool | head -1)
qemu=$(ls ~/.espressif/tools/qemu-xtensa/*/qemu/bin/qemu-system-xtensa | head -1)
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-esp32.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
[ -n "${ESP_PARTS:-}" ] || [ -f "$big" ] || echo "esp32run: no $big: an app partition of 1 MB only" >&2
fl=${FLASH:-4MB}   # (16MB: QEMU only, with the 15 MB app partition of partitions-16m)
[ "$fl" = 16MB ] && [ -z "${ESP_PARTS:-}" ] && parts=${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/esp32/partitions-16m/partition-table.bin
"$esptool" --chip esp32s3 elf2image --flash-mode dio --flash-size "$fl" -o "$work/app.bin" "$elf" >/dev/null
"$esptool" --chip esp32s3 merge-bin --flash-mode dio --flash-size "$fl" --fill-flash-size "$fl" -o "$work/flash.bin" \
  0x0 "$bl/bootloader.bin" 0x8000 "$parts" 0x10000 "$work/app.bin" >/dev/null
if [ -n "${UNTIL:-}" ]; then
  # stop as soon as a line matches UNTIL (an extended regex: the kernel's
  # halt, a panic), not after all the seconds
  timeout "$secs" "$qemu" -M esp32s3 -m ${PSRAM:-4M} -drive file="$work/flash.bin",if=mtd,format=raw \
    -nographic -serial file:"$work/console" -monitor none ${QEMU_EXTRA:-} </dev/null >/dev/null 2>&1 &
  vm=$!
  for _ in $(seq $((secs * 10))); do
    grep -Eq "$UNTIL" "$work/console" 2>/dev/null && break
    kill -0 "$vm" 2>/dev/null || break
    sleep 0.1
  done
  kill "$vm" 2>/dev/null || true; wait "$vm" 2>/dev/null || true   # (gone already if its time ran out with ours: set -e)
  tr -d '\r' < "$work/console"
  exit 0
fi
timeout "$secs" "$qemu" -M esp32s3 -m ${PSRAM:-4M} -drive file="$work/flash.bin",if=mtd,format=raw \
  -nographic -serial mon:stdio -monitor none ${QEMU_EXTRA:-} 2>&1 | tr -d '\r' || true
