#!/usr/bin/env bash
# The ARM1176's floating point in software (kernel/arch/armv6/vfp11.c) next to
# a CPU's that does all of it: vfptest.c, built for ARM and run by qemu-arm
# (or natively, RUN=, on an ARM that has VFPv3 or later).
#   tools/vfptest.sh [INSTRUCTIONS each] [PARTS]     default 1000000, 4; prints "vfptest: ok"
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-vfp.XXXXXX") || exit 1
trap 'rm -r -f -- "$work"' EXIT
inc=$here/../kernel/arch
ARCH=armv6 "$here/arch-cc.sh" -O2 -Wall -Wextra -Wno-overflow -idirafter "$inc/armv6/include" -I"$inc/armv6" -o "$work/t" "$here/vfptest.c" || exit 1
pids=() bad=0
for ((i = 1; i <= ${2:-4}; i++)); do ${RUN-qemu-arm} "$work/t" "${1:-1000000}" "$i" > "$work/$i" & pids+=($!); done
for p in "${pids[@]}"; do wait "$p" || bad=1; done
grep -hv ': ok$' "$work"/[0-9]*
(( bad )) && { echo "vfptest: FAIL"; exit 1; }
echo "vfptest: ok"
