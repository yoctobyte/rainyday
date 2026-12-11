#!/usr/bin/env bash
# Alpine's sound userland, unchanged, as a root for tools/pipewiretest.sh
# (ticket 0089): eudev, alsa-utils, PipeWire with WirePlumber and its
# tools, D-Bus. Made without root by Alpine's static apk (usermode, from the
# mirror), as tools/gfxroot.sh makes the graphics root; BusyBox's links as
# its trigger would make them.
#   tools/sndroot.sh [DIR]      (default ~/.cache/rainyday-snd/root; ALPINE=v3.24)
set -euo pipefail
g=$HOME/.cache/rainyday-snd
root=${1:-$g/root}
rel=${ALPINE:-v3.24}
mirror=https://dl-cdn.alpinelinux.org/alpine/$rel
apkt=$HOME/.cache/rainyday-gfx/apkt     # (gfxroot.sh's static apk, if it is there)
mkdir -p "$g/dl"
if [[ ! -x $apkt/sbin/apk.static ]]; then
  apkt=$g/apkt
  mkdir -p "$apkt"
  apk=$(curl -fsS "$mirror/main/x86_64/" | grep -o 'apk-tools-static-[^"]*\.apk' | sort -u | tail -1)
  curl -fsS -o "$g/dl/$apk" "$mirror/main/x86_64/$apk"
  tar -xzf "$g/dl/$apk" -C "$apkt" 2>/dev/null || true
fi
mkdir -p "$root/etc/apk/keys"
cp "$(dirname "$0")"/alpine-keys/*.pub "$root/etc/apk/keys/" 2>/dev/null ||
  cp "$HOME"/gibix/alpine-mini/root/etc/apk/keys/*.pub "$root/etc/apk/keys/"
printf '%s/main\n%s/community\n' "$mirror" "$mirror" > "$root/etc/apk/repositories"
"$apkt/sbin/apk.static" --root "$root" --initdb --usermode --arch x86_64 --update-cache add \
  alpine-base eudev alsa-utils alsa-lib pipewire pipewire-alsa pipewire-tools wireplumber dbus || true
chmod u+r "$root/bin/bbsuid" 2>/dev/null || true
"$root/lib/ld-musl-x86_64.so.1" --library-path "$root/lib:$root/usr/lib" "$root/bin/busybox" --list-full |
  while read -r a; do
    [[ -e $root/$a || -L $root/$a ]] || ln -s /bin/busybox "$root/$a"
  done
echo "sndroot: $root ($(du -sh "$root" | cut -f1))"
