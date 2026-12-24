#!/usr/bin/env bash
# Build the kernel with a given pxx and boot it at 4 CPUs under KVM, as
# the Pixx ISO boots (q35, -cpu host, e1000e, xHCI): "good" when the APs
# came up ("4 CPUs online"), "bad" when the machine reset or hung first.
# Made for bisecting pxx (the AP triple fault with pxx 2aee03b725).
#   tools/smpbootcheck.sh PXX [INITRD]
# PXX: the compiler (.../compiler/pascal26). INITRD: any Rainyday
# initramfs; without one the boot ends before the APs are started. By
# default the one in the Pixx ISO on seven, taken out with 7z.
# SMP (default 4), T (seconds, default 60). Exit 0 good, 1 bad, 2 no build.
set -uo pipefail
pxx=${1:?usage: tools/smpbootcheck.sh PXX [INITRD]}
initrd=${2:-}
here=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/smpboot.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
if [[ -z $initrd ]]; then
  iso=/home/seven/testing/jobs/20261224-090457-95ff/out/full.iso
  7z e -o"$work" "$iso" boot/initrd >/dev/null 2>&1 || { echo "no initrd (give one)"; exit 2; }
  initrd=$work/initrd
fi
build=$work/build
make -C "$here/kernel" -j"$(nproc)" TOOLCHAIN=pxx PXX="$pxx" BUILD="$build" > "$work/make.log" 2>&1 ||
  { grep -i error "$work/make.log" | head -5; echo "build failed"; exit 2; }
timeout -k 5 "${T:-60}" qemu-system-x86_64 -m 3072 -smp "${SMP:-4}" -nographic -no-reboot -machine q35 \
  -enable-kvm -cpu host -netdev user,id=n0 -device e1000e,netdev=n0 -device qemu-xhci -device usb-kbd \
  -kernel "$build/rainyday.elf" -initrd "$initrd" -append "nodisx.kernel=rainyday nodisx.mode=install" \
  > "$work/serial" 2>&1 < /dev/null
st=$?
if tr -d '\r' < "$work/serial" | grep -aq "CPUs online"; then
  echo "good: $(tr -d '\r' < "$work/serial" | grep -a -m1 'CPUs online')"; exit 0
fi
echo "bad (qemu $st: 0 is a reset with -no-reboot, 124 a hang); the serial's end:"
tr -d '\r' < "$work/serial" | grep -a rainyday | tail -3
exit 1
