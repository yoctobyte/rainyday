#!/usr/bin/env bash
# DXVK from source (ticket 0169): Direct3D 9-11 (d3d9, d3d10core, d3d11, dxgi; d3d8 too) on Vulkan, the DLLs
# tools/dxvk-check.sh otherwise takes from DXVK's release. Built from the release tag's git tree with its submodules
# (DirectX headers, SPIR-V and Vulkan headers, libdisplay-info: the tag's own commits), pinned in not/upstream.conf
# (DXVK_VERSION, DXVK_COMMIT: the tag's commit, checked), with mingw (g++, its winpthreads), meson from the venv
# tools/mesa-build.sh uses, and glslang (DXVK's shaders to SPIR-V): Alpine's package, run from not-gpu's build root
# by musl's loader (no glslang on the build host). At most 2 jobs, nice'd, memory capped, under a timeout; cached
# per commit. tools/dxvk.patch (marked): mingw-w64 13's headers define what DXVK 2.5.3 defines for MinGW.
#   tools/dxvk-build.sh [OUTDIR]   (default /scratch/rainyday/us/dxvk-src/out: x64/*.dll, as the release's layout)
#   DXVK_SRC_WORK=DIR (default /scratch/rainyday/us/dxvk-src)  MESA_PY=the venv (default /scratch/rainyday/us/venv)
#   NOTGPU_ROOT=Alpine root with glslang (default /scratch/rainyday/us/alpine-notgpu; made by tools/notgpu-overlay.sh)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
pin() { sed -n "s/^$1=\([^ #]*\).*/\1/p" "$here/../not/upstream.conf"; }
ver=$(pin DXVK_VERSION) commit=$(pin DXVK_COMMIT)
[[ -n $ver && -n $commit ]] || { echo "dxvk-build: no DXVK_VERSION or DXVK_COMMIT in not/upstream.conf"; exit 1; }
work=${DXVK_SRC_WORK:-/scratch/rainyday/us/dxvk-src}
out=${1:-$work/out}
py=${MESA_PY:-/scratch/rainyday/us/venv}
R=${NOTGPU_ROOT:-/scratch/rainyday/us/alpine-notgpu}
phash=$(sha256sum < "$here/dxvk.patch" | cut -c1-12)
stamp="$ver $commit mingw-1 $phash"
if [[ -f $out/x64/d3d11.dll && -f $out/stamp && $(cat "$out/stamp") == "$stamp" ]]; then
  echo "dxvk-build: $out/x64 (cached)"; exit 0
fi
[[ -x $py/bin/meson ]] || { echo "dxvk-build: no meson in $py"; exit 1; }
command -v x86_64-w64-mingw32-g++ > /dev/null || { echo "dxvk-build: no x86_64-w64-mingw32-g++"; exit 1; }
if [[ ! -x $R/usr/bin/glslang ]]; then         # (Alpine's glslang into the root: its triggers' errors are BusyBox's links)
  [[ -x $R/lib/ld-musl-x86_64.so.1 ]] || { echo "dxvk-build: no Alpine root at $R (tools/notgpu-overlay.sh makes it)"; exit 1; }
  "$HOME/.cache/rainyday-gfx/apkt/sbin/apk.static" --root "$R" --usermode --arch x86_64 add glslang > /dev/null 2>&1 || true
  [[ -x $R/usr/bin/glslang ]] || { echo "dxvk-build: glslang did not install into $R"; exit 1; }
fi
bin=$work/bin                                  # (glslang and glslangValidator: musl's, through its loader)
mkdir -p "$bin"
for g in glslang glslangValidator; do
  printf '#!/bin/sh\nexec %s/lib/ld-musl-x86_64.so.1 --library-path %s/lib:%s/usr/lib %s/usr/bin/%s "$@"\n' "$R" "$R" "$R" "$R" "$g" > "$bin/$g"
  chmod 755 "$bin/$g"
done
src=$work/dxvk-$ver
if [[ ! -d $src/.git ]]; then
  git clone -q --depth 1 --branch "v$ver" --recurse-submodules --shallow-submodules https://github.com/doitsujin/dxvk.git "$src"
fi
[[ $(git -C "$src" rev-parse HEAD) == "$commit" ]] || { echo "dxvk-build: $src is not at the pinned $commit"; exit 1; }
git -C "$src" checkout -q -- . && git -C "$src" apply "$here/dxvk.patch"   # (tools/dxvk.patch, marked: on a clean tree)
b=$src/build-rainyday
rm -rf "$b"
PATH=$bin:$py/bin:$PATH meson setup "$b" "$src" --cross-file "$src/build-win64.txt" --buildtype release \
  --prefix "$b/inst" --bindir x64 --libdir x64 -Dbuild_id=false > "$work/setup.log" 2>&1 || { tail -20 "$work/setup.log"; exit 1; }
PATH=$bin:$py/bin:$PATH timeout -k 5 5400 chrt -i 0 nice -n 15 systemd-run --user --scope -q -p MemoryMax=6G \
  ninja -C "$b" -j2 install > "$work/build.log" 2>&1 || { grep -a "error" "$work/build.log" | head -20; exit 1; }
mkdir -p "$out/x64"
cp "$b"/inst/x64/*.dll "$out/x64/"
echo "$stamp" > "$out/stamp"
echo "dxvk-build: $out/x64: $(cd "$out/x64" && ls)"
