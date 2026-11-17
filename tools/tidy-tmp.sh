#!/usr/bin/env bash
# tidy-tmp.sh [MINUTES]: remove the work directories the test tools left in
# ${TMPDIR:-/tmp} (nilix-disk.*, -root, -alpine, -net, -ssh, -selfhost, -blk,
# -usb, -usbnet, -netboot, -ust, -vfio, -hw, -mnic, -tun, -rnic, -carrier, -acpi, -regress, -units, -uapi), the
# caller's own, with nothing in them touched for MINUTES (default 60), so
# none in use goes (a regress's lives for hours, and its directory's own
# time does not change when a file in it is rewritten).
# The tools now remove their own unless run with KEEP=1; this is for those
# kept, and for what older runs left.
set -eu
minutes=${1:-60}
find "${TMPDIR:-/tmp}" -maxdepth 1 -user "$(id -u)" -mmin +"$minutes" \
    \( -name 'nilix-disk.*' -o -name 'nilix-root.*' -o -name 'nilix-alpine.*' -o -name 'nilix-net.*' \
       -o -name 'nilix-ssh.*' -o -name 'nilix-selfhost.*' -o -name 'nilix-blk.*' -o -name 'nilix-usb.*' -o -name 'nilix-usbnet.*' -o -name 'nilix-netboot.*' \
       -o -name 'nilix-ust.*' -o -name 'nilix-vfio.*' -o -name 'nilix-hw.*' -o -name 'nilix-mnic.*' -o -name 'nilix-tun.*' -o -name 'nilix-rnic.*' -o -name 'nilix-carrier.*' \
       -o -name 'nilix-acpi.*' -o -name 'nilix-regress.*' -o -name 'nilix-units.*' -o -name 'nilix-uapi.*' \) -print0 |
    while IFS= read -r -d '' d; do
        [[ -z $(find "$d" -mmin -"$minutes" -print -quit 2>/dev/null) ]] || continue
        rm -rf -- "$d"
        echo "removed $d"
    done
