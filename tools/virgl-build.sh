#!/usr/bin/env bash
# virglrenderer and NOT's 3D helper not-gpu (ticket 0120), for the host. virglrenderer (MIT) replays a Windows
# program's GL command stream (Mesa's virgl driver) on the host's EGL; not-gpu (not/not-gpu.c) serves it on
# NOT's socket. Built from virglrenderer's release tarball (its SHA-256 pinned here), EGL only, no venus, no
# tests; at most 2 jobs, nice'd, memory capped, under a timeout; cached.
# 1.3.0, not 1.2.0: 1.2.0's C11 threads emulation clashes with glibc 2.43's call_once (1.3.0 guards it).
#   tools/virgl-build.sh [OUTDIR]   (default /scratch/rainyday/us/virgl/out: not-gpu, libvirglrenderer.so.1)
#   VIRGL_WORK=DIR (tarball, source, build; default /scratch/rainyday/us/virgl)  MESA_PY=a venv with meson
#   VIRGL_VENUS=1: with venus too (0169: Vulkan for DXVK; needs the Vulkan headers, and virgl_render_server, its
#   process per context, goes beside not-gpu); its own build directory
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
ver=1.3.0
sha=088040d130eaa0458a978fe7867fbfb1fcf1fdff52bf3b27a00658828bc4189f
work=${VIRGL_WORK:-/scratch/rainyday/us/virgl}
out=${1:-$work/out}
py=${MESA_PY:-/scratch/rainyday/us/venv}
[[ -x $py/bin/meson ]] || { echo "virgl-build: no meson in $py: python3 -m venv $py && $py/bin/pip install meson"; exit 1; }
mkdir -p "$work" "$out"
tar=$work/virglrenderer-$ver.tar.bz2
[[ -f $tar ]] || curl -sSfL -o "$tar" "https://gitlab.freedesktop.org/virgl/virglrenderer/-/archive/$ver/virglrenderer-$ver.tar.bz2"
echo "$sha  $tar" | sha256sum -c --quiet || { echo "virgl-build: $tar is not the tarball pinned here"; exit 1; }
src=$work/virglrenderer-$ver
[[ -d $src ]] || tar -C "$work" -xjf "$tar"
vh=$(sha256sum < "$here/virgl-vtest.patch" | cut -c1-12)      # (tools/virgl-vtest.patch: vtest's file fresh, then patched)
if [[ ! -f $src/.rainyday-vtest-$vh ]]; then
  tar -C "$src" --strip-components=1 -xjf "$tar" "virglrenderer-$ver/vtest/vtest_renderer.c" &&
    patch -s -d "$src" -p1 < "$here/virgl-vtest.patch" && rm -f "$src"/.rainyday-vtest-* && touch "$src/.rainyday-vtest-$vh"
fi
venus=${VIRGL_VENUS:-0}
b=$work/build-$ver; [[ $venus == 1 ]] && b=$b-venus
export PATH=$py/bin:$PATH
[[ -f $b/build.ninja ]] || meson setup "$b" "$src" -Dplatforms=egl -Dvenus=$([[ $venus == 1 ]] && echo true || echo false) \
  $([[ $venus == 1 ]] && echo -Drender-server-worker=process) -Dtests=false -Dvideo=false \
  -Dbuildtype=release > "$work/setup.log"
( ulimit -v 3000000; timeout 3600 nice -n 19 ninja -C "$b" -j2 > "$work/build.log" ) || { tail -20 "$work/build.log"; exit 1; }
install -m 644 "$(readlink -f "$b/src/libvirglrenderer.so.1")" "$out/libvirglrenderer.so.1"
[[ $venus == 1 ]] && install -m 755 "$b/server/virgl_render_server" "$out/virgl_render_server"
nice -n 19 ${CC:-gcc} -O2 -Wall -std=gnu11 -imacros "$b/config.h" $(pkg-config --cflags libdrm) -I"$src/src/drm/drm-uapi" \
  -I"$src/src" -I"$src/src/mesa" -I"$src/src/mesa/util" -I"$src/src/mesa/compat" -I"$src/src/mesa/pipe" -I"$src/vtest" \
  -I"$b/src" -I"$src/src/gallium/include" -o "$out/not-gpu" "$here/../not/not-gpu.c" "$b/vtest/libvtest.a" \
  "$b/src/gallium/libgallium.a" "$b/src/mesa/libmesa.a" -L"$out" -l:libvirglrenderer.so.1 -lepoxy -lpthread -lm \
  -Wl,-rpath,'$ORIGIN'
echo "virgl-build: $out/not-gpu, libvirglrenderer.so.1"
