#!/usr/bin/env bash
# A systemd distribution on Rainyday (ticket 0070, step 1): Arch Linux's
# bootstrap root, unchanged (systemd, its units, its udev, journald,
# logind, D-Bus), booted from disk with systemd as init towards
# multi-user.target. The serial console carries systemd's status lines;
# PASS is "Reached target Multi-User System" with no unit failed. Every unit
# that fails is listed: each is a kernel ticket (no shims in the userland).
#   tools/systemdtest.sh KERNEL.elf
#   SDROOT=dir    the root (default ~/.cache/rainyday-systemd/x/root.x86_64:
#                 archlinux-bootstrap-x86_64.tar.zst unpacked, as user)
#   TARGET=unit   another target (default multi-user.target)
#   WAIT=secs     how long to give it (default 240)
#   KEEP=1        keep the work directory (the console)
#   CMDLINE=...   more for the kernel's line (e.g. systemd.wants=systemd-oomd.service: oomctl in the report)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1")
root=${SDROOT:-$HOME/.cache/rainyday-systemd/x/root.x86_64}
[[ -x $root/usr/lib/systemd/systemd ]] || { echo "systemdtest: no systemd root at $root"; exit 2; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-systemd.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] && echo "systemdtest: kept $work" || rm -rf -- "$work"' EXIT
tree=$work/tree
cp -a "$root" "$tree"
chmod -R u+rwX "$tree" 2>/dev/null    # (Arch's directories are not writable by their owner)
# the machine's own identity, as a first boot would make it; root may log in
# on the console without a password (a test machine)
: > "$tree/etc/machine-id"
echo rainyday > "$tree/etc/hostname"
sed -i 's/^root:[^:]*:/root::/' "$tree/etc/shadow"
# after the target: what systemd says of the boot, on the console, then off
mkdir -p "$tree/etc/systemd/system/multi-user.target.wants"
cat > "$tree/etc/systemd/system/sdreport.service" <<'EOF'
[Unit]
Description=Rainyday's boot report
After=multi-user.target
[Service]
Type=oneshot
StandardOutput=tty
TTYPath=/dev/console
ExecStart=/bin/sh -c 'echo "sd: running: $(systemctl is-system-running)"; systemctl --no-pager --failed --plain --no-legend | sed "s/^/sd: failed: /"; systemctl --no-pager list-jobs --plain --no-legend | grep -v sdreport | sed "s/^/sd: job: /"; if systemctl -q is-active systemd-oomd; then oomctl 2>&1 | head -8 | sed "s/^/sd: oomctl: /"; fi; echo SD-DONE'
ExecStartPost=/usr/bin/systemctl poweroff --no-block
[Install]
WantedBy=multi-user.target
EOF
ln -sf ../sdreport.service "$tree/etc/systemd/system/multi-user.target.wants/sdreport.service"
size=$(( $(du -sm "$tree" | cut -f1) + 256 ))
mke2fs -q -t ext2 -O ^dir_index -d "$tree" "$work/disk.img" "${size}M"
(cd "$tree" && find . -mindepth 1 | sed 's|^\.||') |
  awk '{ printf "sif \"%s\" uid 0\nsif \"%s\" gid 0\n", $0, $0 }' > "$work/chown.dbg"
printf 'sif / uid 0\nsif / gid 0\n' >> "$work/chown.dbg"
debugfs -w -f "$work/chown.dbg" "$work/disk.img" > /dev/null 2>&1
chmod -R u+rwX "$tree"; rm -rf -- "$tree"
timeout "${WAIT:-240}" qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -m 2G -smp 2 -kernel "$kernel" \
  -drive file="$work/disk.img",format=raw,if=virtio -serial "file:$work/console" -display none -no-reboot \
  -nic user,model=virtio-net-pci \
  -append "root=/dev/vda rw init=/usr/lib/systemd/systemd systemd.unit=${TARGET:-multi-user.target} systemd.show_status=1 systemd.log_target=console ip=10.0.2.15::10.0.2.2:255.255.255.0::eth0:off ${CMDLINE:-}" \
  </dev/null >/dev/null 2>&1
tr -d '\r' < "$work/console" | sed 's/\x1b\[[0-9;]*m//g' > "$work/out"
grep -a 'FAILED\|Reached target\|^sd: \|panic\|Freezing\|Assertion' "$work/out" | head -80
ok=1
grep -aq 'Reached target.*Multi-User System' "$work/out" || { echo "systemdtest: multi-user.target not reached"; ok=0; }
grep -aq '^sd: failed: ' "$work/out" && { echo "systemdtest: units failed"; ok=0; }
grep -aq '^SD-DONE' "$work/out" || { echo "systemdtest: no report"; ok=0; }
(( ok )) && echo "systemdtest: PASS" || { echo "systemdtest: FAIL"; exit 1; }
