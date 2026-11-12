#!/usr/bin/env bash
# Boot Alpine + its dropbear on Gibux and ssh in from the host.
#   tools/sshtest.sh KERNEL.elf
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1
work=$(mktemp -d "${TMPDIR:-/tmp}/gibux-ssh.XXXXXX")
ssh-keygen -q -t ed25519 -N '' -f "$work/key"
mkdir -p "$work/db"
tar -xzf "$HOME/gibix/payload-hi/dropbear.tgz" -C "$work/db"
"$here/mkcpio.py" "$work/root.cpio" "=$HOME/gibix/alpine-mini/root/" \
  "init=$here/../tests/ssh.sh" "authorized_keys=$work/key.pub" \
  "usr/sbin/dropbear=$work/db/dropbear" "usr/bin/dropbearkey=$work/db/dropbearkey" \
  "usr/lib/libz.so.1=$work/db/lib/libz.so.1" \
  "usr/lib/libutmps.so.0.1=$work/db/lib/libutmps.so.0.1" \
  "usr/lib/libskarnet.so.2.15=$work/db/lib/libskarnet.so.2.15"
accel=()
[[ -r /dev/kvm && -w /dev/kvm ]] && accel=(-enable-kvm -cpu host)
timeout 180 nice qemu-system-x86_64 "${accel[@]}" -kernel "$kernel" -m 512M -serial stdio \
  -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  -netdev user,id=n0,hostfwd=tcp:127.0.0.1:18768-:22 -device virtio-net-pci,netdev=n0 \
  -initrd "$work/root.cpio" < /dev/null > "$work/console" 2>&1 &
qemu=$!
for i in $(seq 1 60); do grep -q SSHD-STARTED "$work/console" 2>/dev/null && break; sleep 1; done
sleep 2
SSH=(ssh -T -i "$work/key" -p 18768 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null
     -o ConnectTimeout=20 -o LogLevel=ERROR root@127.0.0.1)
"${SSH[@]}" 'echo "ssh: logged in to $(hostname) running $(uname -sr)"; ls / | wc -l; echo hello | sha256sum' \
  > "$work/ssh1.out" 2>&1
echo "first session: rc=$?"; cat "$work/ssh1.out"
"${SSH[@]}" 'poweroff -f' > "$work/ssh2.out" 2>&1
wait $qemu
echo "qemu status $?"
tr -d '\r' < "$work/console" | tail -15
echo "work dir $work"
