#!/usr/bin/env bash
# not-x11 (NOT's X11 display backend, ticket 0084 M4 step 6) on the host:
# built against libxcb, run under Xvfb by tools/not-x11-test.c (NOT's side
# of backend_proto.h), with MIT-SHM and without (PutImage). Needs Xvfb, xwd,
# ImageMagick's convert, libxcb and xcb-shm headers.
set -uo pipefail
for v in $(compgen -e | grep '^NNT'); do n=NOT${v#NNT}; [[ -n ${!n+x} ]] || export "$n=${!v}"; done   # (the names before 2026-12-08)
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/not-x11.XXXXXX")
trap '[[ -n ${xvfb:-} ]] && kill "$xvfb" 2>/dev/null; rm -rf -- "$work"' EXIT
cc -O2 -Wall -Wextra -I"$here/../not" -o "$work/not-x11" "$here/../not/not-x11.c" $(pkg-config --cflags --libs xcb xcb-shm) || exit 1
cc -O2 -Wall -Wextra -I"$here/../not" -o "$work/test" "$here/not-x11-test.c" || exit 1
d=${NOT_X11_DISPLAY:-:93}
Xvfb "$d" -screen 0 640x480x24 -br -nolisten tcp > "$work/xvfb.log" 2>&1 &
xvfb=$!
for i in $(seq 50); do DISPLAY=$d xdpyinfo >/dev/null 2>&1 && break; sleep 0.1; done
ok=1
echo "== MIT-SHM"; DISPLAY=$d "$work/test" "$work/not-x11" || ok=0
echo "== PutImage"; DISPLAY=$d NOT_X11_NOSHM=1 "$work/test" "$work/not-x11" || ok=0
[[ $ok == 1 ]] && echo "not-x11-test.sh: PASS" || { echo "not-x11-test.sh: FAILED"; exit 1; }
