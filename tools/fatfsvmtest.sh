#!/usr/bin/env bash
# tools/fatfsvmtest.sh KERNEL.elf: drivers/fatfs (ticket 0181) under Rainyday
# in QEMU: a FAT32 disk made by the host's mkfs.fat is mounted, read, written
# (a tree of 300 files, a 40 MB file, renames, a file deleted while open, a
# program run from it), unmounted and mounted again; a FAT16 one read-only and
# with an owner; then the host looks at both: fsck.fat, and each file's sum.
#   FATFS=... (default drivers/build/fatfs)
#   BUSYBOX=... static, for the guest, with find -type and touch -d (default: the host's)
# Needs mkfs.fat, fsck.fat, mtools. Prints "fatfsvmtest: PASS" or what failed.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1") fatfs=$(realpath "${FATFS:-$here/../drivers/build/fatfs}")
[[ -x $fatfs ]] || { echo "fatfsvmtest: no $fatfs (make -C drivers)"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-fatfsvm.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "${work:?}"' EXIT
fail=0
bad() { echo "fatfsvmtest: $*"; fail=1; }
bb=${BUSYBOX:-$(command -v busybox)}
export MTOOLS_SKIP_CHECK=1
mkfs.fat -F 32 -n STICK -C "$work/a.img" $((200 << 10)) > /dev/null || exit 1
mkfs.fat -F 16 -C "$work/b.img" $((32 << 10)) > /dev/null || exit 1
head -c 700000 /dev/urandom > "$work/r"
mmd -i "$work/a.img" ::/EFI ::/EFI/BOOT
mcopy -i "$work/a.img" "$work/r" "::/EFI/BOOT/From the host.bin"
mcopy -i "$work/b.img" "$work/r" ::/R.BIN
cat > "$work/run.sh" <<'EOF'
#!/bin/ash
mount -t proc proc /proc 2>/dev/null; mkdir -p /sys /tmp; mount -t sysfs sys /sys 2>/dev/null; mount -t tmpfs tmpfs /tmp
mkdir -p /tmp/a /tmp/b; cd /root
o=$(fatfs -d /dev/vda /tmp/a 2>&1); echo "ft: mounted $? $o"   # (in $( ): -d lets go of the output)
grep ' /tmp/a ' /proc/mounts | sed 's/^/ft: mount /'
pid=$(pidof fatfs); echo "ft: confined $(awk '/^Uid/ {u=$2} /^Seccomp:/ {s=$2} END {print u, s}' /proc/$pid/status)"
echo "ft: hostfile $(md5sum < '/tmp/a/efi/boot/FROM THE HOST.BIN' | cut -c1-32)"
cd /tmp/a
mkdir -p 'Some directory/deeper' many
i=0; while [ $i -lt 300 ]; do echo "file $i" > "many/A file with a long name $i.txt"; i=$((i+1)); done
echo "ft: many $(ls many | wc -l) $(cat many/* | md5sum | cut -c1-32)"
dd if=/dev/urandom of=big.bin bs=128k count=320 2>/dev/null; echo "ft: big $(stat -c %s big.bin)"
cp /bin/busybox busybox; ./busybox echo "ft: run from it"; mv busybox prog
mv big.bin 'Some directory/deeper/Big One.bin'; mv many/'A file with a long name 7.txt' LUCKY.TXT; mv 'Some directory/deeper' moved
echo append >> LUCKY.TXT; cp prog second; mv -f second prog
exec 3<> gone; echo "still here" >&3; rm gone; ls gone 2>/dev/null; dd if=/dev/zero bs=64k count=20 2>/dev/null >&3; exec 3>&-
dirpostest /tmp/a | sed 's/^/ft: /'
rm many/*1.txt; rmdir many 2>/dev/null; echo "ft: rmdir of a full one $?"
ln -s x y 2>/dev/null; echo "ft: symlink $?"
touch -d '2024-02-29 12:34:56' LUCKY.TXT; echo "ft: time $(date -u -r LUCKY.TXT '+%Y-%m-%d %H:%M:%S')"
find . -type f | LC_ALL=C sort | tr '\n' '\0' | xargs -0 md5sum > /tmp/before
df -k . | tail -n 1 | awk '{print "ft: df", ($2 > 190000 && $4 < $2 - 40000) ? "right" : $0}'
sync; cd /; umount /tmp/a; echo "ft: umount $?"; sleep 1; echo "ft: gone $(pidof fatfs | wc -w)"
fatfs -d /dev/vda /tmp/a; cd /tmp/a; find . -type f | LC_ALL=C sort | tr '\n' '\0' | xargs -0 md5sum > /tmp/after
cmp /tmp/before /tmp/after && echo "ft: same after a remount, $(wc -l < /tmp/after) files"
cd /; umount /tmp/a
fatfs -d -o ro,uid=5,umask=077 /dev/vdb /tmp/b; echo "ft: ro $(stat -c '%u %a' /tmp/b/R.BIN) $(md5sum < /tmp/b/r.bin | cut -c1-32) $(touch /tmp/b/x 2>&1 | grep -c Read-only)"
umount /tmp/b
fatfs -d /dev/null /tmp/b 2>&1 | sed 's/^/ft: nofat /'
sed 's/^/ft: sum /' /tmp/after | grep -v many
echo "ft: done"
EOF
${CC:-gcc} -O2 -static -o "$work/dirpostest" "$here/../user/dirpostest.c" || exit 1    # (a listing whose files go meanwhile)
"$here/mkroot-busybox.sh" "$work/u.cpio" "$bb" "$work/run.sh" "bin/fatfs=$fatfs" "bin/dirpostest=$work/dirpostest" > /dev/null || exit 1
timeout "${TIMEOUT:-200}" nice qemu-system-x86_64 ${QEMU_CPU:--enable-kvm -cpu host} -smp 2 -m 1G \
  -serial file:"$work/console" -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  -drive "file=$work/a.img,format=raw,if=virtio" -drive "file=$work/b.img,format=raw,if=virtio" \
  -kernel "$kernel" -initrd "$work/u.cpio" -append "kmalloc.poison=1" < /dev/null > /dev/null 2>&1
tr -d '\r' < "$work/console" > "$work/c"
grep -a '^ft: \|fatfs:\|panic' "$work/c" | grep -v '^ft: sum'
need() { grep -aqE "$1" "$work/c" || bad "missing: $1"; }
sum=$(md5sum < "$work/r" | cut -c1-32)
need '^ft: mounted 0 $'
need '^ft: mount /dev/vda /tmp/a fuse(.fatfs)? rw,nosuid,nodev'
need '^ft: confined 65534 2'
need "^ft: hostfile $sum"
need "^ft: many 300 $(i=0; while ((i < 300)); do echo "A file with a long name $i.txt"; i=$((i + 1)); done | LC_ALL=C sort | sed 's/.*name \(.*\)\.txt/file \1/' | md5sum | cut -c1-32)"
need '^ft: big 41943040'
need '^ft: run from it'
need '^ft: dirpostest: ok'
need '^ft: rmdir of a full one 1'
need '^ft: symlink 1'
need '^ft: time 2024-02-29 12:34:56'
need '^ft: df right'
need '^ft: umount 0'
need '^ft: gone 0'
need '^ft: same after a remount, 27[0-9] files'
need "^ft: ro 5 700 $sum 1"
need '^ft: nofat fatfs: no '
need '^ft: done'
for i in a b; do fsck.fat -n "$work/$i.img" > "$work/f" || { bad "fsck.fat $i:"; head -5 "$work/f"; }; done
n=0
while read -r s f; do
  [[ $(mcopy -i "$work/a.img" "::${f#.}" - | md5sum | cut -c1-32) == "$s" ]] || bad "the host reads $f differently"
  n=$((n + 1))
done < <(sed -n 's/^ft: sum //p' "$work/c")
echo "fatfsvmtest: $n files read by the host"
[[ $n -ge 4 ]] || bad "too few files"
[[ $fail == 0 ]] && echo "fatfsvmtest: PASS" || echo "fatfsvmtest: FAIL"
exit $fail
