#!/bin/sh
# tools/pxxcases/run.sh [PXX]: the reduced cases of ticket 0158 built with
# gcc -O2 and pxx -O2, each run: time per call, the two side by side.
set -e
P=${1:-${PXX:-pascal26}}
d=$(mktemp -d); trap 'rm -rf -- "${d:?}"' EXIT
here=$(cd "$(dirname "$0")" && pwd)
gcc -O2 -o "$d/g" "$here/cases.c" "$here/callee.c"
"$P" --emit-obj "$here/cases.c" "$d/cases.o" >/dev/null
"$P" --emit-obj "$here/callee.c" "$d/callee.o" >/dev/null
"$P" --link -o "$d/p" "$d/cases.o" "$d/callee.o" >/dev/null
echo "== gcc -O2"; "$d/g"
echo "== pxx -O2"; "$d/p"
