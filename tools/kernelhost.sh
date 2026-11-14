#!/usr/bin/env bash
# The Gibux kernel built on Gibux: Alpine runs on the kernel given, with
# pxx and the kernel's sources added; Alpine's make and pxx build the
# kernel there. The result is taken off the disk afterwards and compared
# with the same build on the host, byte for byte.
#
#   tools/kernelhost.sh KERNEL.elf [OUT.elf]
#   PXX_TREE  the pxx checkout whose compiler/pascal26 and lib/ go in
#             (default ~/pxx); the host's comparison build uses the same
#   JOBS      make -j inside (default 4, with QEMU_EXTRA's -smp)
# OUT.elf (default: in the work dir) is the kernel Gibux built; boot it
# next to see it run.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=${1:?usage: kernelhost.sh KERNEL.elf [OUT.elf]}
PXX_TREE=${PXX_TREE:-$HOME/pxx}
work=$(mktemp -d "${TMPDIR:-/tmp}/gibux-kernelhost.XXXXXX")
[[ ${KEEP:-} == 1 ]] || trap 'rm -rf -- "$work"' EXIT
out=${2:-$work/gibux-built-on-gibux.elf}
tree=$work/root
cp -a "${ALPINE_ROOT:-$HOME/gibix/alpine-mini/root}" "$tree"
# pxx: the binary, and what it finds next to itself (its builtin units in
# compiler/, the library in lib/), as tools/selfhost.sh lays them out
mkdir -p "$tree/pxx/compiler"
git -C "$PXX_TREE" ls-files compiler lib | (cd "$PXX_TREE" && cpio -pdm --quiet "$tree/pxx")
cp "$PXX_TREE/compiler/pascal26" "$tree/pxx/compiler/"
# the kernel's sources, as committed
mkdir -p "$tree/src"
git -C "$here/.." archive HEAD kernel | tar -x -C "$tree/src"
# the host's build of the same sources with the same compiler
git -C "$here/.." archive HEAD kernel | tar -x -C "$work"
make -s -C "$work/kernel" -j"${JOBS:-4}" PXX="$PXX_TREE/compiler/pascal26" BUILD=build/k > /dev/null
KEEP=1 SPACE=600 WAIT=${WAIT:-900} QEMU_EXTRA="-smp ${JOBS:-4} -m 2G ${QEMU_EXTRA:-}" \
  CMDS="apk add make > /dev/null 2>&1; cd /src/kernel && t0=\$(date +%s); make -j${JOBS:-4} PXX=/pxx/compiler/pascal26 BUILD=build/k > /tmp/make.log 2>&1; echo MAKE-RC=\$? MAKE-SECONDS=\$((\$(date +%s) - t0)); tail -8 /tmp/make.log | sed s/^/MAKE:/; sha256sum build/k/gibux.elf; sync; echo ALP-DONE" \
  TMPDIR="$work" "$here/alpineboot.sh" "$kernel" "$tree" > "$work/console" 2>&1 || true
grep -aE "MAKE-RC|real|user|sys|gibux.elf|ALP-DONE|panic" "$work/console" | grep -v "^alpine-on" || true
disk=$(ls -d "$work"/gibux-alpine.*/disk.img | head -1)
debugfs -R "dump /src/kernel/build/k/gibux.elf $out" "$disk" 2> /dev/null
if cmp -s "$out" "$work/kernel/build/k/gibux.elf"; then
  echo "KERNELHOST: the same as the host's build ($(sha256sum < "$out" | cut -c1-16))"
else
  echo "KERNELHOST: DIFFERS from the host's build"
fi
echo "built on Gibux: $out"
