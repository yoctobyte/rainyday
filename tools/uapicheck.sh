#!/usr/bin/env bash
# include/uapi against Linux: tools/uapi-abi.c built against the host's Linux
# headers and against Rainyday's (with gcc, and with pxx when PXX=... names it);
# every number, size and offset must come out the same.
#   tools/uapicheck.sh
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-uapi.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
gcc -Wall -o "$work/linux" "$here/uapi-abi.c" && "$work/linux" > "$work/linux.txt" || exit 1
gcc -Wall -I "$here/../include/uapi" -o "$work/rainyday" "$here/uapi-abi.c" && "$work/rainyday" > "$work/rainyday.txt" || exit 1
diff "$work/linux.txt" "$work/rainyday.txt" || { echo "uapicheck: FAIL (gcc)"; exit 1; }
n=$(wc -l < "$work/linux.txt")
if [[ -n ${PXX:-} ]]; then
  "$PXX" -I"$here/../include/uapi" "$here/uapi-abi.c" "$work/pxx" > "$work/pxx.log" 2>&1 || { cat "$work/pxx.log"; exit 1; }
  grep -qi "host system" "$work/pxx.log" && { grep -i "host system" "$work/pxx.log"; echo "uapicheck: FAIL (pxx took a host header)"; exit 1; }
  "$work/pxx" > "$work/pxx.txt"
  diff "$work/linux.txt" "$work/pxx.txt" || { echo "uapicheck: FAIL (pxx)"; exit 1; }
fi
echo "uapicheck: ok ($n values equal to Linux's${PXX:+, gcc and pxx})"
