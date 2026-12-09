#!/usr/bin/env bash
# not-x11 (NOT's X11 display backend, ticket 0084 M4 step 6) on the host:
# built against libxcb, run under Xvfb by tools/not-x11-test.c (NOT's side
# of backend_proto.h), with MIT-SHM and without (PutImage). Needs Xvfb, xwd,
# ImageMagick's convert, libxcb and xcb-shm headers; zenity and xdotool for
# the file chooser's last part (skipped without them).
set -uo pipefail
for v in $(compgen -e | grep '^NNT'); do n=NOT${v#NNT}; [[ -n ${!n+x} ]] || export "$n=${!v}"; done   # (the names before 2026-12-08)
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/not-x11.XXXXXX")
trap '[[ -n ${xvfb:-} ]] && kill "$xvfb" 2>/dev/null; rm -rf -- "$work"' EXIT
cc -O2 -Wall -Wextra -I"$here/../not" -o "$work/not-x11" "$here/../not/not-x11.c" $(pkg-config --cflags --libs xcb xcb-shm xcb-shape xcb-xfixes) || exit 1
cc -O2 -Wall -Wextra -I"$here/../not" -o "$work/test" "$here/not-x11-test.c" || exit 1
cc -O2 -Wall -Wextra -o "$work/xclipmini" "$here/xclipmini.c" $(pkg-config --cflags --libs xcb) || exit 1
export XCLIPMINI=$work/xclipmini         # (the clipboard's part: a host program's side)
d=${NOT_X11_DISPLAY:-:93}
unset WAYLAND_DISPLAY                   # (all of it on Xvfb, the file chooser too, never the session's desktop)
Xvfb "$d" -screen 0 640x480x24 -br -nolisten tcp > "$work/xvfb.log" 2>&1 &
xvfb=$!
for i in $(seq 50); do DISPLAY=$d xdpyinfo >/dev/null 2>&1 && break; sleep 0.1; done
cat > "$work/chooser" <<'EOC'
#!/bin/sh
{ printf '%s\n' "$@"; [ -n "${NOT_PARENT_WINDOW-}" ] && echo "parent $NOT_PARENT_WINDOW"; } > "$CHOOSER_ARGS"
case $(head -1 "$CHOOSER_MODE") in cancel) exit 1;; pass) exit 9;; *) cat "$CHOOSER_MODE"; exit 0;; esac
EOC
chmod 755 "$work/chooser"
export NOT_FILE_CHOOSER="$work/chooser" CHOOSER_MODE=$work/mode CHOOSER_ARGS=$work/args   # (the file chooser's test)
export CHOOSER_TRANSIENT=$work/transient
ok=1
echo "== MIT-SHM"; DISPLAY=$d "$work/test" "$work/not-x11" || ok=0
echo "== PutImage"; DISPLAY=$d NOT_X11_NOSHM=1 "$work/test" "$work/not-x11" || ok=0
[[ $ok == 1 ]] && echo "not-x11-test.sh: PASS" || { echo "not-x11-test.sh: FAILED"; exit 1; }
