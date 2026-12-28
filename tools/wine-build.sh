#!/usr/bin/env bash
# Wine's PE DLLs NOT takes whole (ticket 0145; not/UPSTREAM.md's layer 6): from the release tarball not/upstream.conf
# pins (its SHA-256; its signature checked when gpg has WINE_SIGNING_KEY, said when not), configured without the
# Unix side's libraries (only the x86_64 PE half is built) and only the DLLs listed here, unchanged.
#   tools/wine-build.sh [OUTDIR]     (default /scratch/rainyday/us/wine/out; WINE_WORK=dir: tarball, source, build)
#   WINE_ARCH=i386: the same DLLs 32-bit (no wow64, wow64cpu), default OUTDIR .../out-i386: WOW32's, tools/wow32-build.sh WINE32=dir (0200)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
pin() { sed -n "s/^$1=\([^ #]*\).*/\1/p" "$here/../not/upstream.conf"; }
tag=$(pin WINE_TAG) url=$(pin WINE_TARBALL_URL) sha=$(pin WINE_SHA256) key=$(pin WINE_SIGNING_KEY)
dlls="d3d11 dxgi wined3d d3dcompiler_47 d3d10 d3d10_1 d3d10core d3dcompiler_39 d2d1 dwrite d3d8 d3d9 ddraw
      vcruntime140 vcruntime140_1 msvcp140 msvcp140_1 msvcp140_2 msvcp140_atomic_wait msvcp140_codecvt_ids vcomp140 ncrypt d3d12 d3d12core
      wow64 wow64cpu"                       # (wow64, wow64cpu: 32-bit programs' NT call half, 0200)
                                            # (each dlls/NAME: the VS 2015+ runtime, tools/not-winrt.sh: 0100; Direct3D 10
                                            # and 11, and Direct2D over them; dwrite: its PE half, which d2d1 needs
                                            # (no fonts: their part is in Wine's Unix side); d3d8, d3d9, ddraw: in place
                                            # of ReactOS's, on its 2018 wined3d (d3dwine.dll): 0145)
work=${WINE_WORK:-/scratch/rainyday/us/wine}
arch=${WINE_ARCH:-x86_64}                   # (i386: the same DLLs 32-bit, for syswow64 (WOW32's wine/, 0200); its own build
case $arch in                               #  directory; no wow64, wow64cpu: those are the 64-bit side's; no vcruntime140_1: x64's only)
  x86_64) sfx="" strip=x86_64-w64-mingw32-strip ;;
  i386) sfx=-i386 strip=i686-w64-mingw32-strip; dlls=$(echo $dlls | tr ' ' '\n' | grep -vx 'wow64\|wow64cpu\|vcruntime140_1' | tr '\n' ' ') ;;
  *) echo "wine-build: WINE_ARCH is x86_64 or i386" >&2; exit 1 ;;
esac
command -v $strip > /dev/null || strip=x86_64-w64-mingw32-strip   # (its binutils read pe-i386 too: a box without i686's)
out=${1:-$work/out$sfx}
mkdir -p "$work" "$out"
tar=$work/${url##*/}
[[ -f $tar ]] || curl -sSfL -o "$tar.part" "$url" && { [[ -f $tar ]] || mv "$tar.part" "$tar"; }
echo "$sha  $tar" | sha256sum -c --quiet || { echo "wine-build: $tar is not the tarball pinned in not/upstream.conf"; exit 1; }
[[ -f $tar.sign ]] || curl -sSfL -o "$tar.sign" "$url.sign" || true
if gpg --list-keys "$key" > /dev/null 2>&1; then
  gpg --verify "$tar.sign" "$tar" 2>&1 | grep -q "Good signature" || { echo "wine-build: $tar's signature is not good"; exit 1; }
else
  echo "wine-build: note: gpg does not have $key: the signature is not checked (the SHA-256 is)" >&2
fi
src=$work/$tag
[[ -d $src ]] || tar -C "$work" -xf "$tar"
b=$work/build-$tag$sfx
mkdir -p "$b"
cd "$b"
[[ -f Makefile ]] || nice -n19 "$src/configure" --enable-archs=$arch --without-x --without-freetype --without-gstreamer \
  --without-alsa --without-pulse --without-oss --without-cups --without-dbus --without-gnutls --without-krb5 --without-sane \
  --without-usb --without-v4l2 --without-wayland --without-vulkan --without-opencl --without-pcap --without-gphoto \
  --without-udev --without-unwind --without-sdl --without-capi --without-netapi --without-fontconfig --without-xinerama \
  > configure.log 2>&1 || { echo "wine-build: configure failed: $b/configure.log"; exit 1; }
nice -n19 make -j2 $(for d in $dlls; do echo "dlls/$d/$arch-windows/$d.dll"; done) > make.log 2>&1 ||
  { echo "wine-build: make failed: $b/make.log"; tail -5 make.log; exit 1; }
for d in $dlls; do   # (stripped of their debug information: 60 MB to 13; WINE_DEBUGINFO=1 keeps it. A kernel before
                     #  0151 cuts /proc/PID/maps at 32 KiB, and a DLL mapped past it then faults in its load: 0150)
  if [[ ${WINE_DEBUGINFO:-0} == 1 ]]; then cp "dlls/$d/$arch-windows/$d.dll" "$out/"
  else $strip --strip-debug -o "$out/$d.dll" "dlls/$d/$arch-windows/$d.dll" || exit 1; fi
done
echo "wine-build: $out: $(cd "$out" && echo *) ($tag, $arch)"
