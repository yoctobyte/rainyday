#!/usr/bin/env bash
# pxx compiles itself on Rainyday, and the result must equal the same compile on
# the host, byte for byte.
#
#   tools/selfhost.sh KERNEL.elf
#
# The root filesystem mirrors the host's tree at /pxx (pxx finds its library
# relative to argv[0]): the compiler binary, its sources and lib/. The kernel
# runs   cd /pxx; ./compiler/pascal26 compiler/compiler.pas /tmp/p2
# and at shutdown sends /tmp/p2 out of the second serial line.
#   PXX_TREE   the pxx checkout (default ~/pxx)
#   PXX_BIN    the compiler that runs on Rainyday (default $PXX_TREE/compiler/pascal26)
#   MEM        guest memory (default 3G; pxx peaks near 0.8 GB, plus the ramfs)
set -euo pipefail
kernel=${1:?usage: selfhost.sh KERNEL.elf}
here=$(cd "$(dirname "$0")" && pwd)
PXX_TREE=${PXX_TREE:-$HOME/pxx}
PXX_BIN=${PXX_BIN:-$PXX_TREE/compiler/pascal26}
MEM=${MEM:-3G}
QEMU=${QEMU:-qemu-system-x86_64}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-selfhost.XXXXXX")
# the work dir goes when the run ends; KEEP=1 keeps it, to look at afterwards
[[ ${KEEP:-} == 1 ]] || trap 'rm -rf -- "$work"' EXIT

# the tree: tracked sources of compiler/ and lib/, plus the binary
specs=(tmp/ "pxx/compiler/pascal26=$PXX_BIN")
while IFS= read -r f; do
  specs+=("pxx/$f=$PXX_TREE/$f")
done < <(git -C "$PXX_TREE" ls-files compiler lib)
"$here/mkcpio.py" "$work/root.cpio" "${specs[@]}"
echo "selfhost: root $(du -h "$work/root.cpio" | cut -f1), work dir $work"

accel=()
[[ -r /dev/kvm && -w /dev/kvm ]] && accel=(-enable-kvm -cpu host)

set +e
nice -n 10 timeout "${TIMEOUT:-3600}" "$QEMU" "${accel[@]}" -kernel "$kernel" -m "$MEM" \
  -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  -serial stdio -serial "file:$work/p2" -initrd "$work/root.cpio" \
  -append "cwd=/pxx export=/tmp/p2 -- ./compiler/pascal26 compiler/compiler.pas /tmp/p2" \
  | tee "$work/console.log"
rc=${PIPESTATUS[0]}
set -e
if [[ $rc -ne 33 ]]; then
  echo "selfhost: FAIL (qemu status $rc)"
  exit 1
fi

# the same compile on the host
(cd "$PXX_TREE" && nice -n 10 "$PXX_BIN" compiler/compiler.pas "$work/p2-host" > "$work/host.log")
guest=$(sha256sum < "$work/p2" | cut -d' ' -f1)
host=$(sha256sum < "$work/p2-host" | cut -d' ' -f1)
echo "selfhost: guest p2 $guest ($(stat -c %s "$work/p2") bytes)"
echo "selfhost: host  p2 $host ($(stat -c %s "$work/p2-host") bytes)"
if [[ $guest == "$host" ]]; then
  echo "selfhost: PASS, pxx compiled itself on Rainyday, identical to the host build"
else
  echo "selfhost: FAIL, the outputs differ"
  exit 1
fi
