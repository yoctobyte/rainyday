#!/usr/bin/env bash
# tidy-tmp.sh [MINUTES]: remove the work directories the test tools left in
# ${TMPDIR:-/tmp} (gibux-disk.*, -root, -alpine, -net, -ssh, -selfhost, -blk,
# -usb, -usbnet, -netboot, -ust, -vfio, -hw, -mnic, -tun, -rnic, -carrier, -acpi, -regress, -units, -uapi), the
# caller's own, with nothing in them touched for MINUTES (default 60), so
# none in use goes (a regress's lives for hours, and its directory's own
# time does not change when a file in it is rewritten).
# The tools now remove their own unless run with KEEP=1; this is for those
# kept, and for what older runs left.
set -eu
minutes=${1:-60}
find "${TMPDIR:-/tmp}" -maxdepth 1 -user "$(id -u)" -mmin +"$minutes" \
    \( -name 'gibux-disk.*' -o -name 'gibux-root.*' -o -name 'gibux-alpine.*' -o -name 'gibux-net.*' \
       -o -name 'gibux-ssh.*' -o -name 'gibux-selfhost.*' -o -name 'gibux-blk.*' -o -name 'gibux-usb.*' -o -name 'gibux-usbnet.*' -o -name 'gibux-netboot.*' \
       -o -name 'gibux-ust.*' -o -name 'gibux-vfio.*' -o -name 'gibux-hw.*' -o -name 'gibux-mnic.*' -o -name 'gibux-tun.*' -o -name 'gibux-rnic.*' -o -name 'gibux-carrier.*' \
       -o -name 'gibux-acpi.*' -o -name 'gibux-regress.*' -o -name 'gibux-units.*' -o -name 'gibux-uapi.*' \) -print0 |
    while IFS= read -r -d '' d; do
        [[ -z $(find "$d" -mmin -"$minutes" -print -quit 2>/dev/null) ]] || continue
        rm -rf -- "$d"
        echo "removed $d"
    done
