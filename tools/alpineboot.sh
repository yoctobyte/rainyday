#!/usr/bin/env bash
# Boot Alpine from disk the ordinary way: root=/dev/vda, busybox init reads
# /etc/inittab, a sysinit script mounts things, getty and login on the
# serial console. The host types at the login prompt, runs a few commands,
# and powers off through init.
#   tools/alpineboot.sh KERNEL.elf [ALPINE_ROOT]
# CMDS: what to run once logged in (WAIT: seconds to allow for it;
# LOGIN_WAIT: for the login prompt, default 30).
# QEMU_EXTRA: more QEMU options (e.g. -smp 4).
# VMM=cloud-hypervisor: boot it there instead (PVH; ~/vmm/cloud-hypervisor,
# or CLOUD_HYPERVISOR=the binary), on CH_CPUS CPUs, without a network.
# VMM=microvm: QEMU's microvm machine (no PCI, no PIT, no PIC): the disk
# and NIC are virtio-mmio devices, named on the command line.
# VMM=firecracker: Firecracker (~/vmm/firecracker, or FIRECRACKER=the
# binary), on CH_CPUS CPUs, a virtio-mmio disk, no network (a tap device).
set -uo pipefail
kernel=$1
src=${2:-$HOME/gibix/alpine-mini/root}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-alpine.XXXXXX")
# the work dir (a disk image of hundreds of MB) goes when the run ends;
# KEEP=1 keeps it, to look at afterwards
[[ ${KEEP:-} == 1 ]] || trap 'rm -rf -- "$work"' EXIT
tree=$work/tree
cp -a "$src" "$tree"
cat > "$tree/etc/inittab" <<'EOF'
::sysinit:/etc/rc.rainyday
ttyS0::respawn:/sbin/getty -L 115200 ttyS0 vt100
::ctrlaltdel:/sbin/reboot
::shutdown:/bin/umount -a -r
EOF
cat > "$tree/etc/rc.rainyday" <<'EOF'
#!/bin/sh
mount -t proc proc /proc
mount -t devpts devpts /dev/pts 2>/dev/null
mount -t tmpfs tmpfs /run
mount -t tmpfs tmpfs /tmp
hostname -F /etc/hostname
ifup -a 2>&1 | grep -v "^udhcpc: \\(started\\|broadcasting\\)"
echo "rc: $(grep -c . /proc/mounts) mounts, up"
EOF
chmod 755 "$tree/etc/rc.rainyday"
# the network as Alpine's setup-interfaces leaves it: DHCP on eth0
mkdir -p "$tree/etc/network"
cat > "$tree/etc/network/interfaces" <<'EOF'
auto lo
iface lo inet loopback

auto eth0
iface eth0 inet dhcp
EOF
echo alpine-on-rainyday > "$tree/etc/hostname"
sed -i 's/^root:[^:]*:/root::/' "$tree/etc/shadow"       # no password, for the test
echo ttyS0 >> "$tree/etc/securetty"
size=$(( $(du -sm "$tree" | cut -f1) + ${SPACE:-64} ))
fstype=${FSTYPE:-ext2}                 # or ext4: mke2fs's defaults for it
opts=()
[[ $fstype == ext2 ]] && opts=(-O ^dir_index)
mke2fs -q -t "$fstype" "${opts[@]}" -d "$tree" "$work/disk.img" "${size}M"
# owned by root, as an installed system is (mke2fs -d keeps the host's owners)
(cd "$tree" && find . -mindepth 1 | sed 's|^\.||') |
  awk '{ printf "sif \"%s\" uid 0\nsif \"%s\" gid 0\n", $0, $0 }' > "$work/chown.dbg"
printf 'sif / uid 0\nsif / gid 0\n' >> "$work/chown.dbg"
debugfs -w -f "$work/chown.dbg" "$work/disk.img" > /dev/null 2>&1
accel=()
[[ -r /dev/kvm && -w /dev/kvm ]] && accel=(-enable-kvm -cpu host)
mkfifo "$work/in"
# the devices: NIC=e1000 or e1000e (default virtio-net-pci); DISK=ahci for
# a SATA root (sda) instead of virtio (with -machine q35 in QEMU_EXTRA, on
# its built-in controller)
nic=${NIC:-virtio-net-pci}
drive=(-drive file="$work/disk.img",format=raw,if=virtio)
rootdev=/dev/vda
if [[ ${DISK:-} == ahci ]]; then
  rootdev=/dev/sda
  if [[ ${QEMU_EXTRA:-} == *q35* ]]; then
    drive=(-drive file="$work/disk.img",format=raw,if=none,id=d0 -device ide-hd,drive=d0,bus=ide.0)
  else
    drive=(-drive file="$work/disk.img",format=raw,if=none,id=d0 -device ahci,id=sata -device ide-hd,drive=d0,bus=sata.0)
  fi
fi
if [[ ${VMM:-qemu} == cloud-hypervisor ]]; then
  # PVH direct boot; its disks are virtio 1.x, its network needs a tap
  # device (root), so none here. CH_CPUS: how many (default 2).
  timeout $(( ${WAIT:-15} + ${LOGIN_WAIT:-30} + 75 )) nice "${CLOUD_HYPERVISOR:-$HOME/vmm/cloud-hypervisor/cloud-hypervisor}" \
    --kernel "$kernel" --cmdline "root=$rootdev ${KARGS:-}" \
    --disk path="$work/disk.img",image_type=raw --cpus boot="${CH_CPUS:-2}" --memory size=512M \
    --serial socket="$work/serial" --console off > "$work/vmm.log" 2>&1 &
  vmm=$!
  for _ in $(seq 1 50); do [[ -S $work/serial ]] && break; sleep 0.2; done
  nc -U "$work/serial" < "$work/in" > "$work/console" 2>&1 &   # (its serial line: a socket)
elif [[ ${VMM:-qemu} == firecracker ]]; then
  # PVH direct boot; it names its virtio-mmio devices on the command line
  # itself, and its serial line is its own stdin and stdout
  cat > "$work/vm.json" <<JSON
{"boot-source": {"kernel_image_path": "$kernel", "boot_args": "root=$rootdev ${KARGS:-}"},
 "drives": [{"drive_id": "root", "path_on_host": "$work/disk.img", "is_root_device": false, "is_read_only": false}],
 "machine-config": {"vcpu_count": ${CH_CPUS:-2}, "mem_size_mib": 512}}
JSON
  timeout $(( ${WAIT:-15} + ${LOGIN_WAIT:-30} + 75 )) nice "${FIRECRACKER:-$HOME/vmm/firecracker/firecracker}" --no-api \
    --config-file "$work/vm.json" --api-sock "$work/api.sock" --level Error \
    < "$work/in" > "$work/console" 2>&1 &
elif [[ ${VMM:-qemu} == microvm ]]; then
  # QEMU fills its virtio-mmio slots from the top: the first device in the
  # last slot (0xfeb02e00, GSI 47 on the second I/O APIC), the next below
  timeout $(( ${WAIT:-15} + ${LOGIN_WAIT:-30} + 75 )) nice qemu-system-x86_64 "${accel[@]}" \
    -M microvm,pit=off,pic=off,rtc=on -global virtio-mmio.force-legacy=false \
    -kernel "$kernel" -m 512M ${QEMU_EXTRA:-} -serial stdio -display none -no-reboot \
    -drive file="$work/disk.img",format=raw,if=none,id=d0 -device virtio-blk-device,drive=d0 \
    -netdev user,id=n0 -device virtio-net-device,netdev=n0 \
    -append "root=/dev/vda virtio_mmio.device=512@0xfeb02e00:47 virtio_mmio.device=512@0xfeb02c00:46 ${KARGS:-}" \
    < "$work/in" > "$work/console" 2>&1 &
else
timeout $(( ${WAIT:-15} + ${LOGIN_WAIT:-30} + 75 )) nice qemu-system-x86_64 "${accel[@]}" -kernel "$kernel" -m 512M ${QEMU_EXTRA:-} -serial stdio \
  -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  "${drive[@]}" -append "root=$rootdev ${KARGS:-}" \
  -netdev user,id=n0 -device "$nic",netdev=n0 \
  < "$work/in" > "$work/console" 2>&1 &
fi
qemu=$!
[[ ${VMM:-qemu} == cloud-hypervisor ]] && qemu=$vmm
exec 3> "$work/in"
wait_for() {   # text, seconds
  for _ in $(seq 1 "$2"); do grep -q "$1" "$work/console" 2>/dev/null && return 0; sleep 1; done
  echo "timed out waiting for '$1'"; return 1
}
wait_for "login:" "${LOGIN_WAIT:-30}" && {
  printf 'root\r' >&3
  wait_for "alpine-on-rainyday:~#" 15 && {
    printf '%s; echo DONE-$((6*7))\r' "${CMDS:-tty; cat /etc/alpine-release; uname -a; ps | wc -l; mount | wc -l}" >&3
    wait_for "DONE-42" "${WAIT:-15}"
    # (Firecracker leaves on a reset, the i8042's, as Linux's reboot does there)
    if [[ ${VMM:-qemu} == firecracker ]]; then printf 'reboot\r' >&3; else printf 'poweroff\r' >&3; fi
  }
}
wait "$qemu"
echo "qemu status $?"
tr -d '\r' < "$work/console" | sed -n '/root is/,$p' | sed 's/\x1b\[[0-9;]*[a-zA-Z]//g'
echo "--- e2fsck -fn:"
e2fsck -fn "$work/disk.img" 2>&1 | tail -1
if [[ ${KEEP:-} == 1 ]]; then echo "work dir $work (kept)"; fi
