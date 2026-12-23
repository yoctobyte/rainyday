#!/usr/bin/env bash
# The Khronos Vulkan loader for Windows programs (ticket 0169): vulkan-1.dll, what a Vulkan program (DXVK's
# d3d11/dxgi among them) links to. It finds its drivers through manifests the registry names
# (HKLM\SOFTWARE\Khronos\Vulkan\Drivers: a manifest's path, DWORD 0); NOT's is Mesa's venus,
# vulkan_virtio.dll with virtio_icd.json (tools/mesa-build.sh VENUS=1), over \\.\NotGpu to not-gpu.
#
# Built from the loader's and the headers' tag tarballs (Apache-2.0; their SHA-256 pinned in not/upstream.conf)
# with mingw, at most 2 jobs, nice'd, memory capped, under a timeout; cached per version.
# tools/vulkan-loader.patch (marked): no dxgi.dll there, so DXGI fails instead of a NULL call. ReactOS's msvcrt has not five of the loader's secure CRT calls: tools/vulkan-secure-crt.c's, linked in.
# No MASM here: the loader's C fallback (no trampolines for extensions it does not know: unknown functions
# are then not dispatched; DXVK asks only for known ones).
#   tools/vulkan-loader-build.sh [OUTDIR]   (default /scratch/rainyday/us/vulkan/out)
#   VULKAN_WORK=DIR (tarballs, sources, build; default /scratch/rainyday/us/vulkan)
set -euo pipefail
pin() { sed -n "s/^$1=\([^ #]*\).*/\1/p" "$(dirname "$0")/../not/upstream.conf"; }
ver=$(pin VULKAN_VERSION)
[[ -n $ver ]] || { echo "vulkan-loader-build: no VULKAN_VERSION in not/upstream.conf"; exit 1; }
work=${VULKAN_WORK:-/scratch/rainyday/us/vulkan}
out=${1:-$work/out}
phash=$(cat "$(dirname "$0")/vulkan-loader.patch" "$(dirname "$0")/vulkan-secure-crt.c" | sha256sum | cut -c1-12)
stamp="$ver mingw-2 $phash"
if [[ -f $out/vulkan-1.dll && -f $out/stamp && $(cat "$out/stamp") == "$stamp" ]]; then
  echo "vulkan-loader-build: $out/vulkan-1.dll (cached)"; exit 0
fi
mkdir -p "$work/dl" "$work/src" "$out"
for r in Loader Headers; do
  tar=$work/dl/Vulkan-$r-$ver.tar.gz
  [[ -f $tar ]] || curl -sSfL -o "$tar" "https://github.com/KhronosGroup/Vulkan-$r/archive/refs/tags/v$ver.tar.gz"
  sha=$(pin VULKAN_${r^^}_SHA256)
  echo "$sha  $tar" | sha256sum -c --quiet || { echo "vulkan-loader-build: $tar is not the tarball pinned here"; exit 1; }
  [[ -d $work/src/Vulkan-$r-$ver ]] || tar -C "$work/src" -xzf "$tar"
done
hdr=$work/src/Vulkan-Headers-$ver
lsrc=$work/src/Vulkan-Loader-$ver-$phash      # (the patched source: its own, made again when the patch changes)
if [[ ! -d $lsrc ]]; then
  rm -rf "$lsrc.tmp" && mkdir -p "$lsrc.tmp" && tar -C "$lsrc.tmp" --strip-components=1 -xzf "$work/dl/Vulkan-Loader-$ver.tar.gz"
  patch -s -d "$lsrc.tmp" -p1 < "$(dirname "$0")/vulkan-loader.patch" && mv "$lsrc.tmp" "$lsrc"
fi
cat > "$work/mingw64.cmake" <<'EOF'
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_C_COMPILER x86_64-w64-mingw32-gcc)
set(CMAKE_CXX_COMPILER x86_64-w64-mingw32-g++)
set(CMAKE_RC_COMPILER x86_64-w64-mingw32-windres)
set(CMAKE_FIND_ROOT_PATH /usr/x86_64-w64-mingw32)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
EOF
b=$work/build-$ver-$phash
mkdir -p "$b"
x86_64-w64-mingw32-gcc -O2 -Wall -c -o "$b/secure_crt.o" "$(dirname "$0")/vulkan-secure-crt.c"
hb=$work/build-headers-$ver
[[ -f $hb/done ]] || { cmake -S "$hdr" -B "$hb" -G Ninja -DCMAKE_INSTALL_PREFIX="$hb/inst" >/dev/null &&
                       cmake --install "$hb" >/dev/null && touch "$hb/done"; }
[[ -f $b/build.ninja ]] || cmake -S "$lsrc" -B "$b" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$work/mingw64.cmake" -DCMAKE_BUILD_TYPE=Release \
  -DVulkanHeaders_DIR="$hb/inst/share/cmake/VulkanHeaders" -DCMAKE_PREFIX_PATH="$hb/inst" \
  -DUSE_MASM=OFF -DUSE_GAS=OFF -DBUILD_TESTS=OFF -DENABLE_WERROR=OFF \
  -DCMAKE_SHARED_LINKER_FLAGS="-static -static-libgcc $b/secure_crt.o"
( ulimit -v 4000000; timeout 3600 nice -n 19 ninja -C "$b" -j2 )
dll=$(find "$b" -name vulkan-1.dll | head -1)
[[ -n $dll ]] || { echo "vulkan-loader-build: no vulkan-1.dll built"; exit 1; }
x86_64-w64-mingw32-strip -o "$out/vulkan-1.dll" "$dll"
echo "$stamp" > "$out/stamp"
echo "vulkan-loader-build: $out/vulkan-1.dll"
