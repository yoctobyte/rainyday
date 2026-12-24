#!/usr/bin/env bash
# What the tests of a port need, into $RAINYDAY_ARCHES/ARCH (default
# /scratch/rainyday/ARCH): root/ (Alpine's minirootfs), busybox (its static
# one), sysroot/ (glibc, Linux's headers and libgcc: Debian's or Ubuntu's cross
# packages; riscv64's from Debian stable whatever the host is, as Ubuntu's need
# an RVA23 CPU, with vectors). mips (big-endian, 32 bits), which Alpine and
# Ubuntu do not have: root/ is OpenWrt's for QEMU's malta, with its busybox (its
# commands' names in "applets"), sysroot/ from Debian stable. riscv32, which no
# distribution has: glibc from Bootlin's toolchain, Linux's headers from Debian
# stable, busybox built here from its source, and root/ made of these (its
# busybox a dynamic program).
#   tools/arch-fetch.sh aarch64|riscv64|...    (Alpine's name for it: uname -m's but for armv7; armv6: its armhf; i686: its x86)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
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
if [[ $arch == riscv32 ]]; then
  site=https://toolchains.bootlin.com/downloads/releases/toolchains/riscv32-ilp32d/tarballs
  f=riscv32-ilp32d--glibc--stable-2026.08-1.tar.xz
  get "$f" "$site/$f"; get "$f.sha256" "$site/${f%.tar.xz}.sha256"; sha256sum -c "$f.sha256"
  mkdir tc; tar -C tc --no-same-owner --strip-components=1 -xJf "$f" --wildcards '*/riscv32-buildroot-linux-gnu/sysroot' '*/lib/gcc'
  b=busybox-1.37.0.tar.bz2
  get "$b" "https://busybox.net/downloads/$b"; get "$b.sha256" "https://busybox.net/downloads/$b.sha256"; sha256sum -c "$b.sha256"
  tar --no-same-owner -xjf "$b"
elif [[ $arch == mips ]]; then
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
from_debian() {                 # packages of Debian stable, by its index and its sums
  local debian=https://deb.debian.org/debian path sum f
  get Packages.xz "$debian/dists/stable/main/binary-amd64/Packages.xz"
  xz -dc Packages.xz | awk -v want="$*" '
    BEGIN { n = split(want, w, " "); for (i = 1; i <= n; i++) need[w[i]] = 1 }
    /^Package: / { p = $2 } /^Filename: / { f = $2 } /^SHA256: / { if (p in need) { print f, $2; delete need[p] } }' > debs
  [[ $(wc -l < debs) == $# ]] || { echo "arch-fetch: Debian's index lacks a package" >&2; exit 1; }
  while read -r path sum; do
    f=$(basename "$path"); get "$f" "$debian/$path"
    echo "$sum  $f" | sha256sum -c
  done < debs
}
if [[ $arch == riscv32 ]]; then
  from_debian linux-libc-dev-riscv64-cross      # (its headers are for both widths)
elif [[ $arch == riscv64 || $arch == mips ]]; then
  from_debian "libc6-dev-$deb-cross" "linux-libc-dev-$deb-cross" "libgcc-14-dev-$deb-cross"
else
  apt-get download "libc6-dev-$deb-cross" "linux-libc-dev-$deb-cross" "libgcc-15-dev-$deb-cross" >/dev/null
fi
if [[ $arch == loongarch64 ]]; then             # (its UEFI firmware: archtest.sh)
  from_debian qemu-efi-loongarch64
  mkdir efi && dpkg-deb -x qemu-efi-loongarch64_*.deb efi && cp efi/usr/share/qemu-efi-loongarch64/QEMU_EFI.fd "$d/"
fi
for p in ./*-cross_*.deb; do dpkg-deb -x "$p" sysroot; done
if [[ $arch == riscv32 ]]; then          # the sysroot as Debian's cross packages lay it out, then busybox with it
  s=tc/riscv32-buildroot-linux-gnu/sysroot u=sysroot/usr
  mv "$u/riscv64-linux-gnu" linux-headers; mkdir -p "$u/riscv32-linux-gnu/lib" "$u/lib/gcc-cross/riscv32-linux-gnu"
  cp -r $s/usr/include "$u/riscv32-linux-gnu/include"
  cp -r linux-headers/include/* "$u/riscv32-linux-gnu/include/"
  cp $s/usr/lib/*.[ao] $s/usr/lib/lib{c,m,resolv}.so $s/lib/lib{c,m,resolv}.so.6 $s/lib/libresolv.so.2 $s/lib/ld-linux-riscv32-ilp32d.so.1 "$u/riscv32-linux-gnu/lib/" 2>/dev/null || true
  echo 'GROUP ( libc.so.6 libc_nonshared.a AS_NEEDED ( ld-linux-riscv32-ilp32d.so.1 ) )' > "$u/riscv32-linux-gnu/lib/libc.so"
  cp -r tc/lib/gcc/riscv32-buildroot-linux-gnu/* "$u/lib/gcc-cross/riscv32-linux-gnu/"
  mkdir -p new/riscv32; mv sysroot new/riscv32/sysroot
  ld=/lib/ld-linux-riscv32-ilp32d.so.1
  # (BB_GLOBAL_CONST: else clang takes its pointer to globals for a constant 0, and awk crashes)
  bb() { make -s -C busybox-1.37.0 -j"${JOBS:-4}" CC="env RAINYDAY_ARCHES=$PWD/new ARCH=riscv32 DYNAMIC=$1 $here/arch-cc.sh" HOSTCC=gcc \
    LD="ld.lld -m elf32lriscv" AR="$(command -v llvm-ar llvm-ar-21 | head -1)" NM="$(command -v llvm-nm llvm-nm-21 | head -1)" SKIP_STRIP=y ARCH=riscv EXTRA_CFLAGS="-O2 -DBB_GLOBAL_CONST=" "${@:2}"; }
  bb "" defconfig >/dev/null
  sed -i -e 's/^# CONFIG_STATIC is not set/CONFIG_STATIC=y/' -e 's/^CONFIG_\(TC\|SHA1_HWACCEL\|SHA256_HWACCEL\)=y/# CONFIG_\1 is not set/' busybox-1.37.0/.config
  { yes '' || true; } | bb "" oldconfig >/dev/null
  bb "" busybox >/dev/null 2>&1; mkdir -p bb/bin; cp busybox-1.37.0/busybox_unstripped bb/bin/busybox.static
  sed -i 's/^CONFIG_STATIC=y/# CONFIG_STATIC is not set/' busybox-1.37.0/.config
  bb $ld busybox >/dev/null 2>&1
  mkdir -p root/bin root/sbin root/usr/bin root/usr/sbin root/lib root/etc root/dev root/proc root/sys root/tmp root/root
  cp busybox-1.37.0/busybox_unstripped root/bin/busybox
  cp new/riscv32/sysroot/usr/riscv32-linux-gnu/lib/{ld-linux-riscv32-ilp32d.so.1,libc.so.6,libm.so.6,libresolv.so.2} root/lib/
  for x in $(qemu-riscv32 bb/bin/busybox.static --list); do [[ $x == busybox ]] || ln -s busybox "root/bin/$x"; done
  ln -s lib root/lib32                  # (where its glibc looks)
  echo 'ID=busybox' > root/etc/os-release; echo 'root:x:0:0:root:/root:/bin/sh' > root/etc/passwd
  mv new/riscv32/sysroot sysroot
fi
for x in root sysroot; do rm -rf -- "${d:?}/$x"; mv "$x" "$d/$x"; done
if [[ $arch == mips ]]; then cp applets "$d/applets"; else cp bb/bin/busybox.static "$d/busybox"; fi
rm -rf -- "$dl"
echo "arch-fetch: $d is ready"
