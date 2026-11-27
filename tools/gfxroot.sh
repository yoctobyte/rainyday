#!/usr/bin/env bash
# Alpine's graphics userland, unchanged, as a root for tools/westontest.sh
# (ticket 0064): Weston, Xorg, seatd, eudev, Mesa (its software
# rasteriser: kms_swrast), libdrm's tests, kmscube. Made without root by
# Alpine's static apk (usermode, from the mirror); what the package scripts
# would have done that needs privileges (BusyBox's links) done here, the
# rest (font cache, glib schemas) on the first boot.
#   tools/gfxroot.sh [DIR]      (default ~/.cache/rainyday-gfx/root; ALPINE=v3.24)
set -euo pipefail
g=$HOME/.cache/rainyday-gfx
root=${1:-$g/root}
rel=${ALPINE:-v3.24}
mirror=https://dl-cdn.alpinelinux.org/alpine/$rel
mkdir -p "$g/dl" "$g/apkt"
if [[ ! -x $g/apkt/sbin/apk.static ]]; then
  apk=$(curl -fsS "$mirror/main/x86_64/" | grep -o 'apk-tools-static-[^"]*\.apk' | sort -u | tail -1)
  curl -fsS -o "$g/dl/$apk" "$mirror/main/x86_64/$apk"
  tar -xzf "$g/dl/$apk" -C "$g/apkt" 2>/dev/null || true
fi
mkdir -p "$root/etc/apk/keys"
cp "$(dirname "$0")"/alpine-keys/*.pub "$root/etc/apk/keys/" 2>/dev/null ||
  cp "$HOME"/gibix/alpine-mini/root/etc/apk/keys/*.pub "$root/etc/apk/keys/"
printf '%s/main\n%s/community\n' "$mirror" "$mirror" > "$root/etc/apk/repositories"
"$g/apkt/sbin/apk.static" --root "$root" --initdb --usermode --arch x86_64 --update-cache add \
  alpine-base eudev seatd weston weston-backend-drm weston-shell-desktop weston-terminal \
  mesa-dri-gallium mesa-egl mesa-gbm kmscube libdrm-tests xorg-server xinit xterm \
  xf86-input-libinput font-dejavu mesa-demos || true       # (the triggers' errors: below)
chmod u+r "$root/bin/bbsuid" 2>/dev/null || true
# BusyBox's applets, as its trigger (busybox --install -s) links them
"$root/lib/ld-musl-x86_64.so.1" --library-path "$root/lib:$root/usr/lib" "$root/bin/busybox" --list-full |
  while read -r a; do
    [[ -e $root/$a || -L $root/$a ]] || ln -s /bin/busybox "$root/$a"
  done
echo "gfxroot: $root ($(du -sh "$root" | cut -f1))"
