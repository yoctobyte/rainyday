#!/usr/bin/env bash
# A Debian package of Rainyday for an unmodified Debian (ticket 0234), the
# way linux-image-* brings a Linux kernel: the kernel, and the user-space
# drivers a stock system mounts with (FAT: fatfs and mount(8)'s helpers
# mount.vfat and mount.msdos; util-linux's mount runs them by itself).
# GRUB gets a "Rainyday" entry (multiboot2, root=UUID of /, then
# GRUB_CMDLINE_RAINYDAY from /etc/default/grub), not made the default:
# Debian's own kernel stays what boots unless one picks it (GRUB_DEFAULT=
# rainyday-VERSION, or grub-reboot).
#   tools/mkdeb.sh KERNEL.elf FATFS OUT_DIR [VERSION]
# Builds OUT_DIR/rainyday-kernel_VERSION_amd64.deb (dpkg-deb, as user).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 fatfs=$2 out=$3
ver=${4:-$(cd "$here/.." && git log -1 --format=%cd.%h --date=format:%Y%m%d 2>/dev/null || echo 0)}
t=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-deb.XXXXXX"); chmod 755 "$t"   # (the package's "./": as /)
trap 'chmod -R u+rwX "$t"; rm -rf -- "${t:?}"' EXIT
install -D -m 644 "$kernel" "$t/boot/rainyday-$ver.elf"
install -D -m 755 "$fatfs" "$t/usr/sbin/fatfs"
install -D -m 755 "$here/live/mount.vfat" "$t/usr/sbin/mount.vfat"
ln -s mount.vfat "$t/usr/sbin/mount.msdos"
install -d "$t/etc/grub.d" "$t/DEBIAN"
cat > "$t/etc/grub.d/42_rainyday" <<'EOF'
#!/bin/sh
# Rainyday's GRUB entries (package rainyday-kernel): each /boot/rainyday-*.elf,
# newest first, by multiboot2, with / by its UUID
set -e
prefix=/usr
exec_prefix=/usr
datarootdir=/usr/share
. "$pkgdatadir/grub-mkconfig_lib"
# (grub-mkconfig hands its scripts only the variables it knows of)
[ -r /etc/default/grub ] && . /etc/default/grub
for f in /etc/default/grub.d/*.cfg; do [ -r "$f" ] && . "$f"; done
for k in $(ls -r /boot/rainyday-*.elf 2>/dev/null); do
  v=${k#/boot/rainyday-}; v=${v%.elf}
  echo "Found Rainyday: $k" >&2
  echo "menuentry 'Rainyday $v' --class rainyday --id rainyday-$v {"
  prepare_grub_to_access_device "$(${grub_probe} --target=device "$k")" | sed 's/^/\t/'
  printf '\tmultiboot2 %s root=UUID=%s rw %s\n' "$(make_system_path_relative_to_its_root "$k")" "${GRUB_DEVICE_UUID}" "${GRUB_CMDLINE_RAINYDAY:-}"
  echo "}"
done
EOF
chmod 755 "$t/etc/grub.d/42_rainyday"
cat > "$t/DEBIAN/control" <<EOF
Package: rainyday-kernel
Version: $ver
Architecture: amd64
Maintainer: Rainyday developers <yoctobyte@users.noreply.github.com>
Section: kernel
Priority: optional
Description: Rainyday kernel, with its user-space FAT driver
 The Rainyday kernel for an unmodified Debian, with fatfs (FAT12/16/32
 over FUSE, confined) and mount.vfat/mount.msdos for mount(8). Adds a GRUB
 entry; Debian's own kernel stays the default.
EOF
for s in postinst postrm; do
  printf '#!/bin/sh\nset -e\nif command -v update-grub >/dev/null 2>&1 && [ -e /boot/grub/grub.cfg ]; then update-grub || true; fi\n' > "$t/DEBIAN/$s"
  chmod 755 "$t/DEBIAN/$s"
done
mkdir -p "$out"
dpkg-deb --root-owner-group -Zxz --build "$t" "$out/rainyday-kernel_${ver}_amd64.deb" >/dev/null
echo "$out/rainyday-kernel_${ver}_amd64.deb"
