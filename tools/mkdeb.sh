#!/usr/bin/env bash
# A Debian package of Rainyday for an unmodified Debian (ticket 0234), the
# way linux-image-* brings a Linux kernel: the kernel, and the user-space
# drivers a stock system mounts with (FAT: fatfs and mount(8)'s helpers
# mount.vfat and mount.msdos; util-linux's mount runs them by itself).
# GRUB gets a "Rainyday" entry (multiboot2, root=UUID of /, then
# GRUB_CMDLINE_RAINYDAY from /etc/default/grub), not made the default:
# Debian's own kernel stays what boots unless one picks it (GRUB_DEFAULT=
# rainyday-VERSION, or grub-reboot).
#   [USBHID=drivers/build/usbhid] [RUMPNIC=drivers/build/rumpnic] \
#   tools/mkdeb.sh KERNEL.elf FATFS OUT_DIR [VERSION]
# Builds OUT_DIR/rainyday-kernel_VERSION_amd64.deb (dpkg-deb, as user).
# To publish, the programs built by pxx (no glibc in them; see the copyright
# file below): make -C drivers PXX=... build-pxx/fatfs build-pxx/usbhid, and
# rumpnic by tools/rump-pxx-build.sh with ALLPXX=1 (OUT/rumpnic.pxx).
set -euo pipefail
umask 022
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 fatfs=$2 out=$3
ver=${4:-$(cd "$here/.." && git log -1 --format=%cd.%h --date=format:%Y%m%d 2>/dev/null || echo 0)}
t=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-deb.XXXXXX"); chmod 755 "$t"   # (the package's "./": as /)
trap 'chmod -R u+rwX "$t"; rm -rf -- "${t:?}"' EXIT
install -D -m 644 "$kernel" "$t/boot/rainyday-$ver.elf"
install -D -m 755 "$fatfs" "$t/usr/sbin/fatfs"
install -D -m 755 "$here/live/mount.vfat" "$t/usr/sbin/mount.vfat"
ln -s mount.vfat "$t/usr/sbin/mount.msdos"
# USB keyboards, mice and disks (USBHID=drivers/build/usbhid) and network
# cards no kernel driver takes (RUMPNIC=drivers/build/rumpnic: NetBSD's
# wm, igc, re, rge, pcn), as on the live image: systemd units, each only on
# Rainyday (ConditionKernelVersion), early, as their own system users
# (sysusers.d), confined by the drivers themselves
sd=$t/usr/lib/systemd/system
install -d "$t/usr/lib/sysusers.d"
unit_cond='ConditionKernelVersion=*rainyday*'
if [[ -n ${USBHID:-} ]]; then
  install -D -m 755 "$USBHID" "$t/usr/sbin/usbhid"
  install -D -m 755 "$here/live/rainyday-gate-usb" "$t/usr/sbin/rainyday-gate-usb"
  install -d "$sd/sysinit.target.wants"
  cat > "$sd/rainyday-gate-usb.service" <<EOF
[Unit]
Description=Rainyday: USB controllers no kernel driver took, to the device gate
$unit_cond
DefaultDependencies=no
Before=sysinit.target
[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/usr/sbin/rainyday-gate-usb
# (1: no such controller)
SuccessExitStatus=1
EOF
  ln -s ../rainyday-gate-usb.service "$sd/sysinit.target.wants/rainyday-gate-usb.service"
  cat > "$sd/rainyday-usbhid@.service" <<EOF
[Unit]
Description=Rainyday USB driver %i (keyboards, mice, disks)
Documentation=https://github.com/yoctobyte/rainyday
$unit_cond
DefaultDependencies=no
After=systemd-sysusers.service rainyday-gate-usb.service
Wants=rainyday-gate-usb.service
Before=sysinit.target
[Service]
# (each takes the first USB controller nobody holds; -w: waits for one)
ExecStart=/usr/sbin/usbhid -w -u drv-usb
Restart=always
RestartSec=2
[Install]
WantedBy=sysinit.target
EOF
  for i in 1 2 3 4 5 6 7 8; do ln -s ../rainyday-usbhid@.service "$sd/sysinit.target.wants/rainyday-usbhid@$i.service"; done
  printf 'u drv-usb - "Rainyday USB driver" /var/empty\n' >> "$t/usr/lib/sysusers.d/rainyday.conf.part"
fi
if [[ -n ${RUMPNIC:-} ]]; then
  install -D -m 755 "$RUMPNIC" "$t/usr/sbin/rumpnic"
  install -D -m 755 "$here/live/rainyday-gate-nics" "$t/usr/sbin/rainyday-gate-nics"
  install -D -m 644 "$here/../drivers/rumpnic/NOTICE.netbsd" "$t/usr/share/doc/rainyday-kernel/NOTICE.netbsd"
  install -d "$sd/sysinit.target.wants"
  cat > "$sd/rainyday-gate-nics.service" <<EOF
[Unit]
Description=Rainyday: network cards no kernel driver took, to the device gate
$unit_cond
DefaultDependencies=no
After=systemd-udev-trigger.service
Before=sysinit.target network-pre.target
[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/usr/sbin/rainyday-gate-nics
# (1: no such card)
SuccessExitStatus=1
EOF
  cat > "$sd/rainyday-rumpnic@.service" <<EOF
[Unit]
Description=Rainyday network card driver %i (NetBSD's, as a process)
$unit_cond
DefaultDependencies=no
After=rainyday-gate-nics.service systemd-sysusers.service
Wants=rainyday-gate-nics.service
Before=network-pre.target
[Service]
ExecStart=/usr/sbin/rumpnic -w -u drv-net
Restart=always
RestartSec=2
[Install]
WantedBy=sysinit.target
EOF
  ln -s ../rainyday-gate-nics.service "$sd/sysinit.target.wants/rainyday-gate-nics.service"
  for i in 1 2; do ln -s ../rainyday-rumpnic@.service "$sd/sysinit.target.wants/rainyday-rumpnic@$i.service"; done
  printf 'u drv-net - "Rainyday network card driver" /var/empty\n' >> "$t/usr/lib/sysusers.d/rainyday.conf.part"
fi
if [[ -e $t/usr/lib/sysusers.d/rainyday.conf.part ]]; then
  mv "$t/usr/lib/sysusers.d/rainyday.conf.part" "$t/usr/lib/sysusers.d/rainyday.conf"
else
  rmdir "$t/usr/lib/sysusers.d"
fi
# grub-install, diverted: Debian's grub packages run it from their postinst
# (an upgrade: BIOS boot code to the disk, GRUB to the ESP). On Rainyday it
# is not run (its writes to the boot disk and the ESP are Debian's kernel's
# to make; and without /sys/firmware/efi the EFI one fails, which left the
# package half-configured): the call is kept, and the next boot of Debian's
# kernel makes it (rainyday-grub-install-replay). Elsewhere: Debian's own.
install -d "$t/usr/sbin" "$sd/multi-user.target.wants"
cat > "$t/usr/sbin/grub-install" <<'EOF'
#!/bin/sh
# Debian's grub-install (diverted by rainyday-kernel to grub-install.distrib);
# on Rainyday postponed to the next boot of Debian's kernel
case $(uname -r) in
*rainyday*)
  mkdir -p /var/lib/rainyday-kernel
  echo "$*" >> /var/lib/rainyday-kernel/grub-install-skipped
  echo "grub-install $*: not on Rainyday; done at the next boot of Debian's kernel" >&2
  exit 0 ;;
esac
exec /usr/sbin/grub-install.distrib "$@"
EOF
cat > "$t/usr/sbin/rainyday-grub-install-replay" <<'EOF'
#!/bin/sh
# the grub-install calls made while on Rainyday, now (Debian's kernel), each once
set -f
f=/var/lib/rainyday-kernel/grub-install-skipped
[ -s "$f" ] || exit 0
r=0
awk '!seen[$0]++' "$f" | while read -r a; do
  echo "rainyday-grub-install-replay: grub-install $a"
  # shellcheck disable=SC2086
  /usr/sbin/grub-install.distrib $a || exit 1
done || r=1
[ $r = 0 ] && rm -f "$f"
exit $r
EOF
chmod 755 "$t/usr/sbin/grub-install" "$t/usr/sbin/rainyday-grub-install-replay"
cat > "$sd/rainyday-grub-install-replay.service" <<'EOF'
[Unit]
Description=grub-install calls postponed while on Rainyday, made on Debian's kernel
ConditionKernelVersion=!*rainyday*
ConditionPathExists=/var/lib/rainyday-kernel/grub-install-skipped
RequiresMountsFor=/boot /boot/efi
[Service]
Type=oneshot
ExecStart=/usr/sbin/rainyday-grub-install-replay
[Install]
WantedBy=multi-user.target
EOF
ln -s ../rainyday-grub-install-replay.service "$sd/multi-user.target.wants/rainyday-grub-install-replay.service"
# /usr/share/doc/rainyday-kernel/copyright (Debian's machine-readable
# format): the kernel's and our programs' MIT licence; the runtime pxx puts
# into what it compiles (zlib); NetBSD's notices for rumpnic. A program
# linked by gcc carries glibc's static parts (LGPL-2.1+, with its own
# obligations for a binary given out): said so, and warned about; build the
# programs with pxx (make -C drivers PXX=...) for a package to publish.
doc=$t/usr/share/doc/rainyday-kernel
install -d "$doc"
gccbuilt= pxxbuilt=
for b in "$t"/usr/sbin/fatfs "$t"/usr/sbin/usbhid "$t"/usr/sbin/rumpnic; do
  [[ -e $b ]] || continue
  if readelf -p .comment "$b" 2>/dev/null | grep -q 'GCC: ('; then gccbuilt+=" ${b##*/}"; else pxxbuilt+=" ${b##*/}"; fi
done
[[ -n $gccbuilt ]] && echo "mkdeb: warning: linked by gcc, with glibc's static parts (LGPL-2.1+):$gccbuilt" >&2
{
  cat <<'EOF'
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: Rainyday
Source: https://github.com/yoctobyte/rainyday

Files: *
Copyright: 2026 the Rainyday authors
License: Expat
Comment: The kernel (/boot/rainyday-*.elf), fatfs, usbhid, rumpnic's own
 code, mount.vfat, the units and scripts. Rainyday was written with the
 Ginux kernel as a reference (Apache-2.0); see NOTICE and PROVENANCE.md in
 the source.
EOF
  # (DEP-5: of the paragraphs a file matches, the last one holds, so each
  #  names all of its files' licences)
  pxxown=${pxxbuilt/ rumpnic/}
  if [[ -n $pxxown ]]; then
    cat <<EOF

Files:$(printf ' usr/sbin/%s' $pxxown)
Copyright: 2026 the Rainyday authors; the pxx authors
License: Expat and Zlib
Comment: The run-time library the pxx compiler builds into each program it
 compiles (pxx's lib/rtl, lib/crtl, lib/pcl, lib/asmcore).
EOF
  fi
  if [[ -e $t/usr/sbin/rumpnic ]]; then
    rl="Expat and NetBSD-notices"
    [[ $pxxbuilt == *rumpnic* ]] && rl+=" and Zlib"
    [[ $gccbuilt == *rumpnic* ]] && rl+=" and LGPL-2.1+"
    cat <<EOF

Files: usr/sbin/rumpnic
Copyright: 2026 the Rainyday authors; The NetBSD Foundation, Inc., the
 Regents of the University of California, and the other holders named in
 NOTICE.netbsd$([[ $pxxbuilt == *rumpnic* ]] && echo "; the pxx authors")
License: $rl
Comment: NetBSD's drivers (wm, igc, re, rge, pcn), its network stack and
 the rump kernel, from NetBSD-current 6e3f6e42f352, unmodified but for the
 build edits tools/rump-build.sh makes. Every file's notice and licence:
 /usr/share/doc/rainyday-kernel/NOTICE.netbsd.

License: NetBSD-notices
 BSD-style licences (2-, 3- and 4-clause, ISC), each file's in full, with
 its copyright notice: /usr/share/doc/rainyday-kernel/NOTICE.netbsd.
EOF
  fi
  gccown=${gccbuilt/ rumpnic/}
  if [[ -n $gccown ]]; then
    cat <<EOF

Files:$(printf ' usr/sbin/%s' $gccown)
Copyright: 2026 the Rainyday authors; Free Software Foundation, Inc. and others
License: Expat and LGPL-2.1+
Comment: These programs were linked statically by gcc with the GNU C
 Library; its parts in them are under the LGPL, version 2.1 or later.
EOF
  fi
  [[ -n $gccbuilt ]] && printf '\nLicense: LGPL-2.1+\n The GNU Lesser General Public License, version 2.1 or later:\n /usr/share/common-licenses/LGPL-2.1.\n'

  echo
  echo 'License: Expat'
  sed -n '/^Permission/,$p' "$here/../LICENSE" | sed 's/^$/./; s/^/ /'
  cat <<'EOF'

License: Zlib
 This software is provided 'as-is', without any express or implied
 warranty. In no event will the authors be held liable for any damages
 arising from the use of this software.
 .
 Permission is granted to anyone to use this software for any purpose,
 including commercial applications, and to alter it and redistribute it
 freely, subject to the following restrictions:
 .
 1. The origin of this software must not be misrepresented; you must not
    claim that you wrote the original software. If you use this software
    in a product, an acknowledgment in the product documentation would be
    appreciated but is not required.
 2. Altered source versions must be plainly marked as such, and must not be
    misrepresented as being the original software.
 3. This notice may not be removed or altered from any source distribution.
EOF
} > "$doc/copyright"
chmod 644 "$doc/copyright"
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
div='dpkg-divert --package rainyday-kernel --rename --divert /usr/sbin/grub-install.distrib'
printf '#!/bin/sh\nset -e\ncase "$1" in install|upgrade) %s --add /usr/sbin/grub-install ;; esac\n' "$div" > "$t/DEBIAN/preinst"
chmod 755 "$t/DEBIAN/preinst"
for s in postinst postrm; do
  {
    echo '#!/bin/sh'
    echo 'set -e'
    [[ $s == postinst && -e $t/usr/lib/sysusers.d/rainyday.conf ]] &&
      echo 'if command -v systemd-sysusers >/dev/null 2>&1; then systemd-sysusers rainyday.conf || true; fi'
  } > "$t/DEBIAN/$s"
  printf 'if command -v update-grub >/dev/null 2>&1 && [ -e /boot/grub/grub.cfg ]; then update-grub || true; fi\n' >> "$t/DEBIAN/$s"
  [[ $s == postrm ]] && {
    printf 'case "$1" in remove|purge|abort-install|disappear) %s --remove /usr/sbin/grub-install ;; esac\n' "$div"
    printf '[ "$1" = purge ] && rm -rf /var/lib/rainyday-kernel\n'
    printf 'exit 0\n'
  } >> "$t/DEBIAN/$s"
  chmod 755 "$t/DEBIAN/$s"
done
mkdir -p "$out"
dpkg-deb --root-owner-group -Zxz --build "$t" "$out/rainyday-kernel_${ver}_amd64.deb" >/dev/null
echo "$out/rainyday-kernel_${ver}_amd64.deb"
