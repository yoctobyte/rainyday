#!/usr/bin/env bash
# not-x11 (NOT's X11 display backend, ticket 0084 M4 step 6) on the host:
# built against libxcb, run under Xvfb by tools/not-x11-test.c (NOT's side
# of backend_proto.h), with MIT-SHM and without (PutImage). Needs Xvfb, xwd,
# ImageMagick's convert, libxcb and xcb-shm headers; zenity and xdotool for
# the file chooser's last part (skipped without them); setxkbmap and
# libXtst for the keyboard layouts' part (skipped without them).
set -uo pipefail
export NOT_PRINT_CUPS=0   # (never the host's printers: 0137)
for v in $(compgen -e | grep '^NNT'); do n=NOT${v#NNT}; [[ -n ${!n+x} ]] || export "$n=${!v}"; done   # (the names before 2026-12-08)
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/not-x11.XXXXXX")
trap '[[ -n ${xvfb:-} ]] && kill "$xvfb" 2>/dev/null; [[ -n ${mockp:-} ]] && kill $mockp 2>/dev/null; [[ -n ${busd:-} ]] && kill $busd 2>/dev/null; rm -rf -- "$work"' EXIT
cc -O2 -Wall -Wextra -I"$here/../not" -o "$work/not-x11" "$here/../not/not-x11.c" $(pkg-config --cflags --libs xcb xcb-shm xcb-shape xcb-xfixes) || exit 1
cc -O2 -Wall -Wextra -I"$here/../not" -o "$work/test" "$here/not-x11-test.c" || exit 1
cc -O2 -Wall -Wextra -o "$work/xclipmini" "$here/xclipmini.c" $(pkg-config --cflags --libs xcb) || exit 1
export XCLIPMINI=$work/xclipmini         # (the clipboard's part: a host program's side)
if cc -O2 -Wall -o "$work/xkeymini" "$here/xkeymini.c" -lXtst -lX11 2>/dev/null && command -v setxkbmap >/dev/null; then
  export XKEYMINI=$work/xkeymini        # (the keyboard's part: layouts, groups, keys by place)
fi
python3 - "$work/img.png" <<'EOP'            # (an image for it: 400x300, zlib's level 1: some 300 KB, INCR's pieces)
import sys, zlib, struct
w, h = 400, 300
raw = b''.join(b'\0' + bytes(((x * 7 + y * 13) ^ (x * y)) & 255 for x in range(w * 3)) for y in range(h))
c = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
open(sys.argv[1], 'wb').write(b'\x89PNG\r\n\x1a\n' + c(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                              c(b'IDAT', zlib.compress(raw, 1)) + c(b'IEND', b''))
EOP
export CLIPIMG=$work/img.png
d=${NOT_X11_DISPLAY:-:93}
unset WAYLAND_DISPLAY                   # (all of it on Xvfb, the file chooser too, never the session's desktop)
# (the desktop portal's part, 0122: a private session bus naming no service directories, so neither not-portal nor
# zenity's GTK ever reach the session's real desktop; a mock portal on it, tools/not-portal-mock.py)
export DBUS_SESSION_BUS_ADDRESS=unix:path=$work/bus
printf '%s\n' '<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN" "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">' \
  "<busconfig><type>session</type><listen>unix:path=$work/bus</listen><policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/><allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>" > "$work/bus.conf"
if command -v dbus-daemon >/dev/null && python3 -c 'import dbus, gi' 2>/dev/null &&
   cc -O2 -Wall -static -I"$here/../not" -o "$work/not-portal" "$here/../not/not-portal.c"; then
  dbus-daemon --config-file="$work/bus.conf" --nofork --nopidfile & busd=$!
  for i in $(seq 50); do [[ -S $work/bus ]] && break; sleep 0.1; done
  export NOT_PORTAL_BIN=$work/not-portal MOCK_LOG=$work/mocklog MOCK_CTL=$work/mockctl
  echo fail > "$MOCK_CTL"
  python3 -u "$here/not-portal-mock.py" > "$work/mock.out" 2>&1 & mockp=$!
  for i in $(seq 100); do grep -q ready "$work/mock.out" 2>/dev/null && break; sleep 0.1; done
else
  export NOT_PORTAL=0; echo "not-x11-test: (no dbus-daemon or python3-dbus: the portal's part skipped)"
fi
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
