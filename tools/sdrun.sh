#!/usr/bin/env bash
# Run a command in a systemd distribution on Rainyday, on a disk image that
# stays (ticket 0070, step 2: GNOME's packages are installed by pacman,
# running on Rainyday). The first run makes the image from the bootstrap
# root (as tools/systemdtest.sh); each run boots it with systemd as init,
# networking (systemd-networkd, DHCP on the virtio NIC), runs CMD as root
# after network-online.target with its output on the console, and powers off.
#   tools/sdrun.sh KERNEL.elf 'CMD'
#   IMG=path      the image (default ${TMPDIR:-/tmp}/rainyday-sdimg/sd.img: it can be made again)
#   SIZE=MiB      its size when made (default 12288; sparse)
#   SDROOT=dir    the root it is made from (as systemdtest)
#   WAIT=secs     how long to give it (default 1800)
#   MEM=size      the VM's memory (default 3G)
# Prints the command's output, then "sdrun: exit N".
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1")
cmd=$2
img=${IMG:-${TMPDIR:-/tmp}/rainyday-sdimg/sd.img}
root=${SDROOT:-$HOME/.cache/rainyday-systemd/x/root.x86_64}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-sdrun.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] && echo "sdrun: kept $work" || rm -rf -- "$work"' EXIT
if [[ ! -f $img ]]; then
  [[ -x $root/usr/lib/systemd/systemd ]] || { echo "sdrun: no systemd root at $root"; exit 2; }
  tree=$work/tree
  cp -a "$root" "$tree"
  chmod -R u+rwX "$tree" 2>/dev/null
  : > "$tree/etc/machine-id"
  echo rainyday > "$tree/etc/hostname"
  sed -i 's/^root:[^:]*:/root::/' "$tree/etc/shadow"
  # networking as an installed system would have it
  mkdir -p "$tree/etc/systemd/network" "$tree/etc/systemd/system/multi-user.target.wants" \
           "$tree/etc/systemd/system/sockets.target.wants" "$tree/etc/systemd/system/network-online.target.wants"
  printf '[Match]\nName=en* eth*\n[Network]\nDHCP=yes\n' > "$tree/etc/systemd/network/20-wired.network"
  ln -sf /usr/lib/systemd/system/systemd-networkd.service "$tree/etc/systemd/system/multi-user.target.wants/"
  ln -sf /usr/lib/systemd/system/systemd-networkd.socket "$tree/etc/systemd/system/sockets.target.wants/"
  ln -sf /usr/lib/systemd/system/systemd-networkd-wait-online.service "$tree/etc/systemd/system/network-online.target.wants/"
  ln -sf /usr/lib/systemd/system/systemd-resolved.service "$tree/etc/systemd/system/multi-user.target.wants/"
  ln -sf ../run/systemd/resolve/stub-resolv.conf "$tree/etc/resolv.conf"
  # a mirror for pacman (the bootstrap's list is all commented out)
  sed -i 's|^#Server = https://geo.mirror.pkgbuild.com|Server = https://geo.mirror.pkgbuild.com|' "$tree/etc/pacman.d/mirrorlist"
  mkdir -p "$(dirname "$img")"
  mke2fs -q -t ext2 -O ^dir_index -d "$tree" "$img" "${SIZE:-12288}M"
  (cd "$tree" && find . -mindepth 1 | sed 's|^\.||') |
    awk '{ printf "sif \"%s\" uid 0\nsif \"%s\" gid 0\n", $0, $0 }' > "$work/chown.dbg"
  printf 'sif / uid 0\nsif / gid 0\n' >> "$work/chown.dbg"
  debugfs -w -f "$work/chown.dbg" "$img" > /dev/null 2>&1
  chmod -R u+rwX "$tree"; rm -rf -- "$tree"
fi
# the command, as a service on the console: written into the image
cat > "$work/sdrun.service" <<'EOF'
[Unit]
Description=Rainyday's command
After=multi-user.target network-online.target
Wants=network-online.target
[Service]
Type=oneshot
StandardOutput=tty
StandardError=tty
TTYPath=/dev/console
ExecStart=/bin/sh -c '/bin/sh /root/sdrun.cmd; echo "sdrun: exit $?"'
ExecStartPost=/usr/bin/systemctl poweroff --no-block
EOF
printf '%s\n' "$cmd" > "$work/sdrun.cmd"
{
  echo "cd /etc/systemd/system"
  echo "rm sdrun.service"
  echo "write $work/sdrun.service sdrun.service"
  echo "cd multi-user.target.wants"
  echo "rm sdrun.service"
  echo "symlink sdrun.service ../sdrun.service"
  echo "cd /root"
  echo "rm sdrun.cmd"
  echo "write $work/sdrun.cmd sdrun.cmd"
  echo "sif /etc/systemd/system/sdrun.service uid 0"
  echo "sif /etc/systemd/system/sdrun.service gid 0"
  echo "sif /root/sdrun.cmd uid 0"
  echo "sif /root/sdrun.cmd gid 0"
} > "$work/put.dbg"
debugfs -w -f "$work/put.dbg" "$img" > /dev/null 2>&1
timeout "${WAIT:-1800}" nice qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -m "${MEM:-3G}" -smp 2 -kernel "$kernel" \
  -drive file="$img",format=raw,if=virtio -serial "file:$work/console" -display none -no-reboot \
  -nic user,model=virtio-net-pci \
  -append "root=/dev/vda rw init=/usr/lib/systemd/systemd systemd.show_status=0 ${CMDLINE:-}" \
  </dev/null >/dev/null 2>&1
tr -d '\r' < "$work/console" | sed 's/\x1b\[[0-9;]*[a-zA-Z]//g' > "$work/out"
grep -a -A100000 'Rainyday.s command\|^sdrun' "$work/out" | grep -av '^rainyday:' | head -400
grep -aq '^sdrun: exit' "$work/out" || { echo "sdrun: no exit (timeout or hang)"; grep -a 'FAILED\|panic' "$work/out" | head; exit 1; }
