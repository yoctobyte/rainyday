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
#   GPU=bochs|virtio  a display: QEMU's bochs-display or virtio-gpu, gated for
#                 VFIO, and drivers/gpu's drmhost (Linux's DRM driver as a
#                 process) put in the image as a unit before logind and the
#                 display manager (Rainyday's drivers are processes)
#   SHOTS=dir     where screens go: each "sdrun: screen please" line on the
#                 console is a screendump (screenN.png; default the work dir)
# Prints the command's output, then "sdrun: exit N".
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1")
cmd=$2
img=${IMG:-${TMPDIR:-/tmp}/rainyday-sdimg/sd.img}
root=${SDROOT:-$HOME/.cache/rainyday-systemd/x/root.x86_64}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-sdrun.XXXXXX") || { echo "sdrun: no work directory under ${TMPDIR:-/tmp}"; exit 2; }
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
  rm -f -- "$img.new"                 # (made aside, renamed when whole: a failed make leaves no image)
  mke2fs -q -t ext2 -O ^dir_index -d "$tree" "$img.new" "${SIZE:-12288}M" || { echo "sdrun: mke2fs failed"; exit 2; }
  (cd "$tree" && find . -mindepth 1 | sed 's|^\.||') |
    awk '{ printf "sif \"%s\" uid 0\nsif \"%s\" gid 0\n", $0, $0 }' > "$work/chown.dbg"
  printf 'sif / uid 0\nsif / gid 0\n' >> "$work/chown.dbg"
  debugfs -w -f "$work/chown.dbg" "$img.new" > /dev/null 2>&1
  chmod -R u+rwX "$tree"; rm -rf -- "$tree"
  mv -- "$img.new" "$img"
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
ExecStart=/bin/sh -c 'echo "sdrun: start"; /bin/sh /root/sdrun.cmd; echo "sdrun: exit $?"'
ExecStartPost=/usr/bin/systemctl poweroff --no-block
EOF
printf '%s\n' "$cmd" > "$work/sdrun.cmd"
gpuargs=() gpuids=
if [[ -n ${GPU:-} ]]; then
  case $GPU in
    bochs)  gpuargs=(-vga none -device bochs-display) gpuids=1234:1111 host=$here/../drivers/gpu/build/drmhost ;;
    virtio) gpuargs=(-vga none -device virtio-gpu-pci,disable-legacy=on) gpuids=1af4:1050 host=$here/../drivers/gpu/build/drmhost-virtio ;;
    *) echo "sdrun: GPU=bochs or virtio"; exit 2 ;;
  esac
  [[ -x $host ]] || { echo "sdrun: no $host (make -C drivers/gpu)"; exit 2; }
  cat > "$work/drmhost.service" <<'EOF'
[Unit]
Description=Rainyday's display driver (Linux's DRM driver, as a process)
DefaultDependencies=no
After=systemd-udevd.service
Before=systemd-logind.service display-manager.service sysinit.target
[Service]
Environment=GPU_VERBOSE=1
ExecStart=/usr/local/libexec/rainyday-drmhost
StandardOutput=journal
[Install]
WantedBy=sysinit.target
EOF
fi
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
  if [[ -n ${GPU:-} ]]; then
    echo "mkdir /usr/local/libexec"
    echo "rm /usr/local/libexec/rainyday-drmhost"
    echo "write $host /usr/local/libexec/rainyday-drmhost"
    echo "sif /usr/local/libexec/rainyday-drmhost mode 0100755"
    echo "rm /etc/systemd/system/rainyday-drmhost.service"
    echo "write $work/drmhost.service /etc/systemd/system/rainyday-drmhost.service"
    echo "mkdir /etc/systemd/system/sysinit.target.wants"
    echo "cd /etc/systemd/system/sysinit.target.wants"
    echo "rm rainyday-drmhost.service"
    echo "symlink rainyday-drmhost.service ../rainyday-drmhost.service"
    echo "cd /"
    for f in /usr/local/libexec /usr/local/libexec/rainyday-drmhost /etc/systemd/system/rainyday-drmhost.service; do
      echo "sif $f uid 0"; echo "sif $f gid 0"
    done
  else                                # (a run without a display: no driver unit left behind)
    echo "rm /etc/systemd/system/sysinit.target.wants/rainyday-drmhost.service"
  fi
} > "$work/put.dbg"
debugfs -w -f "$work/put.dbg" "$img" > /dev/null 2>&1
mon=$(mktemp -u /tmp/sdrun-mon.XXXXXX)   # (a unix socket path: 108 bytes at most, a deep TMPDIR overruns it)
timeout "${WAIT:-1800}" nice qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -m "${MEM:-3G}" -smp 2 -kernel "$kernel" \
  -drive file="$img",format=raw,if=virtio -serial "file:$work/console" -display none -no-reboot \
  -nic user,model=virtio-net-pci "${gpuargs[@]}" -monitor "unix:$mon,server,nowait" \
  -append "root=/dev/vda rw init=/usr/lib/systemd/systemd systemd.show_status=0 ip=10.0.2.15::10.0.2.2:255.255.255.0::eth0:off ${gpuids:+vfio-pci.ids=$gpuids} ${CMDLINE:-}" \
  </dev/null >/dev/null 2>&1 &
q=$!
shots=${SHOTS:-$work} n=0
mkdir -p "$shots"
while kill -0 $q 2>/dev/null; do     # (each "screen please": a screendump)
  m=$(grep -ac '^sdrun: screen please' "$work/console" 2>/dev/null)
  if (( m > n )); then
    n=$((n + 1))
    python3 -I - "$mon" "$work/screen$n.ppm" <<'EOP'
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.settimeout(5)
time.sleep(0.2); s.recv(4096)
s.sendall(("screendump %s\n" % sys.argv[2]).encode()); time.sleep(1); s.recv(4096)
EOP
    if command -v convert >/dev/null; then convert "$work/screen$n.ppm" "$shots/screen$n.png" && echo "sdrun: $shots/screen$n.png"
    else cp "$work/screen$n.ppm" "$shots/" && echo "sdrun: $shots/screen$n.ppm"; fi
  fi
  sleep 0.5
done
wait $q
rm -f -- "$mon"
# terminal escapes out: CSI (pacman's ESC[?25l, systemd's ESC[!p), OSC and DCS up to their
# terminator (systemd's ESC]3008;...ESC\ context marks run into the next line), ESC 7/8
tr -d '\r' < "$work/console" | perl -pe 's/\e[P\]][^\a\e]*(?:\a|\e\\)//g; s/\e\[[?!>0-9;]*[a-zA-Z]//g; s/\e[78]//g' > "$work/out"
sed -n '/^sdrun: start/,/^sdrun: exit/p' "$work/out" | grep -av '^rainyday:\|^sdrun: start'   # (the command's output and its exit)
grep -aq '^sdrun: exit' "$work/out" || { echo "sdrun: no exit (timeout or hang)"; grep -a 'FAILED\|panic' "$work/out" | head; exit 1; }
