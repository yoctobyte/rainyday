#!/usr/bin/env bash
# aarch64: Spectre v2's cure (kernel/arch/aarch64/cpu.c), the call to the firmware
# at each change of program. QEMU's firmware does not have it, so
# tools/smccc-shim.S stands in: with it the kernel must make the call, and
# with nospectre_v2, or on QEMU's own, must not. The unit tests given run on it.
#   tools/smccc-test.sh IMAGE     prints "smccc-test: ok"
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
image=$(realpath "$1")
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-smccc.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
clang --target=aarch64-unknown-none-elf -c -o "$work/shim.o" "$here/smccc-shim.S" &&
  ld.lld --image-base=0 -Ttext=0 -o "$work/shim.elf" "$work/shim.o" &&
  { llvm-objcopy -O binary "$work/shim.elf" "$work/shim" 2>/dev/null || llvm-objcopy-21 -O binary "$work/shim.elf" "$work/shim"; } || exit 1
truncate -s 2M "$work/shim"; cat "$work/shim" "$image" > "$work/both"
bad=0
run() {   # name kernel args calls(0|1)
  mkdir "$work/run-$1"
  ARCH=aarch64 KEEP=1 WORK=$work/run-$1 MACHINE=virt,virtualization=on QEMU_CPU="-cpu cortex-a57" APPEND="$3" TIMEOUT=100 \
    "$here/units.sh" "$2" sigtest threads > "$work/run-$1/out" 2>&1 || { echo "smccc-test: $1: the tests FAILED"; tail -n 3 "$work/run-$1/out" "$work/run-$1/console"; bad=1; return; }
  local w; w=$(tr -cd W < "$work/run-$1/console" | wc -c)
  local told; told=$(grep -ac 'firmware clears the branch' "$work/run-$1/console")
  if [[ $4 == 1 ]] && (( w < 1 || told != 1 )) || [[ $4 == 0 && $told != 0 ]]; then
    echo "smccc-test: $1: FAILED (W: $w, told: $told)"; bad=1
  else echo "smccc-test: $1 ok (W: $w)"; fi
}
run shim "$work/both" "" 1
run shim-pti "$work/both" "pti=on" 1
run shim-off "$work/both" "nospectre_v2" 0
run qemu "$image" "" 0
[[ $bad == 0 ]] && echo "smccc-test: ok"
exit $bad
