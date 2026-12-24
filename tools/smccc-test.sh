#!/usr/bin/env bash
# aarch64: Spectre v2's cures (kernel/arch/aarch64/cpu.c): the call to the firmware
# at each change of program, and what clears the branch history on each entry.
# QEMU's firmware has neither call, so tools/smccc-shim.S stands in, once
# with a Cortex-A75's name: the calls must come then, and must not when turned
# off or on QEMU's own. The unit tests given run on each.
#   tools/smccc-test.sh IMAGE     prints "smccc-test: ok"
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
image=$(realpath "$1")
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-smccc.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
shim() {  # shim NAME FLAGS...: $work/NAME, the stand-in and the kernel behind it
  local n=$work/$1; shift
  clang --target=aarch64-unknown-none-elf "$@" -c -o "$n.o" "$here/smccc-shim.S" &&
    ld.lld --image-base=0 -Ttext=0 -o "$n.elf" "$n.o" &&
    { llvm-objcopy -O binary "$n.elf" "$n" 2>/dev/null || llvm-objcopy-21 -O binary "$n.elf" "$n"; } &&
    truncate -s 2M "$n" && cat "$image" >> "$n"
}
shim both && shim a75 -DA75 || exit 1
bad=0
run() {   # run NAME KERNEL ARGS CPU W ~ TEXT: workaround 1's calls seen (0|1), 3's, and what the kernel says of it
  local d=$work/run-$1 w h
  mkdir "$d"
  ARCH=aarch64 KEEP=1 WORK=$d MACHINE=virt,virtualization=on QEMU_CPU="-cpu $4" QEMU_EXTRA="${8:-}" APPEND="$3" TIMEOUT=200 \
    "$here/units.sh" "$2" sigtest threads > "$d/out" 2>&1 || { echo "smccc-test: $1: the tests FAILED"; tail -n 3 "$d/out" "$d/console"; return 1; }
  w=$(tr -cd W < "$d/console" | wc -c) h=$(tr -cd '~' < "$d/console" | wc -c)
  if (( (w > 0) != $5 || (h > 0) != $6 )) || { [[ -n $7 ]] && ! grep -aqF "$7" "$d/console"; } ||
     { [[ -z $7 ]] && grep -aq 'branch history is' "$d/console"; }; then
    echo "smccc-test: $1: FAILED (calls: $w and $h)"; grep -a 'branch\|flaws' "$d/console"; return 1
  fi
  echo "smccc-test: $1 ok (calls: $w and $h)"
}
pids=()
go() { run "$@" & pids+=($!); (( ${#pids[@]} % 4 )) || wait "${pids[@]: -4}"; }
go shim "$work/both" "" cortex-a57 1 0 "(8 branches)"
go shim-pti "$work/both" "pti=on" cortex-a57 1 0 "(8 branches)"
go shim-off "$work/both" "nospectre_v2" cortex-a57 0 0 ""
go a75 "$work/a75" "" cortex-a57 1 1 "(0 branches, the firmware)"
go a75-pti "$work/a75" "pti=on" cortex-a57 1 1 "(0 branches, the firmware)"
go a75-nobhb "$work/a75" "nospectre_bhb" cortex-a57 1 0 ""
go qemu "$image" "" cortex-a57 0 0 ""
go a76 "$image" "" cortex-a76 0 0 "(24 branches)" "-smp 2"
for p in "${pids[@]}"; do wait "$p" || bad=1; done
[[ $bad == 0 ]] && echo "smccc-test: ok"
exit $bad
