#!/usr/bin/env bash
# drivers/gpu/mkids.sh [BUILD-DIR]: drivers/gpu/pci-ids.txt, the display controllers
# each drmhost takes, from the drivers' own PCI tables (each binary's --ids), on stdout.
# Kept in the repository so that an image without the binaries still knows which one a
# card needs (ticket 0174). Run it again when an upstream (drivers/gpu/README.md) moves:
#   drivers/gpu/mkids.sh > pci-ids.new && mv pci-ids.new drivers/gpu/pci-ids.txt
# A binary not built keeps its lines from the present table.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
dir=${1:-$here/build}
cat <<'H'
# vendor device subvendor subdevice class mask program (hex, ffff any), the first match
# counts: rainyday-gpud's table. Made by drivers/gpu/mkids.sh from the drivers' tables.
H
for n in radeon amdgpu i915 nouveau virtio; do
  b=$dir/drmhost-$n; [[ $n == radeon ]] && b=$dir/drmhost
  if [[ -x $b ]]; then
    "$b" --ids 2>/dev/null | grep -E '^([0-9a-f]{4} ){4}([0-9a-f]{6} ){2}' | awk -v n="drmhost-$n" '{ $7 = n; print }'
  else
    echo "mkids: no $b: its lines kept" >&2
    grep " drmhost-$n\$" "$here/pci-ids.txt"
  fi
done
