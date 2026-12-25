#!/usr/bin/env bash
# Mesa's GL for Windows (ticket 0104): a modern software GL (gallium softpipe, no LLVM) for NOT's programs
# where there is no GPU, so Wine's wined3d (Direct3D) has a GL to run on. ReactOS's own opengl32 is GL 1.1,
# GDI's "generic" format, which wined3d refuses by design. Two DLLs: opengl32.dll (Mesa's, in ReactOS's
# one's place) and libgallium_wgl.dll (the GL itself).
#
# Built from Mesa's release tarball (MIT; its SHA-256 pinned here) with mingw, at most 2 jobs, nice'd,
# each compiler's memory capped, under a timeout; cached: built once per version and options.
#   tools/mesa-build.sh [OUTDIR]     (default /scratch/rainyday/us/mesa/out)
#   MESA_WORK=DIR (tarball, source, build; default /scratch/rainyday/us/mesa)  MESA_PY=a venv with meson, mako
#   NOTGPU=1: with gallium's virgl too, over NOT's \\.\NotGpu to the host's GPU (ticket 0120): tools/mesa-notgpu.patch
#             applied to a source of its own; default OUTDIR .../out-notgpu. Without not-gpu it falls back to softpipe
#   MESA_ARCH=i386: built 32-bit (syswow64's, for WoW64's wined3d: 0200); default OUTDIR .../out-i386
set -euo pipefail
pin() { sed -n "s/^$1=\([^ #]*\).*/\1/p" "$(dirname "$0")/../not/upstream.conf"; }   # (not/upstream.conf: 0146)
ver=$(pin MESA_VERSION)
sha=$(pin MESA_SHA256)
[[ -n $ver && -n $sha ]] || { echo "mesa-build: no MESA_VERSION/MESA_SHA256 in not/upstream.conf"; exit 1; }
work=${MESA_WORK:-/scratch/rainyday/us/mesa}
notgpu=${NOTGPU:-0}
venus=${VENUS:-0}                       # (0169: with NOTGPU=1, Mesa's venus too: vulkan_virtio.dll, tools/mesa-venus.patch)
((venus)) && notgpu=1
here=$(cd "$(dirname "$0")" && pwd)
osuf= dsuf= ssuf=
if ((notgpu)); then
  phash=$(sha256sum < "$here/mesa-notgpu.patch" | cut -c1-12)
  osuf=-notgpu dsuf=,virgl ssuf=" notgpu-$phash"
fi
vk=
if ((venus)); then
  phash=$(cat "$here/mesa-notgpu.patch" "$here/mesa-venus.patch" | sha256sum | cut -c1-12)
  osuf=-venus vk=virtio ssuf=" venus-$phash"
fi
T=x86_64-w64-mingw32 cpuf=x86_64 cpu=x86_64
if [[ ${MESA_ARCH:-x86_64} == i386 ]]; then   # (32-bit, for syswow64: WoW64's wined3d, 0200)
  T=i686-w64-mingw32 cpuf=x86 cpu=i686 osuf+=-i386 ssuf+=" i386"
fi
out=${1:-$work/out$osuf}
py=${MESA_PY:-/scratch/rainyday/us/venv}
opts=(-Dplatforms=windows -Dgallium-drivers=softpipe$dsuf -Dvulkan-drivers=$vk -Dllvm=disabled -Degl=disabled
      -Dgles1=disabled -Dgles2=disabled -Dglx=disabled -Dosmesa=false -Dbuild-tests=false -Dzstd=disabled
      -Dexpat=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dmicrosoft-clc=disabled -Dshader-cache=disabled
      -Dbuildtype=release -Db_ndebug=true -Dzlib=disabled
      -Dmin-windows-version=7          # (Windows 7's API: no WaitOnAddress; ReactOS's ntdll maps its API set, but stay low)
      "-Dc_args=-Dqsort_s=rainyday_qsort_s" "-Dcpp_args=-Dqsort_s=rainyday_qsort_s")   # (ours: below)
stamp="$ver ${opts[*]} qsort_s-3$ssuf"
if [[ -f $out/opengl32.dll && -f $out/libgallium_wgl.dll && -f $out/stamp && $(cat "$out/stamp") == "$stamp" ]]; then
  echo "mesa-build: $out/opengl32.dll, libgallium_wgl.dll (cached)"; exit 0
fi
[[ -x $py/bin/meson ]] || { echo "mesa-build: no meson in $py: python3 -m venv $py && $py/bin/pip install meson mako pyyaml packaging"; exit 1; }
mkdir -p "$work" "$out"
tar=$work/mesa-$ver.tar.xz
[[ -f $tar ]] || curl -sSfL -o "$tar" "https://archive.mesa3d.org/mesa-$ver.tar.xz"
echo "$sha  $tar" | sha256sum -c --quiet || { echo "mesa-build: $tar is not the tarball pinned here"; exit 1; }
src=$work/mesa-$ver
[[ -d $src ]] || tar -C "$work" -xf "$tar"
if ((notgpu)); then                     # (the patched source: its own, made again when the patch changes)
  psrc=$work/mesa-$ver-notgpu-$phash
  if [[ ! -d $psrc ]]; then
    rm -rf "$psrc.tmp" && mkdir -p "$psrc.tmp" && tar -C "$psrc.tmp" --strip-components=1 -xf "$tar"
    patch -s -d "$psrc.tmp" -p1 < "$here/mesa-notgpu.patch" &&
      { ((!venus)) || patch -s -d "$psrc.tmp" -p1 < "$here/mesa-venus.patch"; } && mv "$psrc.tmp" "$psrc"
  fi
  src=$psrc
fi
cat > "$work/mingw-$cpu.txt" <<EOF
[binaries]
c = '$T-gcc'
cpp = '$T-g++'
ar = '$T-ar'
strip = '$T-strip'
windres = '$T-windres'
pkg-config = 'false'
[host_machine]
system = 'windows'
cpu_family = '$cpuf'
cpu = '$cpu'
endian = 'little'
EOF
b=$work/build-$(echo "$stamp" | sha256sum | cut -c1-12)     # (a build per version and options)
mkdir -p "$b"
# ReactOS's msvcrt has no qsort_s (Mesa's util/u_qsort.h): ours, under its own name (mingw's libmsvcrt.a has
# a qsort_s too), MSVC's form (the context first to the comparison). A heap sort: no recursion, no memory
cat > "$b/qsort_s.c" <<'EOF'
#include <stddef.h>
static void swap(unsigned char *a, unsigned char *b, size_t n)
{
    while (n--) { unsigned char t = *a; *a++ = *b; *b++ = t; }
}
static void sift(unsigned char *base, size_t root, size_t end, size_t size,
                 int (*cmp)(void *, const void *, const void *), void *ctx)
{
    for (size_t child; (child = 2 * root + 1) < end; root = child) {
        if (child + 1 < end && cmp(ctx, base + child * size, base + (child + 1) * size) < 0)
            child++;
        if (cmp(ctx, base + root * size, base + child * size) >= 0)
            return;
        swap(base + root * size, base + child * size, size);
    }
}
void rainyday_qsort_s(void *b, size_t n, size_t size, int (*cmp)(void *, const void *, const void *), void *ctx)
{
    unsigned char *base = b;
    if (n < 2 || !size)
        return;
    for (size_t i = n / 2; i-- > 0;)
        sift(base, i, n, size, cmp, ctx);
    for (size_t end = n - 1; end > 0; end--) {
        swap(base, base + end * size, size);
        sift(base, 0, end, size, cmp, ctx);
    }
}
/* (stdlib.h declares it dllimport: calls go through this pointer) */
#ifdef __i386__  /* (i386's C names have an underscore in front: the linker looks for __imp__rainyday_qsort_s) */
void (*_imp__rainyday_qsort_s)(void *, size_t, size_t, int (*)(void *, const void *, const void *), void *) =
    rainyday_qsort_s;
#else
void (*__imp_rainyday_qsort_s)(void *, size_t, size_t, int (*)(void *, const void *, const void *), void *) =
    rainyday_qsort_s;
#endif
EOF
$T-gcc -O2 -Wall -c -o "$b/qsort_s.o" "$b/qsort_s.c"
export PATH=$py/bin:$PATH
[[ -f $b/build.ninja ]] || meson setup "$b" "$src" --cross-file "$work/mingw-$cpu.txt" "${opts[@]}" \
  -Dc_link_args="-static -static-libgcc $b/qsort_s.o" -Dcpp_link_args="-static -static-libgcc -static-libstdc++ $b/qsort_s.o"
( ulimit -v 4000000; timeout 7200 nice -n 19 ninja -C "$b" -j2 )
for n in opengl32 libgallium_wgl; do
  dll=$(find "$b" -name $n.dll | head -1)
  [[ -n $dll ]] || { echo "mesa-build: no $n.dll built"; exit 1; }
  $T-strip -o "$out/$n.dll" "$dll"
done
if ((venus)); then
  dll=$(find "$b" -name libvulkan_virtio.dll | head -1)
  [[ -n $dll ]] || { echo "mesa-build: no libvulkan_virtio.dll built"; exit 1; }
  x86_64-w64-mingw32-strip -o "$out/vulkan_virtio.dll" "$dll"
  api=$(sed -n 's/.*"api_version": "\([0-9.]*\)".*/\1/p' "$(find "$b" -name 'virtio_icd.x86_64.json' | head -1)")
  printf '{\n    "file_format_version": "1.0.0",\n    "ICD": { "library_path": ".\\\\vulkan_virtio.dll", "api_version": "%s" }\n}\n' \
    "${api:-1.3.0}" > "$out/virtio_icd.json"     # (the loader's manifest: the DLL beside it; Mesa's names a Linux .so)
fi
echo "$stamp" > "$out/stamp"
echo "mesa-build: $out/opengl32.dll, libgallium_wgl.dll"; ((!venus)) || echo "mesa-build: $out/vulkan_virtio.dll, virtio_icd.json"
