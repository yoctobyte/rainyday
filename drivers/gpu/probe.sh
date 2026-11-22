#!/usr/bin/env bash
# drivers/gpu/probe.sh FILE.c: one DRM file compiled (syntax only) on the
# kernel side, its first errors shown. LKPI, DRMKMOD: the trees (defaults ~/gpu-ref).
here=$(cd "$(dirname "$0")" && pwd)
FREEBSD=${FREEBSD:-$HOME/gpu-ref/freebsd-src/sys}
arch=${TMPDIR:-/tmp}/rainyday-gpu-arch   # machine/ and x86/: amd64's and x86's headers
mkdir -p "$arch"; ln -sfn "$FREEBSD/amd64/include" "$arch/machine"; ln -sfn "$FREEBSD/x86/include" "$arch/x86"
# the interface headers FreeBSD's build generates (device_if.h from kern/device_if.m ...)
gen=$arch/gen; mkdir -p "$gen"
for m in kern/device_if.m kern/bus_if.m dev/pci/pci_if.m dev/pci/pcib_if.m; do
  b=$(basename "$m" .m); [ -f "$gen/$b.h" ] || (cd "$gen" && awk -f "$FREEBSD/tools/makeobjops.awk" "$FREEBSD/$m" -h)
done
[ -f "$gen/vnode_if.h" ] || (cd "$gen" && awk -f "$FREEBSD/tools/vnode_if.awk" "$FREEBSD/kern/vnode_if.src" -h && \
  awk -f "$FREEBSD/tools/vnode_if.awk" "$FREEBSD/kern/vnode_if.src" -p && awk -f "$FREEBSD/tools/vnode_if.awk" "$FREEBSD/kern/vnode_if.src" -q)
# headers Linux has and drm-kmod lacks (linux-headers lists them), after drm-kmod's
LINUX=${LINUX:-$HOME/gpu-ref/linux-6.14}
extra=$arch/linux-extra
while read -r h; do [ -n "$h" ] && mkdir -p "$extra/$(dirname "$h")" && ln -sfn "$LINUX/include/$h" "$extra/$h"; done < "$here/linux-headers"
LKPI=${LKPI:-$HOME/gpu-ref/freebsd-src/sys/compat/linuxkpi/common/include}
DRMKMOD=${DRMKMOD:-$HOME/gpu-ref/drm-kmod}
# as drm-kmod's drm/Makefile, our fbsd/ first
mod=${MOD:-drm}
exec gcc ${COMPILE:--fsyntax-only} -std=gnu11 -ffreestanding -nostdinc -isystem "$(gcc -print-file-name=include)" \
  -U__linux__ -U__linux -Ulinux -U__gnu_linux__ -D_KERNEL -DKLD_MODULE -D__FreeBSD__=14 -D__FreeBSD_version=1500000 \
  -DLINUXKPI_VERSION=61400 "-DKBUILD_MODNAME=\"$mod\"" "-DLINUXKPI_PARAM_PREFIX=${mod}_" -DDRM_SYSCTL_PARAM_PREFIX=_dri \
  $(sed 's/^/-DCONFIG_/' "$here/kconfig" | tr '\n' ' ') \
  -include "$LKPI/linux/compiler_types.h" -include "$LKPI/linux/kconfig.h" \
  -I"$here/fbsd" -I"$DRMKMOD/linuxkpi/gplv2/include" -I"$DRMKMOD/linuxkpi/bsd/include" -I"$LKPI" -I"$LKPI/../../dummy/include" \
  -I"$DRMKMOD/drivers/gpu/drm" -I"$DRMKMOD/include" -I"$DRMKMOD/include/drm" -I"$DRMKMOD/include/uapi" -I"$DRMKMOD/drivers/gpu" -I"$extra" \
  -I"$arch" -I"$gen" -I"$FREEBSD" -I"$FREEBSD/contrib/ck/include" \
  -Wno-pointer-sign -fmax-errors=${MAXERR:-15} "$@"
