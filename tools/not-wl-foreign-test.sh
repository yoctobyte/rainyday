#!/usr/bin/env bash
# not-wl's windows exported by xdg-foreign (ticket 0123), on the host: a headless sway (wlroots: zxdg_exporter_v2;
# Weston, notwltest's, has none) from an Alpine root, run through its musl loader; tools/not-wl-test.c drives
# not-wl; its file chooser ($NOT_FILE_CHOOSER here) must be given NOT_PARENT_WINDOW=wayland:HANDLE for the
# owner's window (not-portal passes it on: tools/not-portal-test.sh). No exporter (Weston): notwltest's.
#   tools/not-wl-foreign-test.sh        (SWAYROOT=DIR, default /scratch/rainyday/us/swayroot: made when missing)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
r=${SWAYROOT:-/scratch/rainyday/us/swayroot}
g=$HOME/.cache/rainyday-gfx
if [[ ! -x $r/usr/bin/sway ]]; then        # (as tools/gfxroot.sh: Alpine's static apk, usermode)
  [[ -x $g/apkt/sbin/apk.static && -d $g/root/etc/apk/keys ]] || { echo "not-wl-foreign-test: no apk (tools/gfxroot.sh first)"; exit 2; }
  mkdir -p "$r/etc/apk/keys" && cp "$g"/root/etc/apk/keys/*.pub "$r/etc/apk/keys/" && cp "$g/root/etc/apk/repositories" "$r/etc/apk/"
  "$g/apkt/sbin/apk.static" --root "$r" --initdb --usermode --arch x86_64 --update-cache add sway >/dev/null 2>&1
  [[ -x $r/usr/bin/sway ]] || { echo "not-wl-foreign-test: sway not installed in $r"; exit 2; }
fi
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-wlf.XXXXXX")
chmod 700 "$w"
trap 'kill $sp 2>/dev/null; rm -rf -- "$w"' EXIT
cc -O2 -I"$here/../not" -o "$w/not-wl" "$here/../not/not-wl.c" || exit 1
cc -O2 -I"$here/../not" -o "$w/not-wl-test" "$here/not-wl-test.c" || exit 1
printf 'xwayland disable\n' > "$w/cfg"
cat > "$w/chooser" <<'EOC'
#!/bin/sh
echo "${NOT_PARENT_WINDOW:-none}" >> "$CHOOSER_PARENTS"
case $(head -1 "$CHOOSER_MODE") in cancel) exit 1;; *) cat "$CHOOSER_MODE"; exit 0;; esac
EOC
chmod 755 "$w/chooser"
env -i PATH=/usr/bin:/bin HOME="$w" XDG_RUNTIME_DIR="$w" WLR_BACKENDS=headless WLR_RENDERER=pixman \
  WLR_LIBINPUT_NO_DEVICES=1 "$r/lib/ld-musl-x86_64.so.1" --library-path "$r/lib:$r/usr/lib" "$r/usr/bin/sway" \
  -c "$w/cfg" > "$w/sway.log" 2>&1 &
sp=$!
for _ in $(seq 50); do [[ -S $w/wayland-1 ]] && break; sleep 0.2; done
[[ -S $w/wayland-1 ]] || { echo "not-wl-foreign-test: sway did not start"; tail -5 "$w/sway.log"; exit 1; }
env -i PATH=/usr/bin:/bin HOME="$w" XDG_RUNTIME_DIR="$w" WAYLAND_DISPLAY=wayland-1 NOT_PORTAL=0 NOT_PRINT_CUPS=0 \
  NOT_FILE_CHOOSER="$w/chooser" CHOOSER_MODE="$w/mode" CHOOSER_PARENTS="$w/parents" \
  timeout 120 "$w/not-wl-test" "$w/not-wl" > "$w/out" 2>&1
fail=0
grep -a 'file chooser' "$w/out"
grep -aq '^notwl: helper: file chooser: a path chosen' "$w/out" || { echo "not-wl-foreign-test: the chooser's answer missing"; fail=1; }
echo "not-wl-foreign-test: parents given: $(tr '\n' ' ' < "$w/parents" 2>/dev/null)"
head -1 "$w/parents" 2>/dev/null | grep -Eq '^wayland:[[:graph:]]+$' || { echo "not-wl-foreign-test: no wayland: handle for the owner"; fail=1; }
[[ $fail == 0 ]] && echo "not-wl-foreign-test: PASS" || { tail -15 "$w/out"; echo "not-wl-foreign-test: FAILED"; }
exit $fail
