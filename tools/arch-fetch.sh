#!/usr/bin/env bash
# What the tests of a port need, into $RAINYDAY_ARCHES/ARCH (default
# /scratch/rainyday/ARCH): root/ (Alpine's minirootfs), busybox (its static
# one), sysroot/ (glibc, Linux's headers and libgcc: Debian's or Ubuntu's cross
# packages; riscv64's from Debian stable whatever the host is, as Ubuntu's need
# an RVA23 CPU, with vectors). mips (big-endian, 32 bits), which Alpine and
# Ubuntu do not have: root/ is OpenWrt's for QEMU's malta, with its busybox (its
# commands' names in "applets"), sysroot/ from Debian stable.
#   tools/arch-fetch.sh aarch64|riscv64|...    (Alpine's name for it: uname -m's but for armv7; armv6: its armhf; i686: its x86)
set -euo pipefail
arch=${1:?usage: arch-fetch.sh ARCH}
case $arch in
  aarch64) deb=arm64 ;; ppc64le) deb=ppc64el ;; loongarch64) deb=loong64 ;; armv7) deb=armhf ;; armv6) deb=armel ;; i686) deb=i386 ;; *) deb=$arch ;;
esac
d=${RAINYDAY_ARCHES:-/scratch/rainyday}/$arch
[[ $arch == armv6 ]] && arch=armhf             # (Alpine's name; Debian's armhf is ARMv7, its armel has no VFP registers in calls)
[[ $arch == i686 ]] && arch=x86
site=https://dl-cdn.alpinelinux.org/alpine/latest-stable
mkdir -p "$d"; dl=$(mktemp -d "$d/dl.XXXXXX"); cd "$dl"
get() { curl -fsS --max-time 300 -o "$1" "$2"; }
mkdir root bb sysroot
if [[ $arch == mips ]]; then
  site=https://downloads.openwrt.org/releases
  get versions.json "https://downloads.openwrt.org/.versions.json"
  v=$(grep -o '"stable_version": *"[0-9.]*"' versions.json | cut -d'"' -f4)
  f=openwrt-$v-malta-be-rootfs.cpio.gz
  get "$f" "$site/$v/targets/malta/be/$f"
  get sums "$site/$v/targets/malta/be/sha256sums"
  grep -F "*$f" sums | sha256sum -c
  gzip -dc "$f" | (cd root && cpio -idm --quiet --no-absolute-filenames --no-preserve-owner -f 'dev/*')
  find root -type l -lname '*busybox' -printf '%f\n' | sort -u > applets
else
get rel.yaml "$site/releases/$arch/latest-releases.yaml"
f=$(grep -o "alpine-minirootfs-[0-9.]*-$arch.tar.gz" rel.yaml | head -1)
get "$f" "$site/releases/$arch/$f"
get "$f.sha256" "$site/releases/$arch/$f.sha256"
sha256sum -c "$f.sha256"
get APKINDEX.tar.gz "$site/main/$arch/APKINDEX.tar.gz"
tar -xzOf APKINDEX.tar.gz APKINDEX > index 2>/dev/null
v=$(awk '/^P:/{n=substr($0,3)} /^V:/{if(n=="busybox-static"){print substr($0,3); exit}}' index)
get bb.apk "$site/main/$arch/busybox-static-$v.apk"
if [[ $arch == armhf ]]; then            # (a Raspberry Pi's device trees: QEMU has none of its own)
  v=$(awk '/^P:/{n=substr($0,3)} /^V:/{if(n=="linux-rpi"){print substr($0,3); exit}}' index)
  get rpi.apk "$site/main/$arch/linux-rpi-$v.apk"
  mkdir rpi && tar -C rpi -xzf rpi.apk --wildcards '*bcm2708-rpi-*.dtb' 2>/dev/null || true
  mkdir -p "$d/dtb" && find rpi -name '*.dtb' -exec cp {} "$d/dtb/" \;
fi
tar -C root --no-same-owner -xzf "$f"
tar -C bb -xzf bb.apk 2>/dev/null
fi
if [[ $arch == riscv64 || $arch == mips ]]; then
  debian=https://deb.debian.org/debian
  get Packages.xz "$debian/dists/stable/main/binary-amd64/Packages.xz"
  xz -dc Packages.xz | awk -v want="libc6-dev-$deb-cross linux-libc-dev-$deb-cross libgcc-14-dev-$deb-cross" '
    BEGIN { n = split(want, w, " "); for (i = 1; i <= n; i++) need[w[i]] = 1 }
    /^Package: / { p = $2 } /^Filename: / { f = $2 } /^SHA256: / { if (p in need) { print f, $2; delete need[p] } }' > debs
  [[ $(wc -l < debs) == 3 ]] || { echo "arch-fetch: Debian's index lacks a package" >&2; exit 1; }
  while read -r path sum; do
    f=$(basename "$path"); get "$f" "$debian/$path"
    echo "$sum  $f" | sha256sum -c
  done < debs
else
  apt-get download "libc6-dev-$deb-cross" "linux-libc-dev-$deb-cross" "libgcc-15-dev-$deb-cross" >/dev/null
fi
for p in ./*-cross_*.deb; do dpkg-deb -x "$p" sysroot; done
for x in root sysroot; do rm -rf -- "${d:?}/$x"; mv "$x" "$d/$x"; done
if [[ $arch == mips ]]; then cp applets "$d/applets"; else cp bb/bin/busybox.static "$d/busybox"; fi
rm -rf -- "$dl"
echo "arch-fetch: $d is ready"
