#!/usr/bin/env bash
# tools/livemounttest.sh KERNEL.elf USERLAND: the live userland's mount(8) by the type blkid finds (ticket 0126
# step 3). USERLAND is docs/live.md's (Alpine's util-linux mount and blkid, ntfs-3g, fuse-exfat), with mklive's
# rumpfs and mount.vfat etc. added as mklive adds them. NTFS, exFAT and FAT32 images made here are virtio disks;
# in the guest a plain `mount /dev/vdX DIR` (no -t) mounts each (mount.ntfs-3g, mount.exfat, mount.vfat:
# rumpfs), a file is written, unmounted, mounted again, read back. After QEMU each image is checked here:
# ntfsfix -n and ntfscat, fsck.exfat -n, fsck.fat -n and mtype.
#   KEEP=1: keep the work directory. RUMPFS=...: another rumpfs (default drivers/build/rumpfs of the kernel tree).
# Prints "livemounttest: PASS" or what failed.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 userland=$2
rumpfs=${RUMPFS:-$HOME/rainyday/drivers/build/rumpfs}
for t in mkntfs ntfsfix ntfscat mkfs.exfat fsck.exfat mkfs.fat fsck.fat mtype; do
  command -v $t >/dev/null || { echo "livemounttest: needs $t"; exit 1; }
done
[[ -x $rumpfs && -x $userland/bin/mount && -e $userland/sbin/blkid ]] || { echo "livemounttest: no rumpfs, or USERLAND without util-linux mount and blkid"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-livemount.XXXXXX")
[[ ${KEEP:-} == 1 ]] || trap 'rm -rf -- "$work"' EXIT
root=$work/root
cp -a "$userland" "$root"
install -m 755 "$rumpfs" "$root/usr/sbin/rumpfs"              # (as tools/mklive.sh puts them)
install -m 755 "$here/live/mount.rumpfs" "$root/sbin/mount.rumpfs"
for ty in vfat msdos iso9660 udf; do ln -sf mount.rumpfs "$root/sbin/mount.$ty"; done
ln -sf mount.ntfs-3g "$root/sbin/mount.ntfs3"
for x in n x f; do truncate -s 64M "$work/$x.img"; done
mkntfs -F -Q -L RDNTFS "$work/n.img" >/dev/null 2>&1
mkfs.exfat -L RDEXFAT "$work/x.img" >/dev/null 2>&1
mkfs.fat -F 32 -n RDFAT "$work/f.img" >/dev/null
drives=
for x in n x f; do drives+=" -drive file=$work/$x.img,format=raw,if=virtio"; done
one() {   # one DEV DIR NAME: plain mount, write, unmount, mount again, read back
  printf '%s' "mkdir -p $2; t=\$(blkid -o value -s TYPE $1); mount $1 $2; echo \"lm: $3 type \$t mount \$?\"; "\
"echo $3-file > \"$2/A long $3 name.txt\"; mkdir $2/d; cp /bin/busybox $2/d/bb; umount $2; echo \"lm: $3 umount \$?\"; "\
"mount $1 $2; echo \"lm: $3 again \$(cat \"$2/A long $3 name.txt\") \$(cmp $2/d/bb /bin/busybox && echo same)\"; "\
"grep \" $2 \" /proc/mounts | sed \"s/^/lm: $3 mounted: /\"; umount $2; "
}
cmds="$(one /dev/vda /mnt/n ntfs)$(one /dev/vdb /mnt/x exfat)$(one /dev/vdc /mnt/f fat)echo lm: done"
log=$work/run.log
KEEP=${KEEP:-} DISK=ahci SPACE=64 WAIT=240 QEMU_EXTRA="-smp 2 -machine q35$drives" CMDS="$cmds" \
  "$here/alpineboot.sh" "$kernel" "$root" > "$log" 2>&1 || true
tr -d '\r' < "$log" | grep -a '^lm: ' | sed 's/^/livemounttest: /'
ok=1
need() { tr -d '\r' < "$log" | grep -aq "$1" || { echo "livemounttest: missing: $1"; ok=0; }; }
for f in ntfs exfat fat; do
  need "^lm: $f type [a-z0-9]* mount 0"; need "^lm: $f umount 0"; need "^lm: $f again $f-file same"
done
need '^lm: ntfs type ntfs '; need '^lm: exfat type exfat '; need '^lm: fat type vfat '
need '^lm: done'
ntfsfix -n "$work/n.img" >/dev/null 2>&1 && [[ $(ntfscat "$work/n.img" "A long ntfs name.txt" 2>/dev/null) == ntfs-file ]] \
  || { echo "livemounttest: the NTFS image: not clean or the file not there"; ok=0; }
fsck.exfat -n "$work/x.img" >/dev/null 2>&1 || { echo "livemounttest: the exFAT image is not clean"; ok=0; }
fsck.fat -n "$work/f.img" >/dev/null 2>&1 && [[ $(mtype -i "$work/f.img" "::/A long fat name.txt" 2>/dev/null) == fat-file ]] \
  || { echo "livemounttest: the FAT image: not clean or the file not there"; ok=0; }
((ok)) && echo "livemounttest: PASS" || { echo "livemounttest: FAIL (log: $log, KEEP=1 keeps it)"; exit 1; }
