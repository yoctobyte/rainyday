#!/bin/ash
# Gibux: an ext2 disk (tools/disktest.sh): mount it, read what the host
# put there, change things, unmount. The host then checks the image.
mkdir -p /mnt
mount -t ext2 /dev/vda /mnt || { echo "DISK: mount failed"; exit 1; }
grep vda /proc/mounts
cat /mnt/hello.txt
sha256sum /mnt/big.bin | cut -c1-16
ls /mnt/sub
readlink /mnt/link
df -k /mnt | tail -n 1 | awk '{print "df blocks", ($2 > 0 ? "ok" : "?")}'
# changes
echo "written by gibux" > /mnt/new.txt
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
command -v memtest > /dev/null && memtest /mnt     # file mappings on ext2
umount /mnt && echo "DISK: unmounted"
mount -t ext2 /dev/vda /mnt && cat /mnt/new.txt && wc -c < /mnt/newdir/big3m && umount /mnt
mount -t ext2 /dev/vda /mnt && cat /mnt/memtest.keep 2> /dev/null; umount /mnt
echo DISK-DONE
