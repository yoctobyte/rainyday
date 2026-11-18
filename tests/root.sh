#!/bin/sh
# Rainyday: init on a disk root (tools/roottest.sh). Booted with root=/dev/vda,
# or reached from an initramfs through switch_root.
export PATH=/bin:/sbin
echo "ROOT: init $0, pid $$"
mount -t proc proc /proc || echo "ROOT: proc not mounted"
cat /proc/mounts
echo "ROOT: / is $(stat -f / | grep -o 'Type: .*' | cut -d' ' -f2)"
ls /dev/null /dev/console > /dev/null && echo "ROOT: /dev ok"
df -k / | tail -n 1 | awk '{print "ROOT: df", ($2 > 0 ? "ok" : "?")}'
echo "written on the disk root" > /root-written.txt

# tmpfs: its own filesystem, gone with the umount
mount -t tmpfs tmpfs /tmp
echo x > /tmp/t
echo "ROOT: kept while open" > /tmp/g && exec 3< /tmp/g && rm /tmp/g && cat <&3 && exec 3<&-
echo "ROOT: /tmp is $(stat -f /tmp | grep -o 'Type: .*' | cut -d' ' -f2)"
ln /tmp/t /tlink 2> /dev/null || echo "ROOT: no hard link across filesystems"
cd /tmp
umount /tmp 2> /dev/null || echo "ROOT: umount refused while in use"
cd /
umount /tmp && ls /tmp | wc -l | awk '{print "ROOT: disk /tmp has", $1, "entries"}'

# mount --move
mkdir -p /m1 /m2
mount -t tmpfs t1 /m1
echo moved > /m1/f
mount --move /m1 /m2 && cat /m2/f && ls /m1 | wc -l
grep ' /m2 ' /proc/mounts
umount /m2

# chroot: ".." stops at the new root
mkdir -p /jail/bin /jail/sub
ln -f /bin/busybox /jail/bin/busybox
chroot /jail /bin/busybox sh -c 'cd /sub/../../..; /bin/busybox pwd; /bin/busybox ls /'
rm -r /jail

sync
echo ROOT-DONE
