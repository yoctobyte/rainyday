#!/usr/bin/env bash
# tools/fuzz.sh SEED MINUTES [KERNEL.elf]: random system calls (user/fuzz.c,
# ticket 0055) for MINUTES on a kernel (default the gcc build) with its
# checks on: invariants=64 (the core's invariants, every 64th return to user
# mode), kmalloc.poison=1, uaccess.strict=1. A panic, a broken invariant or
# a hang is a finding: printed with the generation it happened in and the
# line that replays it.
#   GEN=G           start at generation G, and run only that one (a replay;
#                   GENS=N: N from there; TRACE=1: each call printed before
#                   it is made)
#   INV=N           invariants=N (default 64; 0: off)
#   DIFF=1          each generation's first calls' results printed (for
#                   tools/fuzzdiff.py, with OUT=FILE: the console kept there)
# KERNEL may be a Linux one (a vmlinuz, e.g. Alpine's linux-lts): the same
# calls on Linux, its console on ttyS0.
#   QEMU_EXTRA=...  more for QEMU (default -smp 2)
# Prints "fuzz: PASS (...)" or "fuzz: FINDING ...".
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
seed=${1:?SEED}; mins=${2:?MINUTES}
kernel=$(realpath "${3:-$here/../kernel/build/gcc/rainyday.elf}")
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-fuzz.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
gcc -O2 -Wall -static -o "$work/fuzz" "$here/../user/fuzz.c" || exit 1
linux=0; [[ $kernel == *.elf ]] || linux=1
{ echo '#!/bin/ash'
  [[ $linux == 1 ]] && echo 'export PATH=/bin:/sbin; mkdir -p /dev /sys; mount -t devtmpfs dev /dev; exec </dev/console >/dev/console 2>&1'
  printf 'mount -t tmpfs tmpfs /tmp 2>/dev/null\nmkdir -p /proc; mount -t proc proc /proc 2>/dev/null\ncd /tmp\n/bin/fuzz\necho FUZZ-DONE\n'
  [[ $linux == 1 ]] && echo 'poweroff -f'; } > "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/f.cpio" "${BUSYBOX:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox}" "$work/run.sh" "bin/fuzz=$work/fuzz" >/dev/null
cl="invariants=${INV:-64} kmalloc.poison=1 uaccess.strict=1 fuzz.seed=$seed fuzz.min=$mins"
[[ -n ${GEN:-} ]] && cl+=" fuzz.gen=$GEN fuzz.gens=${GENS:-1} fuzz.trace=${TRACE:-0}"
[[ ${DIFF:-} == 1 ]] && cl+=" fuzz.diff=1"
[[ $linux == 1 ]] && cl="console=ttyS0 quiet fuzz.seed=$seed fuzz.min=$mins${cl#*fuzz.min=$mins}"
# shellcheck disable=SC2086
timeout $((mins * 60 + 120)) nice qemu-system-x86_64 ${QEMU_CPU:--enable-kvm -cpu host} -m 1G ${QEMU_EXTRA:--smp 2} \
  -serial "file:$work/console" -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  -kernel "$kernel" -initrd "$work/f.cpio" -append "$cl" </dev/null >/dev/null 2>&1
[[ -n ${OUT:-} ]] && cp "$work/console" "$OUT"
grep -a '^fuzz: \|^fz ' "$work/console" | tail -40
last=$(grep -a '^fz-gen ' "$work/console" | tail -1 | cut -d' ' -f2)
if grep -aq '^fuzz: ok' "$work/console" && grep -aq FUZZ-DONE "$work/console"; then
  echo "fuzz: PASS (seed $seed, $mins min, $(grep -a '^fuzz: ok' "$work/console" | sed 's/^fuzz: ok //'))"
  exit 0
fi
grep -aiE 'panic|invariant|trap|rip|SMAP|uaccess|poison' "$work/console" | grep -av '^fz' | head -40
[[ ${KEEP:-} == 1 ]] && echo "console: $work/console"
echo "fuzz: FINDING in generation ${last:-?} (replay: GEN=${last:-?} TRACE=1 tools/fuzz.sh $seed 1 $kernel)"
exit 1
