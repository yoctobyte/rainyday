#!/usr/bin/env bash
# mklive.sh KERNEL USERLAND OUT.iso
# The live image: GRUB (BIOS and UEFI) loads the kernel and, as its
# initramfs, the whole system: USERLAND (a directory: an Alpine root with
# what the installer needs, e2fsprogs sfdisk grub grub-bios grub-efi
# mtools, as Alpine on Gibux installs them: see docs/live.md), set up to
# start as a live system (root logged in on the console, the network by
# DHCP), with the kernel in /boot and the installer, gibux-install.
# USB keyboards, mice and disks: the kernel keeps every xHCI, EHCI,
# OHCI and UHCI controller for the gate, and init runs drivers/build/usbhid
# (USBHID=... another), when it was built, eight times (each takes the
# first controller nobody holds), as its own user drv-usb under seccomp;
# without it they are left alone.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 userland=$2 out=$3
[[ -f $kernel && -d $userland && -n $out ]] || { echo "usage: mklive.sh KERNEL USERLAND OUT.iso" >&2; exit 2; }
work=$(mktemp -d "${TMPDIR:-/tmp}/gibux-live.XXXXXX")
[[ ${KEEP:-} == 1 ]] || trap 'rm -rf -- "$work"' EXIT
t=$work/root
cp -a "$userland" "$t"
rm -rf "$t/lost+found"
mkdir -p "$t/boot" "$t/proc" "$t/sys" "$t/dev" "$t/run" "$t/tmp" "$t/mnt"
chmod 1777 "$t/tmp"
cp "$kernel" "$t/boot/gibux.elf"
install -m 755 "$here/live/gibux-install" "$t/usr/sbin/gibux-install"
install -m 755 "$here/live/gibux-hwreport" "$t/usr/sbin/gibux-hwreport"
usbhid=${USBHID:-$here/../drivers/build/usbhid}
gate=
if [[ -x $usbhid ]]; then
  install -m 755 "$usbhid" "$t/usr/sbin/usbhid"
  # its own user, which it becomes once it holds the controller
  grep -q '^drv-usb:' "$t/etc/passwd" || {
    echo 'drv-usb:x:150:150:USB input driver:/var/empty:/sbin/nologin' >> "$t/etc/passwd"
    echo 'drv-usb:x:150:' >> "$t/etc/group"
    echo 'drv-usb:!::0:::::' >> "$t/etc/shadow"
  }
  gate="vfio-pci.ids=ffffffff:ffffffff:ffffffff:ffffffff:0c0330:ffffff,ffffffff:ffffffff:ffffffff:ffffffff:0c0320:ffffff,ffffffff:ffffffff:ffffffff:ffffffff:0c0310:ffffff,ffffffff:ffffffff:ffffffff:ffffffff:0c0300:ffffff"
fi
ln -sf /sbin/init "$t/init"
cat > "$t/etc/inittab" <<'EOF'
::sysinit:/etc/rc.live
tty1::respawn:/bin/login -f root
::respawn:/usr/sbin/usbhid -w -u drv-usb
::respawn:/usr/sbin/usbhid -w -u drv-usb
::respawn:/usr/sbin/usbhid -w -u drv-usb
::respawn:/usr/sbin/usbhid -w -u drv-usb
::respawn:/usr/sbin/usbhid -w -u drv-usb
::respawn:/usr/sbin/usbhid -w -u drv-usb
::respawn:/usr/sbin/usbhid -w -u drv-usb
::respawn:/usr/sbin/usbhid -w -u drv-usb
::ctrlaltdel:/sbin/reboot
::shutdown:/bin/umount -a -r
EOF
cat > "$t/etc/rc.live" <<'EOF'
#!/bin/sh
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mkdir -p /dev/pts
mount -t devpts devpts /dev/pts 2>/dev/null
mount -t tmpfs tmpfs /run
mount -t tmpfs tmpfs /tmp
hostname -F /etc/hostname
ifup -a 2>&1 | grep -v "^udhcpc: \(started\|broadcasting\)"
EOF
chmod 755 "$t/etc/rc.live"
mkdir -p "$t/etc/network"
cat > "$t/etc/network/interfaces" <<'EOF'
auto lo
iface lo inet loopback

auto eth0
iface eth0 inet dhcp
EOF
echo gibux-live > "$t/etc/hostname"
cat > "$t/etc/motd" <<'EOF'

Gibux live. Everything here is in memory.
To install it on a disk: gibux-install (it asks before it changes anything).
What this machine has and what Gibux drives of it: gibux-hwreport [FILE].
Alpine's packages: apk add ... (needs the network).
Where the sources are: /usr/share/gibux/SOURCES.

EOF
sed -i 's/^root:[^:]*:/root::/' "$t/etc/shadow"
grep -qx console "$t/etc/securetty" 2> /dev/null || echo console >> "$t/etc/securetty"
# the sources: Gibux's own, and where each Alpine package's is (its
# aports commit, from apk's database), with the licences
mkdir -p "$t/usr/src" "$t/usr/share/gibux"
git -C "$here/.." archive --format=tar.gz -o "$t/usr/src/gibux.tar.gz" HEAD
{
  echo "The sources of what is on this image."
  echo
  echo "Gibux: /usr/src/gibux.tar.gz (commit $(git -C "$here/.." rev-parse --short HEAD); Apache-2.0)."
  echo
  echo "Alpine Linux packages: built from https://gitlab.alpinelinux.org/alpine/aports"
  echo "at the commit given for each (package, version, origin, licence, commit);"
  echo "their source archives are named in each origin's APKBUILD there."
  echo
  awk -F: '/^P:/{p=$2} /^V:/{v=$2} /^o:/{o=$2} /^L:/{l=$2} /^c:/{c=$2} /^$/{ if (p) printf "%s %s %s %s %s\n", p, v, o, l, c; p="" } END { if (p) printf "%s %s %s %s %s\n", p, v, o, l, c }' \
    "$t/lib/apk/db/installed" | sort
} > "$t/usr/share/gibux/SOURCES"
[[ -n $gate ]] || sed -i '/usbhid/d' "$t/etc/inittab"    # (before the cpio: it is the image)
python3 "$here/mkcpio.py" "$work/live.cpio" "=$t/" > /dev/null
"$here/mkiso.sh" "$kernel" "$work/live.cpio" "$out" "$gate" > /dev/null
ls -la "$out"
