#!/usr/bin/env bash
# What the aarch64 tests need, from Alpine, into $RAINYDAY_AARCH64 (default
# /scratch/rainyday/aarch64): root/ (its minirootfs), busybox (its static
# one), sysroot/ (glibc, Linux's headers, libgcc).
set -euo pipefail
d=${RAINYDAY_AARCH64:-/scratch/rainyday/aarch64}
site=https://dl-cdn.alpinelinux.org/alpine/latest-stable
mkdir -p "$d/dl"; cd "$d/dl"
get() { curl -fsS --max-time 300 -o "$1" "$2"; }
get rel.yaml "$site/releases/aarch64/latest-releases.yaml"
f=$(grep -o 'alpine-minirootfs-[0-9.]*-aarch64.tar.gz' rel.yaml | head -1)
get "$f" "$site/releases/aarch64/$f"
get "$f.sha256" "$site/releases/aarch64/$f.sha256"
sha256sum -c "$f.sha256"
get APKINDEX.tar.gz "$site/main/aarch64/APKINDEX.tar.gz"
tar -xzOf APKINDEX.tar.gz APKINDEX > index 2>/dev/null
apk() {                         # apk PACKAGE DIR: unpacked there
  local v
  v=$(awk -v p="$1" '/^P:/{n=substr($0,3)} /^V:/{if(n==p){print substr($0,3); exit}}' index)
  get "$1.apk" "$site/main/aarch64/$1-$v.apk"
  mkdir -p "$2"; tar -C "$2" -xzf "$1.apk" 2>/dev/null
}
rm -rf -- "$d/root" "$d/sysroot" "$d/dl/bb"
mkdir -p "$d/root"; tar -C "$d/root" --no-same-owner -xzf "$f"
# the tests' C library: Debian's cross packages (glibc, as the PC's tests have)
apt-get download libc6-dev-arm64-cross linux-libc-dev-arm64-cross libgcc-15-dev-arm64-cross >/dev/null
for f in ./*-arm64-cross_*.deb; do dpkg-deb -x "$f" "$d/sysroot"; done
apk busybox-static bb
cp bb/bin/busybox.static "$d/busybox"
echo "arm64-fetch: $d is ready"
