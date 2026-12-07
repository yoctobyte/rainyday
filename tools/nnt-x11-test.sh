#!/usr/bin/env bash
# nnt-x11 (NNT's X11 display backend, ticket 0084 M4 step 6) on the host:
# built against libxcb, run under Xvfb by tools/nnt-x11-test.c (NNT's side
# of backend_proto.h), with MIT-SHM and without (PutImage). Needs Xvfb, xwd,
# ImageMagick's convert, libxcb and xcb-shm headers.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/nnt-x11.XXXXXX")
trap '[[ -n ${xvfb:-} ]] && kill "$xvfb" 2>/dev/null; rm -rf -- "$work"' EXIT
cc -O2 -Wall -Wextra -I"$here/../nnt" -o "$work/nnt-x11" "$here/../nnt/nnt-x11.c" $(pkg-config --cflags --libs xcb xcb-shm) || exit 1
cc -O2 -Wall -Wextra -I"$here/../nnt" -o "$work/test" "$here/nnt-x11-test.c" || exit 1
d=${NNT_X11_DISPLAY:-:93}
Xvfb "$d" -screen 0 640x480x24 -br -nolisten tcp > "$work/xvfb.log" 2>&1 &
xvfb=$!
for i in $(seq 50); do DISPLAY=$d xdpyinfo >/dev/null 2>&1 && break; sleep 0.1; done
ok=1
echo "== MIT-SHM"; DISPLAY=$d "$work/test" "$work/nnt-x11" || ok=0
echo "== PutImage"; DISPLAY=$d NNT_X11_NOSHM=1 "$work/test" "$work/nnt-x11" || ok=0
[[ $ok == 1 ]] && echo "nnt-x11-test.sh: PASS" || { echo "nnt-x11-test.sh: FAILED"; exit 1; }
