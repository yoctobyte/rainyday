#!/usr/bin/env bash
# tidy-tmp.sh [MINUTES]: remove the work directories the test tools left in
# ${TMPDIR:-/tmp} (rainyday-disk.*, -root, -alpine, -net, -ssh, -selfhost, -blk,
# -usb, -usbnet, -netboot, -ust, -vfio, -hw, -mnic, -tun, -rnic, -carrier, -acpi, -regress, -units, -uapi), the
# caller's own, with nothing in them touched for MINUTES (default 60), so
# none in use goes (a regress's lives for hours, and its directory's own
# time does not change when a file in it is rewritten).
# The tools now remove their own unless run with KEEP=1; this is for those
# kept, and for what older runs left.
set -eu
minutes=${1:-60}
find "${TMPDIR:-/tmp}" -maxdepth 1 -user "$(id -u)" -mmin +"$minutes" \
    \( -name 'rainyday-disk.*' -o -name 'rainyday-root.*' -o -name 'rainyday-alpine.*' -o -name 'rainyday-net.*' \
       -o -name 'rainyday-ssh.*' -o -name 'rainyday-selfhost.*' -o -name 'rainyday-blk.*' -o -name 'rainyday-usb.*' -o -name 'rainyday-usbnet.*' -o -name 'rainyday-netboot.*' \
       -o -name 'rainyday-ust.*' -o -name 'rainyday-vfio.*' -o -name 'rainyday-hw.*' -o -name 'rainyday-mnic.*' -o -name 'rainyday-tun.*' -o -name 'rainyday-rnic.*' -o -name 'rainyday-carrier.*' \
       -o -name 'rainyday-acpi.*' -o -name 'rainyday-regress.*' -o -name 'rainyday-units.*' -o -name 'rainyday-uapi.*' \) -print0 |
    while IFS= read -r -d '' d; do
        [[ -z $(find "$d" -mmin -"$minutes" -print -quit 2>/dev/null) ]] || continue
        rm -rf -- "$d"
        echo "removed $d"
    done
