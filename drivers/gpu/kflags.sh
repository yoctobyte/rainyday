#!/usr/bin/env bash
# drivers/gpu/kflags.sh: the kernel side's compiler flags (gcc), as
# drm-kmod's drm/Makefile has them, our own fbsd/ headers first. Makes, under
# $TMPDIR/rainyday-gpu-arch, machine/ and x86/ (amd64's and x86's headers),
# the headers FreeBSD's build generates (device_if.h, bus_if.h, pci_if.h,
# vnode_if.h), and the Linux headers drm-kmod lacks (linux-headers).
# The trees: FREEBSD=, LKPI=, DRMKMOD=, LINUX= (defaults under ~/gpu-ref).
# MOD=: KBUILD_MODNAME (default drm); kconfig-MOD: that module's options too.
here=$(cd "$(dirname "$0")" && pwd)
FREEBSD=${FREEBSD:-$HOME/gpu-ref/freebsd-src/sys}
arch=${TMPDIR:-/tmp}/rainyday-gpu-arch   # machine/ and x86/: amd64's and x86's headers
mkdir -p "$arch"; [ -e "$arch/machine" ] || ln -sfn "$FREEBSD/amd64/include" "$arch/machine" 2>/dev/null; [ -e "$arch/x86" ] || ln -sfn "$FREEBSD/x86/include" "$arch/x86" 2>/dev/null
# the interface headers FreeBSD's build generates (device_if.h from kern/device_if.m ...)
gen=$arch/gen; mkdir -p "$gen"
for m in kern/device_if.m kern/bus_if.m dev/pci/pci_if.m dev/pci/pcib_if.m dev/pci/pci_iov_if.m dev/iicbus/iicbus_if.m dev/iicbus/iicbb_if.m dev/backlight/backlight_if.m dev/fb/fb_if.m compat/linuxkpi/common/src/lkpi_iic_if.m; do
  b=$(basename "$m" .m); [ -f "$gen/$b.c" ] || (cd "$gen" && awk -f "$FREEBSD/tools/makeobjops.awk" "$FREEBSD/$m" -h -c)
done
[ -f "$gen/vnode_if.h" ] || (cd "$gen" && awk -f "$FREEBSD/tools/vnode_if.awk" "$FREEBSD/kern/vnode_if.src" -h && \
  awk -f "$FREEBSD/tools/vnode_if.awk" "$FREEBSD/kern/vnode_if.src" -p && awk -f "$FREEBSD/tools/vnode_if.awk" "$FREEBSD/kern/vnode_if.src" -q)
# headers Linux has and drm-kmod lacks (linux-headers lists them), after drm-kmod's
LINUX=${LINUX:-$HOME/gpu-ref/linux-6.14}
extra=$arch/linux-extra
while read -r h; do [ -n "$h" ] && [ ! -e "$extra/$h" ] && mkdir -p "$extra/$(dirname "$h")" && ln -sfn "$LINUX/include/$h" "$extra/$h"; done < "$here/linux-headers"
# and Linux's headers that replace drm-kmod's (linux-headers-first: where
# drm-kmod has a stub, e.g. drm_gem_atomic_helper.h), before drm-kmod's
first=$arch/linux-first
while read -r h; do [ -n "$h" ] && [ ! -e "$first/$h" ] && mkdir -p "$first/$(dirname "$h")" && ln -sfn "$LINUX/include/$h" "$first/$h"; done < "$here/linux-headers-first"
# the kernel options' headers (opt_*.h): none set
if [ ! -f "$gen/opt.done" ]; then
  for o in $(grep -rhoE '^#include "opt_[a-z0-9_]+\.h"' "$FREEBSD/kern" "$FREEBSD/compat/linuxkpi" "$FREEBSD/sys" "$FREEBSD/vm" "$FREEBSD/dev/pci" "$FREEBSD/net" "$FREEBSD/security" "$FREEBSD/x86" "$FREEBSD/amd64" | sed 's/.*"\(.*\)"/\1/' | sort -u); do
    [ -f "$gen/$o" ] || : > "$gen/$o"
  done
  : > "$gen/opt.done"
fi
LKPI=${LKPI:-$HOME/gpu-ref/freebsd-src/sys/compat/linuxkpi/common/include}
DRMKMOD=${DRMKMOD:-$HOME/gpu-ref/drm-kmod}
mod=${MOD:-drm}
echo -std=gnu11 -ffreestanding -nostdinc -isystem "$(gcc -print-file-name=include)" \
  -U__linux__ -U__linux -Ulinux -U__gnu_linux__ -D_KERNEL -DKLD_MODULE -D__FreeBSD__=14 -D__FreeBSD_version=1500000 \
  $([ "$mod" = linuxkpi ] || echo -DLINUXKPI_VERSION=61400) $([ "$mod" = dmabuf ] && echo -DRAINYDAY_DMABUF_MOD) "-DKBUILD_MODNAME=\"$mod\"" "-DLINUXKPI_PARAM_PREFIX=${mod}_" -DDRM_SYSCTL_PARAM_PREFIX=_dri \
  $(cat "$here/kconfig" $([ -f "$here/kconfig-$mod" ] && echo "$here/kconfig-$mod") | sed 's/^/-DCONFIG_/' | tr '\n' ' ') \
  $([ "$mod" = i915kms ] && echo -DI915 -Wno-error=incompatible-pointer-types -I"$DRMKMOD/drivers/gpu/drm/i915" -I"$DRMKMOD/drivers/gpu/drm/i915/display") \
  -include "$LKPI/linux/compiler_types.h" -include "$LKPI/linux/kconfig.h" \
  -I"$here/fbsd" -I"$DRMKMOD/linuxkpi/gplv2/include" -I"$DRMKMOD/linuxkpi/bsd/include" -I"$LKPI" -I"$LKPI/../../dummy/include" \
  -I"$first" -I"$DRMKMOD/drivers/gpu/drm" -I"$DRMKMOD/include" -I"$DRMKMOD/include/drm" -I"$DRMKMOD/include/uapi" -I"$DRMKMOD/drivers/gpu" -I"$extra" \
  -I"$arch" -I"$gen" -I"$FREEBSD" -I"$FREEBSD/contrib/ck/include" \
  -Wno-pointer-sign 
