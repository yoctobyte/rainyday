#!/usr/bin/env bash
# tools/rumpfstest.sh KERNEL.elf: removable media's filesystems through
# drivers/rumpfs (NetBSD's cd9660 and msdosfs in a rump kernel, over FUSE;
# ticket 0126), in QEMU. Made here: an ISO 9660 image with Rock Ridge and
# Joliet, one with Joliet alone, and a FAT32 disk (a virtio disk, /dev/vda),
# each holding the same tree (long, spaced and Unicode names, a 3 MiB file,
# a subdirectory; a symlink on the Rock Ridge one). In the guest each is
# mounted (by type and by "auto"), listed, and every file's md5 compared
# with the host's; FAT is then written (a file, a directory, a rename, a
# delete, a truncate, a 2 MiB copy), unmounted, mounted again and read back.
# After QEMU, the FAT disk is checked here (fsck.fat -n) and the files
# written in the guest are taken out (mtools) and compared. Also: rumpfs
# confined (its user 65534; /proc/PID/status). UDF: the guest makes a UDF
# image of the Joliet tree with Alpine's genisoimage -udf (cdrkit, run in
# the guest only; fetched once into $RAINYDAY_PAYLOAD/alpine-udf), mounted
# as udf and compared too. Needs xorriso, mkfs.fat,
# mtools, fsck.fat, curl (once); drivers/build/rumpfs (make -C drivers RUMP=... rumpfs).
# Prints "rumpfstest: PASS" or what failed.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1")
rumpfs=${RUMPFS:-$here/../drivers/build/rumpfs}
[[ -x $rumpfs ]] || { echo "rumpfstest: no $rumpfs (make -C drivers RUMP=... rumpfs)"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-rumpfs.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || { chmod -R u+rwX "$work"; rm -rf -- "${work:?}"; }' EXIT
t=$work/tree
mkdir -p "$t/sub/deeper"
echo "from the host" > "$t/hello.txt"
echo inner > "$t/sub/inner.txt"
echo deep > "$t/sub/deeper/deep.txt"
echo spaced > "$t/A long name with spaces.txt"
echo unicode > "$t/päivää ünïcode €.txt"
head -c 3000000 /dev/urandom > "$t/big.bin"
(cd "$t" && find . -type f | LC_ALL=C sort | while read -r f; do printf '%s %s\n' "$(md5sum < "$f" | cut -d' ' -f1)" "$f"; done) > "$work/sums"
cp -a "$t" "$work/rrtree" && ln -s hello.txt "$work/rrtree/link"
xorriso -as mkisofs -quiet -R -J -V RDRR -o "$work/rr.iso" "$work/rrtree" 2>/dev/null || { echo "rumpfstest: xorriso failed"; exit 1; }
xorriso -as mkisofs -quiet -J -V RDJ -o "$work/j.iso" "$t" 2>/dev/null || { echo "rumpfstest: xorriso failed"; exit 1; }
truncate -s 64M "$work/fat.img"
mkfs.fat -F 32 -n RDFAT "$work/fat.img" > /dev/null || { echo "rumpfstest: mkfs.fat failed"; exit 1; }
MTOOLS_SKIP_CHECK=1 mcopy -s -i "$work/fat.img" "$t"/* ::/ || { echo "rumpfstest: mcopy failed"; exit 1; }
head -c 2097152 /dev/urandom > "$work/two.bin"
# Alpine's genisoimage and what it links (musl, zlib, libbz2), for the guest
pay=${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/alpine-udf
mirror=https://dl-cdn.alpinelinux.org/alpine/v3.24
mkdir -p "$pay" "$work/alp"
for p in main/musl-1.2.6-r3 main/zlib-1.4-r0 main/libbz2-1.0.8-r6 community/cdrkit-1.1.11-r6; do
  f=$pay/${p#*/}.apk
  [[ -s $f ]] || curl -sfL -o "$f" "$mirror/${p%%/*}/x86_64/${p#*/}.apk" || { echo "rumpfstest: cannot fetch ${p#*/}"; exit 1; }
  tar -xzf "$f" -C "$work/alp" 2>/dev/null
done
a=$work/alp

cat > "$work/run.sh" <<'EOF'
#!/bin/ash
mount -t tmpfs tmpfs /tmp; mkdir -p /mnt/i /mnt/f /mnt/a
cd /root
sums() { (cd "$1" && find . | LC_ALL=C sort | while read -r f; do [ -f "$f" ] && [ ! -L "$f" ] && echo "$(md5sum < "$f" | cut -d' ' -f1) $f"; done); }
rumpfs iso9660 /root/rr.iso /mnt/i & sleep 2
echo "rf: rr ls $(ls /mnt/i | tr '\n' '|')"
echo "rf: rr names $(ls /mnt/i | grep -c '^A long name with spaces.txt$') $(cat '/mnt/i/päivää ünïcode €.txt' | grep -c unicode)"
sums /mnt/i > /tmp/rr.sums; cmp -s /tmp/rr.sums /root/sums && echo "rf: rr sums same" || { echo "rf: rr sums differ"; diff /root/sums /tmp/rr.sums | head -5; }
echo "rf: rr link $(readlink /mnt/i/link) $(cat /mnt/i/link)"
echo "rf: rr mode $(stat -c '%A %s' /mnt/i/hello.txt)"
echo "rf: rr write $(touch /mnt/i/new 2>&1 | grep -c 'Read-only')"
grep -E ' /mnt/i ' /proc/mounts | sed 's/^/rf: rr mount /'
pid=$(pidof rumpfs); echo "rf: rr uid $(grep '^Uid' /proc/$pid/status | awk '{print $2}') seccomp $(grep '^Seccomp:' /proc/$pid/status | awk '{print $2}')"
df /mnt/i | tail -1 | sed 's/^/rf: rr df /'
umount /mnt/i; sleep 1; echo "rf: rr gone $(pidof rumpfs | wc -w)"
rumpfs auto /root/j.iso /mnt/a & sleep 2
sums /mnt/a > /tmp/j.sums; cmp -s /tmp/j.sums /root/sums && echo "rf: joliet sums same" || { echo "rf: joliet sums differ"; diff /root/sums /tmp/j.sums | head -5; }
genisoimage -quiet -udf -V RDUDF -o /tmp/u.iso /mnt/a 2>/tmp/gi.err; echo "rf: genisoimage $? $(head -c 200 /tmp/gi.err)"
umount /mnt/a; sleep 1
rumpfs udf /tmp/u.iso /mnt/a & sleep 2
grep -E ' /mnt/a ' /proc/mounts | sed 's/^/rf: udf mount /'
sums /mnt/a > /tmp/u.sums; cmp -s /tmp/u.sums /root/sums && echo "rf: udf sums same" || { echo "rf: udf sums differ"; diff /root/sums /tmp/u.sums | head -5; }
umount /mnt/a; sleep 1
TZ=CET-1 rumpfs vfat /dev/vda /mnt/f & sleep 2
sums /mnt/f > /tmp/f.sums; cmp -s /tmp/f.sums /root/sums && echo "rf: fat sums same" || { echo "rf: fat sums differ"; diff /root/sums /tmp/f.sums | head -5; }
echo "written in the guest" > /mnt/f/guest.txt
echo "rf: fat utc hour $(date -u +%H)"
mkdir /mnt/f/gdir && echo x > /mnt/f/gdir/x.txt
mv /mnt/f/sub/inner.txt /mnt/f/gdir/moved.txt
rm /mnt/f/hello.txt
cp /root/two.bin /mnt/f/two.bin
cp /root/two.bin /mnt/f/cut.bin && truncate -s 1000 /mnt/f/cut.bin 2>/dev/null || dd if=/root/two.bin of=/mnt/f/cut.bin bs=1000 count=1 2>/dev/null
echo "rf: fat df $(df /mnt/f | tail -1 | awk '{print $2, $3}')"
sync; umount /mnt/f; sleep 1; echo "rf: fat gone $(pidof rumpfs | wc -w)"
rumpfs auto /dev/vda /mnt/f & sleep 2
echo "rf: fat again $(cat /mnt/f/guest.txt) $(cat /mnt/f/gdir/moved.txt) $(ls /mnt/f/hello.txt 2>&1 | grep -c 'No such') $(stat -c %s /mnt/f/cut.bin) $(md5sum < /mnt/f/two.bin | cut -d' ' -f1) $(md5sum < /root/two.bin | cut -d' ' -f1)"
umount /mnt/f; sleep 1
echo "rf: done"
EOF
"$here/mkroot-busybox.sh" "$work/u.cpio" "${BUSYBOX:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox-pxx53fd}" "$work/run.sh" \
  "bin/rumpfs=$rumpfs" "root/rr.iso=$work/rr.iso" "root/j.iso=$work/j.iso" "root/sums=$work/sums" "root/two.bin=$work/two.bin" \
  "bin/genisoimage=$a/usr/bin/genisoimage" "lib/ld-musl-x86_64.so.1=$a/lib/ld-musl-x86_64.so.1" \
  "lib/libc.musl-x86_64.so.1=$a/lib/ld-musl-x86_64.so.1" "usr/lib/libz.so.1=$(realpath "$a/usr/lib/libz.so.1")" \
  "usr/lib/libbz2.so.1=$(realpath "$a/usr/lib/libbz2.so.1")" >/dev/null || exit 1
timeout "${TIMEOUT:-300}" nice qemu-system-x86_64 ${QEMU_CPU:--enable-kvm -cpu host} -smp 2 -m 1G \
  -serial file:"$work/console" -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  -drive file="$work/fat.img",format=raw,if=virtio \
  -kernel "$kernel" -initrd "$work/u.cpio" -append "kmalloc.poison=1" </dev/null >/dev/null 2>&1
grep -a '^rf: \|rumpfs:\|panic\|^[-+][0-9a-f]' "$work/console"
fail=0
need() { grep -aqE "$1" "$work/console" || { echo "rumpfstest: missing: $1"; fail=1; }; }
need '^rf: rr names 1 1'
need '^rf: rr sums same'
need '^rf: rr link hello.txt from the host'
need '^rf: rr write 1'
need '^rf: rr uid 65534 seccomp 2'
need '^rf: rr gone 0'
need '^rf: joliet sums same'
need '^rf: genisoimage 0'
need '^rf: udf mount /tmp/u.iso /mnt/a fuseblk'
need '^rf: udf sums same'
need '^rf: fat sums same'
need '^rf: fat gone 0'
sum2=$(md5sum < "$work/two.bin" | cut -d' ' -f1)
need "^rf: fat again written in the guest inner 1 1000 $sum2 $sum2"
need '^rf: done'
if fsck.fat -n "$work/fat.img" > "$work/fsck" 2>&1; then echo "rumpfstest: fsck.fat clean"; else echo "rumpfstest: fsck.fat:"; head "$work/fsck"; fail=1; fi
export MTOOLS_SKIP_CHECK=1
[[ $(mtype -i "$work/fat.img" ::/guest.txt) == "written in the guest" ]] || { echo "rumpfstest: guest.txt not as written"; fail=1; }
mcopy -n -i "$work/fat.img" ::/two.bin "$work/two.out" && cmp -s "$work/two.bin" "$work/two.out" || { echo "rumpfstest: two.bin differs on the host"; fail=1; }
mdir -i "$work/fat.img" ::/hello.txt > /dev/null 2>&1 && { echo "rumpfstest: hello.txt not deleted"; fail=1; }
# FAT keeps local time: written under TZ=CET-1, guest.txt's stored hour is UTC's + 1
uh=$(grep -a '^rf: fat utc hour' "$work/console" | tr -d '\r' | awk '{print $5}')
sh=$(mdir -i "$work/fat.img" ::/guest.txt 2>/dev/null | awk 'tolower($0) ~ /^guest/ {for (i = 1; i <= NF; i++) if ($i ~ /^[0-9]+:[0-9]+$/) {split($i, t, ":"); print t[1]}}')
if [[ -n $uh && -n $sh ]] && (( (10#$uh + 1) % 24 == 10#$sh )); then echo "rumpfstest: FAT time local (UTC $uh h, stored $sh h)"
else echo "rumpfstest: FAT time not local: UTC ${uh:-?} h, stored ${sh:-?} h"; fail=1; fi
[[ $fail == 0 ]] && echo "rumpfstest: PASS" || echo "rumpfstest: FAIL"
[[ $fail == 0 ]]
