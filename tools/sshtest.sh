#!/usr/bin/env bash
# Boot Alpine + its dropbear on Rainyday and ssh in from the host.
#   tools/sshtest.sh KERNEL.elf
# ALPINE_ROOT=DIR   an Alpine root tree (default $HOME/gibix/alpine-mini/root);
#                   DROPBEAR=...tgz the dropbear build (default: the payload's)
# Ends "sshtest: ok" and status 0 when both sessions worked, else status 1.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1
root=${ALPINE_ROOT:-$HOME/gibix/alpine-mini/root}
[[ -x $root/bin/busybox || -d $root/bin ]] || { echo "sshtest: no Alpine root at $root (ALPINE_ROOT=)"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-ssh.XXXXXX")
# the work dir goes when the run ends; KEEP=1 keeps it, to look at afterwards
[[ ${KEEP:-} == 1 ]] || trap 'rm -rf -- "$work"' EXIT
ssh-keygen -q -t ed25519 -N '' -f "$work/key"
mkdir -p "$work/db"
tar -xzf "${DROPBEAR:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/dropbear.tgz}" -C "$work/db"
"$here/mkcpio.py" "$work/root.cpio" "=$root/" \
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
  -initrd "$work/root.cpio" -append "ip=10.0.2.15::10.0.2.2:255.255.255.0::eth0:off ${APPEND:-}" < /dev/null > "$work/console" 2>&1 &
qemu=$!
for i in $(seq 1 60); do grep -q SSHD-STARTED "$work/console" 2>/dev/null && break; sleep 1; done
if ! grep -q SSHD-STARTED "$work/console" 2>/dev/null; then
  echo "sshtest: FAIL the guest never started its sshd"; tr -d '\r' < "$work/console" | tail -15
  kill $qemu 2>/dev/null; wait $qemu 2>/dev/null; exit 1
fi
sleep 2
SSH=(ssh -T -i "$work/key" -p 18768 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null
     -o ConnectTimeout=20 -o LogLevel=ERROR root@127.0.0.1)
"${SSH[@]}" 'echo "ssh: logged in to $(hostname) running $(uname -sr)"; ls / | wc -l; echo hello | sha256sum' \
  > "$work/ssh1.out" 2>&1
rc1=$?; echo "first session: rc=$rc1"; cat "$work/ssh1.out"
# an interactive session: a pty, a shell reading typed lines
SSHT=(ssh -tt -i "$work/key" -p 18768 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null
      -o ConnectTimeout=20 -o LogLevel=ERROR root@127.0.0.1)
( sleep 2; printf 'tty; echo "TERM=$TERM"\r'; sleep 1; printf 'stty rows 30 cols 100; stty size\r'; sleep 1; printf 'ps | grep -c sh\r'; sleep 1
  # job control: stop, list, continue in the background, a background read stops, ^C
  printf 'sleep 30\r'; sleep 1; printf '\032'; sleep 1; printf 'jobs\r'; sleep 1
  printf 'bg\r'; sleep 1; printf 'kill %%1; sleep 1; jobs\r'; sleep 2
  printf 'cat &\r'; sleep 1; printf 'sleep 0; jobs\r'; sleep 1; printf 'fg\r'; sleep 1
  printf 'typed to cat\r'; sleep 1; printf '\004'; sleep 1
  printf 'sleep 30\r'; sleep 1; printf '\003'; sleep 1; printf 'echo "after ^C: $?"\r'; sleep 1
  printf 'exit\r'; sleep 1 ) \
  | timeout 60 "${SSHT[@]}" > "$work/ssh-pty.out" 2>&1
rcp=$?; echo "pty session: rc=$rcp"; tr -d '\r' < "$work/ssh-pty.out" | tail -40
"${SSH[@]}" 'poweroff -f' > "$work/ssh2.out" 2>&1
wait $qemu
echo "qemu status $?"
tr -d '\r' < "$work/console" | tail -15
echo "work dir $work"
if [[ $rc1 == 0 ]] && grep -q "ssh: logged in" "$work/ssh1.out" && grep -q "after ^C: [0-9]" "$work/ssh-pty.out"; then
  echo "sshtest: ok"; exit 0
fi
echo "sshtest: FAIL (first session rc $rc1, pty session rc $rcp)"; exit 1
