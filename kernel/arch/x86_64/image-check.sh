#!/bin/sh
# After each link (0194): the kernel's read-only part ends at the page of
# kernel_delta (boot.S's .data), and vm.c's vm_protect_image trusts that
# page to be the writable segment's first. Holds it for either linker
# (GNU ld's gnu.ld, pxx --link). No readelf or nm: nothing checked.
f=$1
command -v readelf >/dev/null && command -v nm >/dev/null || exit 0
rwh=$(readelf -lW "$f" | awk '$1 == "LOAD" && $7 ~ /W/ { print tolower(substr($3, 3)); exit }')
kdh=$(nm "$f" | awk '$3 == "kernel_delta" { print tolower($1); exit }')
[ -n "$rwh" ] && [ -n "$kdh" ] || { echo "$f: no writable segment or no kernel_delta (0194's check)"; exit 1; }
rwp=$(printf '%s' "$rwh" | sed 's/^0*//; s/...$//'); kdp=$(printf '%s' "$kdh" | sed 's/^0*//; s/...$//')
[ "$rwp" = "$kdp" ] && [ "${rwh%000}" != "$rwh" ] && exit 0
echo "$f: kernel_delta ($kdh) is not in the writable segment's first page ($rwh): vm_protect_image would make data read-only (0194)"
exit 1
