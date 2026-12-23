#!/usr/bin/env bash
# drivers/gpu/fetch.sh [DIR]: the three trees drivers/gpu builds from, at the
# revisions it was made with, into DIR (default ~/gpu-ref, where the Makefile
# looks; elsewhere: DRMKMOD=, LINUX=, FREEBSD=DIR/freebsd-src/sys, LKPI=). About
# 1.5 GB: one commit of each, and of FreeBSD and Linux only the directories used.
# Needs git 2.27 or later. A tree that is there already is left alone.
set -euo pipefail
dir=${1:-$HOME/gpu-ref}
mkdir -p "$dir"; dir=$(cd "$dir" && pwd)
freebsd=(
  sys/amd64/include sys/bsm sys/compat/linuxkpi sys/compat/x86bios sys/contrib/ck
  sys/contrib/dev/acpica sys/crypto sys/ddb sys/dev/acpica sys/dev/agp sys/dev/backlight
  sys/dev/drm2 sys/dev/fb sys/dev/iicbus sys/dev/iommu sys/dev/pci sys/dev/smbus
  sys/dev/usb/controller sys/dev/vt sys/fs/pseudofs sys/kern sys/libkern sys/net
  sys/net80211 sys/netinet sys/netinet6 sys/opencrypto sys/security sys/sys sys/teken
  sys/tools sys/vm sys/x86/include sys/x86/pci
)
linux=(
  /drivers/gpu/drm/ /include/drm/ /include/uapi/drm/ /include/linux/dma-buf.h
  '/include/linux/dma-fence*.h' /include/linux/dma-resv.h /include/linux/sync_file.h
  /drivers/dma-buf/ /LICENSES/ /include/linux/ /drivers/virtio/
  /include/uapi/linux/virtio_gpu.h /include/uapi/linux/virtio_config.h
  /include/uapi/linux/virtio_ring.h /include/uapi/linux/virtio_pci.h
  /include/uapi/linux/virtio_ids.h '/include/uapi/linux/virtio_*.h'
  /include/uapi/linux/vhost_types.h
)
tree() { # NAME URL COMMIT MODE [PATTERN...]
  local d=$dir/$1 url=$2 rev=$3 mode=$4; shift 4
  [[ ! -e $d ]] || { echo "fetch: $d is there: left alone"; return; }
  git init -q "$d.new"
  git -C "$d.new" remote add origin "$url"
  git -C "$d.new" config remote.origin.promisor true
  git -C "$d.new" config remote.origin.partialclonefilter blob:none
  git -C "$d.new" fetch -q --depth 1 --filter=blob:none origin "$rev"
  [[ $# == 0 ]] || git -C "$d.new" sparse-checkout set "$mode" "$@"
  git -C "$d.new" checkout -q "$rev"
  mv "$d.new" "$d"
  echo "fetch: $d ($rev)"
}
tree drm-kmod https://github.com/freebsd/drm-kmod.git 98be24dc99949e0c040e02def52d125e6ddad179 all
tree freebsd-src https://github.com/freebsd/freebsd-src.git 6dc19a71f70c99b36e4384aff75b3d71033e71c5 --cone "${freebsd[@]}"
tree linux-6.14 https://github.com/torvalds/linux.git 38fec10eb60d687e30c8c6b5420d86e8149f7557 --no-cone "${linux[@]}"
