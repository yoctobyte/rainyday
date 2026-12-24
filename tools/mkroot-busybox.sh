#!/usr/bin/env bash
# A busybox root filesystem as a newc cpio archive.
#   tools/mkroot-busybox.sh OUT.cpio BUSYBOX [INIT_SCRIPT] [EXTRA DEST=SRC ...]
# /bin/busybox plus a symlink per applet it reports (busybox --list, run on
# the host; BUSYBOX_RUN=qemu-aarch64: by that;
# BUSYBOX_LIST=FILE: their names from there, if it cannot say), /etc with passwd and group, and /init = INIT_SCRIPT if given.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: mkroot-busybox.sh OUT.cpio BUSYBOX [INIT] [DEST=SRC...]}
bb=${2:?busybox binary}
init=${3:-}
shift $(( $# < 3 ? $# : 3 ))
stage=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-root.XXXXXX")
trap 'rm -rf -- "$stage"' EXIT        # (only the cpio is kept: the stage is a copy of it)
mkdir -p "$stage/bin" "$stage/sbin" "$stage/etc" "$stage/root" "$stage/tmp" "$stage/proc"
cp "$bb" "$stage/bin/busybox"
for a in $([[ -n ${BUSYBOX_LIST:-} ]] && cat "$BUSYBOX_LIST" || ${BUSYBOX_RUN:-} "$bb" --list); do
  [[ $a == busybox ]] || ln -s busybox "$stage/bin/$a"
done
printf 'root:x:0:0:root:/root:/bin/sh\n' > "$stage/etc/passwd"
printf 'root:x:0:\n' > "$stage/etc/group"
printf 'rainyday\n' > "$stage/etc/hostname"
[[ -n $init ]] && install -m 755 "$init" "$stage/init"
"$here/mkcpio.py" "$out" "=$stage/" "$@"
