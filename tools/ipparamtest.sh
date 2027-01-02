#!/usr/bin/env bash
# ip= on the kernel's command line, as Linux's static form: without it no
# interface is up or has an address; with it the one named (or the first)
# has its address, netmask, broadcast and default route before the first
# program, and the host answers; what is not done is said, not half done.
#   tools/ipparamtest.sh KERNEL.elf BUSYBOX
set -u
here=$(dirname "$(realpath "$0")")
kernel=$(realpath "$1") bb=$(realpath "$2")
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-ip.XXXXXX") || exit 1
trap 'rm -rf -- "$work"' EXIT
cat > "$work/run.sh" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys
mount -t proc proc /proc
mount -t sysfs sys /sys
for i in eth0 eth1; do
  f=$(ip link show $i | grep -q '[<,]UP[,>]' && echo up || echo down)
  echo "ipp: $i $f:$(ip -o -4 addr show dev $i | sed 's/.* inet \([^ ]*\) brd \([^ ]*\).*/ \1 \2/')"
done
echo "ipp: route:$(ip route | sed -n 's/default via \([^ ]*\) dev \([^ ]*\).*/ \1 \2/p')"
echo "ipp: ping $(ping -c 1 -W 2 10.0.2.2 2>&1 | grep -c ' 0% packet loss')"
echo "ipp: done"
EOF
chmod 755 "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" > /dev/null || exit 1
bad=0
boot() {   # the command line, then the whole lines wanted ("~": a part of one)
  : > "$work/console"
  timeout 60 qemu-system-x86_64 -enable-kvm -cpu host -m 256M -kernel "$kernel" -append "$1" -initrd "$work/root.cpio" \
    -serial "file:$work/console" -display none -no-reboot -netdev user,id=n0 -device virtio-net-pci,netdev=n0 \
    -netdev user,id=n1,net=10.0.3.0/24 -device e1000,netdev=n1 < /dev/null > /dev/null 2>&1
  tr -d '\r' < "$work/console" > "$work/out"
  local cl=$1 w; shift
  for w in "$@" "ipp: done"; do
    if [[ $w == "~"* ]]; then grep -aqF -- "${w#\~}" "$work/out"; else grep -aqxF -- "$w" "$work/out"; fi && continue
    echo "ipparamtest: FAIL '$cl': no line '$w'"; grep -a "^ipp:\|ip=\|panic" "$work/out"; bad=1
  done
}
none=("ipp: eth0 down:" "ipp: eth1 down:" "ipp: route:" "ipp: ping 0")
boot "" "${none[@]}"
boot "ip=off" "${none[@]}"
boot "ip=10.0.2.15::10.0.2.2:255.255.255.0::eth0:off" "ipp: eth0 up: 10.0.2.15/24 10.0.2.255" "ipp: eth1 down:" "ipp: route: 10.0.2.2 eth0" "ipp: ping 1"
boot "ip=10.0.2.15:::255.255.255.0" "ipp: eth0 up: 10.0.2.15/24 10.0.2.255" "ipp: eth1 down:" "ipp: route:" "ipp: ping 1"
boot "ip=10.0.3.15::10.0.3.2:255.255.255.0::eth1:none" "ipp: eth0 down:" "ipp: eth1 up: 10.0.3.15/24 10.0.3.255" "ipp: route: 10.0.3.2 eth1"
for p in dhcp on 10.0.2.15::10.0.2.2:255.255.255.0::eth7:off 10.0.2.15::10.0.9.2:255.255.255.0::eth0:off 10.0.2.256::::eth0:off \
         10.0.2.15:::255.0.255.0::eth0:off 10.0.2.15::::aname:eth0:off 10.0.2.15::::::off:10.0.2.3 10.0.2.15::::::dhcp; do
  boot "ip=$p" "${none[@]}" "~cannot use 'ip=$p'"
done
[[ $bad == 0 ]] && echo "ipparamtest: ok"
exit $bad
