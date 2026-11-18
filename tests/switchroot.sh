#!/bin/ash
# Rainyday: an initramfs that hands over to the disk (tools/roottest.sh), the
# way an initrd does: mount it, move /dev and /proc over, switch_root.
mkdir -p /new
mount -t ext2 /dev/vda /new || { echo "SWITCH: mount failed"; exit 1; }
mount --move /dev /new/dev && mount --move /proc /new/proc || { echo "SWITCH: move failed"; exit 1; }
echo "SWITCH: handing over"
exec switch_root /new /sbin/init
