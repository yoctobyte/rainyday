#!/bin/ash
# Rainyday: three disks (tools/blktest.sh): whole-disk ext2, MBR and GPT
# partitions, all mounted at once; a filesystem mounted twice is one;
# links across them fail; a table is read again only when nothing on it
# is mounted; a filesystem in a file, through a loop device.
mkdir -p /sys; mount -t sysfs sysfs /sys
echo "partitions: $(awk 'NR > 2 {print $4}' /proc/partitions | tr '\n' ' ')"
echo "sys: $(ls /sys/block | tr '\n' ' ')"
for d in vda vdb1 vdb5 vdc1 vdc2; do
  mkdir -p /m/$d
  mount /dev/$d /m/$d || echo "BLK: mount $d failed"
  echo "$d: $(cat /m/$d/$d.txt)"
  echo "written on $d" > /m/$d/new.txt
done
grep /m/ /proc/mounts | awk '{print "mounted", $1, $3}'
[ "$(stat -c %d /m/vdb1)" != "$(stat -c %d /m/vdb5)" ] && echo "devices: differ"
ln /m/vda/vda.txt /m/vdb1/link 2> /dev/null || echo "link across: refused"
mkdir -p /m/again
mount /dev/vda /m/again && cat /m/again/new.txt && umount /m/again && cat /m/vda/new.txt
blockdev --rereadpt /dev/vdb 2> /dev/null || echo "reread while mounted: refused"
# a raw write to a mounted filesystem's partition: the cache forgets the
# block, so the file shows the new bytes (vdc2.txt's block from the host)
b=$(cat /etc/vdc2.blk)
printf 'RAW-OK!\n' | dd of=/dev/vdc2 bs=1024 seek="$b" conv=notrunc 2> /dev/null
echo "raw write seen: $(cat /m/vdc2/vdc2.txt)"
umount /m/vdb1 /m/vdb5
blockdev --rereadpt /dev/vdb && echo "reread: ok" && ls /dev/vdb*
# a filesystem in a file (on vda), through a loop device
dd if=/dev/zero of=/m/vda/img bs=1024 count=4096 2> /dev/null
mke2fs -q /m/vda/img > /dev/null 2>&1 || mke2fs -F /m/vda/img > /dev/null
mkdir -p /m/loop
dev=$(losetup -f)
echo "free: $dev"
losetup "$dev" /m/vda/img && mount "$dev" /m/loop && echo "written through loop" > /m/loop/new.txt
echo "backing: $(cat /sys/block/loop0/loop/backing_file 2> /dev/null)"
umount /m/loop && cat /proc/partitions | grep -q loop0 && echo "loop0: listed"
losetup -d "$dev" && echo "loop0: detached"
losetup /dev/loop1 /m/vda/img && mount /dev/loop1 /m/loop && cat /m/loop/new.txt && umount /m/loop
losetup -d /dev/loop1 && echo "loop1: detached"
for d in vda vdc1 vdc2; do umount /m/$d || echo "BLK: umount $d failed"; done
echo BLK-DONE
