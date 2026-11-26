#!/bin/ash
# Rainyday: an ext2 or ext4 disk (tools/disktest.sh): mount it, read what the
# host put there, change things, unmount. The host then checks the image.
mkdir -p /mnt
t=$(cat /etc/fstype 2> /dev/null || echo ext2)
d=$(cat /etc/diskdev 2> /dev/null || echo vda)
# fstype fuse2fs: the ext image served by Alpine's fuse2fs (a process,
# ticket 0057), not the kernel's ext2
mnt() { if [ "$t" = fuse2fs ]; then fuse2fs /dev/$d /mnt 2> /dev/null; else mount -t $t /dev/$d /mnt; fi; }
mnt || { echo "DISK: mount failed"; exit 1; }
grep $d /proc/mounts
cat /mnt/hello.txt
sha256sum /mnt/big.bin | cut -c1-16
ls /mnt/sub
readlink /mnt/link
df -k /mnt | tail -n 1 | awk '{print "df blocks", ($2 > 0 ? "ok" : "?")}'
# changes
echo "written by rainyday" > /mnt/new.txt
mkdir /mnt/newdir /mnt/newdir/deeper
dd if=/dev/zero bs=1024 count=3000 2>/dev/null | tr '\0' 'g' > /mnt/newdir/big3m
cp /mnt/hello.txt /mnt/newdir/deeper/copy.txt
ln -s ../new.txt /mnt/newdir/sym
ln /mnt/new.txt /mnt/hardlink
mv /mnt/sub/b.txt /mnt/newdir/moved.txt
mv /mnt/sub /mnt/renamed-sub
rm /mnt/remove-me.txt
mkfifo /mnt/fifo
for i in $(seq 1 120); do echo "$i" > /mnt/newdir/many-$i; done
find /mnt/newdir -name 'many-1*' | xargs rm
dd if=/dev/null of=/mnt/big.bin bs=1 seek=100 2>/dev/null
wc -c < /mnt/big.bin
cat /mnt/newdir/sym
ls /mnt/newdir | wc -l
# a file deleted while open keeps its data until closed
exec 3< /mnt/new.txt
rm /mnt/hardlink /mnt/new.txt
cat <&3
exec 3<&-
echo "kept" > /mnt/new.txt
cd /mnt/newdir && pwd && cd /
# many pieces: on ext4, extent leaves split and the tree deepens
i=0
while [ $i -lt 400 ]; do printf "%04d" $i | dd of=/mnt/sparse bs=1024 seek=$((i * 2)) conv=notrunc 2> /dev/null; i=$((i + 1)); done
i=399
while [ $i -ge 0 ]; do printf "%04d" $i | dd of=/mnt/sparse2 bs=1024 seek=$((i * 3)) conv=notrunc 2> /dev/null; i=$((i - 1)); done
dd if=/dev/null of=/mnt/sparse bs=1024 seek=401 2> /dev/null
wc -c < /mnt/sparse
# a directory with a hashed index: changing it drops the index
find /mnt/bigdir -name 'file-with-a-longer-name-1*' | xargs rm
echo new > /mnt/bigdir/added
ls /mnt/bigdir | wc -l
command -v memtest > /dev/null && memtest /mnt     # file mappings on ext2
for u in /units/*; do [ -x "$u" ] && "$u" /mnt; done
umount /mnt && echo "DISK: unmounted"
mnt && cat /mnt/new.txt && wc -c < /mnt/newdir/big3m && umount /mnt
mnt && cat /mnt/memtest.keep 2> /dev/null; umount /mnt
# the disk itself: its size, and the superblock's magic read raw
blockdev --getsize64 /dev/$d
dd if=/dev/$d bs=1 skip=1080 count=2 2> /dev/null | od -An -tx1
echo DISK-DONE
