#!/usr/bin/env bash
# virtio/mkinc.sh LINUX DIR: Linux's virtio headers under DIR, by the names
# its virtio files include them (linux/X: include/linux's, or include/uapi's
# where only that has one; uapi/linux/X: include/uapi's)
set -eu
L=$1 d=$2
mkdir -p "$d/linux" "$d/uapi/linux"
for f in "$L"/include/uapi/linux/virtio_*.h; do
  ln -sfn "$f" "$d/uapi/linux/"
  [ -e "$L/include/linux/$(basename "$f")" ] || ln -sfn "$f" "$d/linux/"
done
for f in "$L"/include/linux/virtio*.h; do ln -sfn "$f" "$d/linux/"; done
