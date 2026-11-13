#!/bin/ash
# Gibux: three disks (tools/blktest.sh): whole-disk ext2, MBR and GPT
# partitions, all mounted at once; a filesystem mounted twice is one;
# links across them fail; a table is read again only when nothing on it
# is mounted.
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
umount /m/vdb1 /m/vdb5
blockdev --rereadpt /dev/vdb && echo "reread: ok" && ls /dev/vdb*
for d in vda vdc1 vdc2; do umount /m/$d || echo "BLK: umount $d failed"; done
echo BLK-DONE
