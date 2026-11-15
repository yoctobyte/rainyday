#!/usr/bin/env bash
# tidy-tmp.sh [MINUTES]: remove the work directories the test tools left in
# ${TMPDIR:-/tmp} (gibux-disk.*, -root, -alpine, -net, -ssh, -selfhost, -blk,
# -usb, -ust, -vfio, -hw, -mnic, -acpi, -regress, -units, -uapi), the
# caller's own, untouched for MINUTES (default 60) so none in use goes.
# The tools now remove their own unless run with KEEP=1; this is for those
# kept, and for what older runs left.
set -eu
minutes=${1:-60}
find "${TMPDIR:-/tmp}" -maxdepth 1 -user "$(id -u)" -mmin +"$minutes" \
    \( -name 'gibux-disk.*' -o -name 'gibux-root.*' -o -name 'gibux-alpine.*' -o -name 'gibux-net.*' \
       -o -name 'gibux-ssh.*' -o -name 'gibux-selfhost.*' -o -name 'gibux-blk.*' -o -name 'gibux-usb.*' \
       -o -name 'gibux-ust.*' -o -name 'gibux-vfio.*' -o -name 'gibux-hw.*' -o -name 'gibux-mnic.*' \
       -o -name 'gibux-acpi.*' -o -name 'gibux-regress.*' -o -name 'gibux-units.*' -o -name 'gibux-uapi.*' \) -print0 |
    while IFS= read -r -d '' d; do
        rm -rf -- "$d"
        echo "removed $d"
    done
