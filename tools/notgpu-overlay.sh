#!/usr/bin/env bash
# A test-only overlay with not-gpu for rulswtest's VM (ticket 0120): not-gpu built for musl against Alpine's
# virglrenderer package, with what it loads at run time (musl, EGL, Mesa's gallium: llvmpipe, Alpine's prebuilt;
# poke 12-12: allowed for tests, we build no LLVM), as one tar to unpack at /opt/alp, and a wrapper for
# /usr/lib/not/not-gpu. Rainyday's real image is not touched (whether these packages go in: the owner's, 0120).
# Made rootless: Alpine's apk.static (tools/gfxroot.sh's) into a build root, bwrap for building inside it.
#   tools/notgpu-overlay.sh [OUTDIR]   (default /scratch/rainyday/us/notgpu-overlay: alp.tar, not-gpu.sh)
#   ALPINE=v3.24  NOTGPU_ROOT=DIR (the build root; default /scratch/rainyday/us/alpine-notgpu)
#   NOTGPU_HW=1: for a real GPU instead (the NUC's, 0120): Mesa's hardware drivers too (iris, crocus: Intel's), and
#     the wrapper on the GPU's render node (NOTGPU_NODE, default /dev/dri/renderD128), not llvmpipe surfaceless
#   NOTGPU_VK=1: Vulkan contexts too (0169: venus): not-gpu built with ENABLE_VENUS, Alpine's virgl_render_server
#     (behind a wrapper, rs.sh: it is musl's), its Vulkan loader and lavapipe (Mesa's software Vulkan, on LLVM like
#     llvmpipe) with a manifest naming /opt/alp; default OUTDIR .../notgpu-overlay-vk
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
hw=${NOTGPU_HW:-0}
vk=${NOTGPU_VK:-0}
out=${1:-/scratch/rainyday/us/notgpu-overlay$( ((hw)) && echo -hw)$( ((vk)) && echo -vk)}
R=${NOTGPU_ROOT:-/scratch/rainyday/us/alpine-notgpu}
rel=${ALPINE:-v3.24}
G=$HOME/.cache/rainyday-gfx
[[ -x $G/apkt/sbin/apk.static ]] || "$here/gfxroot.sh" > /dev/null     # (it fetches apk.static, and Alpine's keys)
"$here/virgl-build.sh" > /dev/null                                   # (the pinned 1.3.0 tarball: vtest's sources)
[[ -e $R/usr/lib/libGL.so.1 || ! -x $R/usr/bin/gcc ]] ||   # (roots made before mesa-gl was in the list)
  "$G/apkt/sbin/apk.static" --root "$R" --usermode --arch x86_64 add mesa-gl > /dev/null 2>&1 || true
if [[ ! -x $R/usr/bin/gcc ]]; then
  mkdir -p "$R/etc/apk/keys"
  cp "$G"/root/etc/apk/keys/*.pub "$R/etc/apk/keys/"
  printf 'https://dl-cdn.alpinelinux.org/alpine/%s/main\nhttps://dl-cdn.alpinelinux.org/alpine/%s/community\n' "$rel" "$rel" > "$R/etc/apk/repositories"
  "$G/apkt/sbin/apk.static" --root "$R" --initdb --usermode --arch x86_64 --update-cache add alpine-baselayout busybox \
    musl-dev gcc pkgconf meson samurai py3-yaml python3 virglrenderer virglrenderer-dev libepoxy-dev libdrm-dev \
    mesa-dev mesa-egl mesa-gl mesa-gles mesa-dri-gallium > /dev/null 2>&1 || true    # (the triggers' errors: busybox's links, below)
  for a in sh ls cat env mkdir rm cp grep sed head tail sleep tar awk sort wc; do [[ -e $R/bin/$a ]] || ln -s busybox "$R/bin/$a"; done
fi
if ((vk)) && [[ ! -e $R/usr/lib/libvulkan_lvp.so ]]; then
  "$G/apkt/sbin/apk.static" --root "$R" --usermode --arch x86_64 add mesa-vulkan-swrast vulkan-loader > /dev/null 2>&1 || true
  [[ -e $R/usr/lib/libvulkan_lvp.so ]] || { echo "notgpu-overlay: no lavapipe (mesa-vulkan-swrast) in $R"; exit 1; }
fi
for a in awk sort wc; do [[ -e $R/bin/$a ]] || ln -s busybox "$R/bin/$a"; done
mkdir -p "$R/src"
[[ -d $R/src/virglrenderer-1.3.0 ]] || tar -C "$R/src" -xjf /scratch/rainyday/us/virgl/virglrenderer-1.3.0.tar.bz2
vh=$(sha256sum < "$here/virgl-vtest.patch" | cut -c1-12)     # (tools/virgl-vtest.patch, 0169: vtest's file fresh, then patched)
if [[ ! -f $R/src/virglrenderer-1.3.0/.rainyday-vtest-$vh ]]; then
  tar -C "$R/src/virglrenderer-1.3.0" --strip-components=1 -xjf /scratch/rainyday/us/virgl/virglrenderer-1.3.0.tar.bz2 \
    virglrenderer-1.3.0/vtest/vtest_renderer.c && patch -s -d "$R/src/virglrenderer-1.3.0" -p1 < "$here/virgl-vtest.patch" &&
    rm -f "$R"/src/virglrenderer-1.3.0/.rainyday-vtest-* && touch "$R/src/virglrenderer-1.3.0/.rainyday-vtest-$vh"
fi
cp "$here/../not/not-gpu.c" "$R/src/"
bwrap --bind "$R" / --proc /proc --dev /dev --tmpfs /tmp --unshare-pid --die-with-parent /bin/sh -c '
  set -e; cd /src; HW='"$hw"'; VK='"$vk"'; S=virglrenderer-1.3.0; B=b; VEN=false
  [ "$VK" = 1 ] && B=bv VEN=true     # (vtest built with venus: config.h'"'"'s ENABLE_VENUS, for not-gpu'"'"'s flags)
  [ -f $B/build.ninja ] || meson setup $B $S -Dplatforms=egl -Dvenus=$VEN -Dtests=false -Dvideo=false -Dbuildtype=release > setup.log
  ulimit -v 3000000; nice -n 19 samu -C $B -j2 > build.log
  nice -n 19 gcc -O2 -Wall -std=gnu11 -imacros $B/config.h $(pkg-config --cflags libdrm) -I$S/src/drm/drm-uapi -I$S/src \
    -I$S/src/mesa -I$S/src/mesa/util -I$S/src/mesa/compat -I$S/src/mesa/pipe -I$S/vtest -I$B/src -I$S/src/gallium/include \
    -o not-gpu not-gpu.c $B/vtest/libvtest.a $B/src/gallium/libgallium.a $B/src/mesa/libmesa.a /usr/lib/libvirglrenderer.so.1 \
    -lepoxy -lpthread -lm
  vkd=""; [ "$VK" = 1 ] && vkd="/usr/libexec/virgl_render_server /usr/lib/libvulkan.so.1 /usr/lib/libvulkan_lvp.so"
  hwd=""; [ "$HW" = 1 ] && for d in /usr/lib/dri/iris_dri.so /usr/lib/dri/crocus_dri.so /usr/lib/gbm/dri_gbm.so; do [ -e $d ] && hwd="$hwd $d"; done   # (gbm/dri_gbm.so: libgbm'"'"'s backend, which virglrenderer'"'"'s render-node path needs)
  for f in /src/not-gpu /usr/lib/libEGL.so.1 /usr/lib/libGL.so.1 /usr/lib/dri/swrast_dri.so $hwd $vkd; do /lib/ld-musl-x86_64.so.1 --list $f; done 2>/dev/null |
    awk "{print \$3}" | grep "^/" | sort -u > /tmp/list
  echo /lib/ld-musl-x86_64.so.1 >> /tmp/list; echo /usr/lib/libEGL.so.1 >> /tmp/list; echo /usr/lib/libGL.so.1 >> /tmp/list
  echo /usr/lib/dri/swrast_dri.so >> /tmp/list    # (libGL: epoxy opens it for a desktop GL context)
  for d in $hwd $vkd; do echo $d >> /tmp/list; done   # (NOTGPU_HW: the GPU drivers Mesa opens by name; NOTGPU_VK: the
                                                      #  render server, the loader and lavapipe, each opened by path)
  cp /tmp/list /src/closure.list'
(( $(wc -l < "$R/src/closure.list") > 10 )) || { echo "notgpu-overlay: not-gpu's libraries not found"; exit 1; }
rm -rf "$out/root" && mkdir -p "$out/root"
while read -r f; do mkdir -p "$out/root$(dirname "$f")"; cp -L "$R$f" "$out/root$f"; done < "$R/src/closure.list"
cp "$R/src/not-gpu" "$out/root/not-gpu"
if ((vk)); then
  printf '#!/bin/sh\n# test-only (0169): Alpine'"'"'s venus render server, musl'"'"'s, from /opt/alp\nA=/opt/alp\nexec $A/lib/ld-musl-x86_64.so.1 --library-path $A/lib:$A/usr/lib $A/usr/libexec/virgl_render_server "$@"\n' > "$out/root/rs.sh"
  chmod 755 "$out/root/rs.sh"
  printf '{ "file_format_version": "1.0.0", "ICD": { "library_path": "/opt/alp/usr/lib/libvulkan_lvp.so", "api_version": "1.3.0" } }\n' > "$out/root/lvp_icd.json"
fi
tar -C "$out/root" -cf "$out/alp.tar" .
if ((hw)); then
cat > "$out/not-gpu.sh" <<'W'
#!/bin/sh
# test-only (0120): not-gpu from the Alpine overlay at /opt/alp, on the GPU's render node (its Mesa driver by name)
A=/opt/alp
export LIBGL_DRIVERS_PATH=$A/usr/lib/dri GBM_BACKENDS_PATH=$A/usr/lib/gbm NOTGPU_NODE=${NOTGPU_NODE:-/dev/dri/renderD128} NOTGPU_LOG=${NOTGPU_LOG:-}
exec $A/lib/ld-musl-x86_64.so.1 --library-path $A/lib:$A/usr/lib $A/not-gpu
W
else
cat > "$out/not-gpu.sh" <<'W'
#!/bin/sh
# test-only (0120): not-gpu from the Alpine overlay at /opt/alp (llvmpipe, EGL surfaceless: no GPU in the VM)
A=/opt/alp
export LIBGL_DRIVERS_PATH=$A/usr/lib/dri NOTGPU_SOFT=1 NOTGPU_LOG=${NOTGPU_LOG:-} LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe
W
if ((vk)); then
cat >> "$out/not-gpu.sh" <<'W'
# (NOTGPU_VK, 0169: venus's render server through its wrapper, on lavapipe by the overlay's manifest)
export RENDER_SERVER_EXEC_PATH=$A/rs.sh VK_DRIVER_FILES=$A/lvp_icd.json VK_ICD_FILENAMES=$A/lvp_icd.json
W
fi
echo 'exec $A/lib/ld-musl-x86_64.so.1 --library-path $A/lib:$A/usr/lib $A/not-gpu' >> "$out/not-gpu.sh"
fi
chmod +x "$out/not-gpu.sh"
echo "notgpu-overlay: $out/alp.tar ($(du -h "$out/alp.tar" | cut -f1)), $out/not-gpu.sh"
