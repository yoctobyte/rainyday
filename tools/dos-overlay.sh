#!/usr/bin/env bash
# A test-only overlay with a DOS runner for NOT (ticket 0218): Alpine's dosbox-staging with the libraries it loads,
# as one tar to unpack at /opt/alp (alp.tar), and dosrun.sh for /usr/lib/not/dosrun. Rainyday's real image is not
# touched (whether DOSBox goes in: the owner's). Made rootless as notgpu-overlay.sh: Alpine's apk.static into a root.
#   tools/dos-overlay.sh [OUTDIR]   (default /scratch/rainyday/us/dos-overlay)
#   ALPINE=v3.24  DOS_ROOT=DIR (the root; default /scratch/rainyday/us/alpine-dos)
# NOT runs the runner for a DOS program's process (nt_file.c's dos_image, nt_spawn.c's dos_exec):
#   dosrun PROGRAM(Linux path) COMMANDLINE(Windows') CURDIR(Windows')
# It mounts the program's directory as C: and runs it there with the command line's arguments; with no display
# (DISPLAY, WAYLAND_DISPLAY) SDL's offscreen video and dummy audio.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-/scratch/rainyday/us/dos-overlay}
R=${DOS_ROOT:-/scratch/rainyday/us/alpine-dos}
rel=${ALPINE:-v3.24}
G=$HOME/.cache/rainyday-gfx
[[ -x $G/apkt/sbin/apk.static ]] || "$here/gfxroot.sh" > /dev/null     # (it fetches apk.static, and Alpine's keys)
if [[ ! -x $R/usr/bin/dosbox ]]; then
  mkdir -p "$R/etc/apk/keys"
  cp "$G"/root/etc/apk/keys/*.pub "$R/etc/apk/keys/"
  printf 'https://dl-cdn.alpinelinux.org/alpine/%s/main\nhttps://dl-cdn.alpinelinux.org/alpine/%s/community\n' "$rel" "$rel" > "$R/etc/apk/repositories"
  "$G/apkt/sbin/apk.static" --root "$R" --initdb --usermode --arch x86_64 --update-cache add alpine-baselayout busybox \
    dosbox-staging > /dev/null 2>&1 || true   # (the triggers' errors: busybox's links, below)
  for a in sh awk sort grep cp cat; do [[ -e $R/bin/$a ]] || ln -s busybox "$R/bin/$a"; done
fi
[[ -x $R/usr/bin/dosbox ]] || { echo "dos-overlay: no dosbox in $R (dosbox-staging, Alpine $rel community)"; exit 1; }
bwrap --bind "$R" / --proc /proc --dev /dev --tmpfs /tmp --unshare-pid --die-with-parent /bin/sh -c '
  sdl3=   # (opened by name: SDL3 (Alpine'"'"'s SDL2 is sdl2-compat), EGL (SDL'"'"'s offscreen video), Mesa'"'"'s drivers)
  for f in /usr/lib/libSDL3.so.0 /usr/lib/libEGL.so.1 /usr/lib/dri/*.so /usr/lib/gbm/*.so; do [ -e $f ] && sdl3="$sdl3 $f"; done
  for f in /usr/bin/dosbox $sdl3; do /lib/ld-musl-x86_64.so.1 --list $f; done 2>/dev/null | awk "{print \$3}" | grep "^/" | sort -u > /tmp/list
  echo /lib/ld-musl-x86_64.so.1 >> /tmp/list; echo /usr/bin/dosbox >> /tmp/list; for f in $sdl3; do echo $f >> /tmp/list; done
  cp /tmp/list /closure.list'
(( $(wc -l < "$R/closure.list") > 5 )) || { echo "dos-overlay: dosbox's libraries not found"; exit 1; }
rm -rf "$out/root" && mkdir -p "$out/root"
while read -r f; do mkdir -p "$out/root$(dirname "$f")"; cp -L "$R$f" "$out/root$f"; done < "$R/closure.list"
[[ -d $R/usr/share/dosbox-staging ]] && mkdir -p "$out/root/usr/share" && cp -a "$R/usr/share/dosbox-staging" "$out/root/usr/share/"
tar -C "$out/root" -cf "$out/alp.tar" .
cat > "$out/dosrun.sh" <<'W'
#!/bin/sh
# NOT's DOS runner (0218), test-only: dosbox-staging from the Alpine overlay at /opt/alp.
#   $1 the DOS program (Linux path), $2 its Windows command line, $3 the current directory (Windows')
img=$1 cmd=$2
case $cmd in
  \"*) rest=${cmd#\"*\"} ;;
  *) rest=${cmd#* }; [ "$rest" = "$cmd" ] && rest= ;;
esac
case $rest in ''|' '*) ;; *) rest=" $rest" ;; esac
dir=$(dirname "$img") prog=$(basename "$img")
[ -n "$DISPLAY$WAYLAND_DISPLAY" ] || export SDL_VIDEODRIVER=offscreen SDL_AUDIODRIVER=dummy   # (dosbox-staging needs a window: dummy has none)
export HOME=${HOME:-/tmp} XDG_CONFIG_HOME=${XDG_CONFIG_HOME:-/tmp/dosrun-$$}
A=/opt/alp
# (the program's exit code, its ERRORLEVEL, out through a batch file on D: (DOSBox itself exits 0): an IF ERRORLEVEL
#  chain writes it to D:\RC, which the runner exits with)
t=/tmp/dosrun-rc-$$
mkdir -p "$t" || exit 127
{ printf '@echo off\r\nc:\r\n%s\r\n' "$prog$rest"
  i=255; while [ $i -gt 0 ]; do printf 'if errorlevel %d goto e%d\r\n' $i $i; i=$((i - 1)); done
  printf 'echo 0 >d:\\rc\r\ngoto end\r\n'
  i=255; while [ $i -gt 0 ]; do printf ':e%d\r\necho %d >d:\\rc\r\ngoto end\r\n' $i $i; i=$((i - 1)); done
  printf ':end\r\nexit\r\n'; } > "$t/RUN.BAT"   # (exit: a batch run without CALL never returns to -exit's)
$A/lib/ld-musl-x86_64.so.1 --library-path @LIBPATH@ $A/usr/bin/dosbox -noprimaryconf -nolocalconf \
  -set "sdl output=texture" -set "mouse_capture=nomouse" -c "mount c \"$dir\"" -c "mount d \"$t\"" -c "d:\\run.bat" -exit
st=$?
rc=$(cat "$t"/[Rr][Cc] 2>/dev/null | tr -dc 0-9)   # (DOSBox makes new files' names upper case)
rm -rf "$t"
[ -n "$rc" ] && exit "$rc"
exit $((st ? st : 127))
W
lp=$(xargs -n1 dirname < "$R/closure.list" | grep -v '/bin$' | sort -u | sed 's|^|$A|' | paste -sd:)   # (each library's
sed -i "s|@LIBPATH@|$lp|" "$out/dosrun.sh"                                 #  directory: libpulse's RUNPATH one too)
chmod 755 "$out/dosrun.sh"
echo "dos-overlay: $out (alp.tar $(du -h "$out/alp.tar" | cut -f1), dosrun.sh)"
