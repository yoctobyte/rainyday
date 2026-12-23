#!/bin/sh
# Rainyday: network namespaces as containers use them (ticket 0191), run in
# an Alpine guest on Rainyday, e.g.
#   (this file copied to ROOT/root/netns.sh)
#   SPACE=1500 WAIT=200 QEMU_EXTRA="-m 2048 -smp 4" CMDS="sh /root/netns.sh" tools/alpineboot.sh KERNEL.elf ROOT
# One "NS ok|FAIL name" line per check; needs the network (apk). The
# container's image is this guest's own busybox: no registry asked.
r() { n=$1; shift; if out=$(timeout 60 "$@" 2>&1); then echo "NS ok $n"; else echo "NS FAIL $n: $(echo "$out" | tail -4 | tr '\n' ' ' | cut -c1-600)"; fi; }
mount -t sysfs sysfs /sys 2>/dev/null
mkdir -p /sys/fs/cgroup /dev/shm; mount -t cgroup2 cgroup2 /sys/fs/cgroup 2>/dev/null
mountpoint -q /dev/shm || mount -t tmpfs -o mode=1777 shm /dev/shm
printf 'https://dl-cdn.alpinelinux.org/alpine/v3.24/main\nhttps://dl-cdn.alpinelinux.org/alpine/v3.24/community\n' > /etc/apk/repositories
r apk-add timeout 100 apk add -q iproute2 nftables iptables podman
# --- by hand: iproute2's own namespaces, a bridge, NAT out
r netns-add ip netns add c1
r veth-add ip link add v0 type veth peer name v1
r set-netns ip link set v1 netns c1
r bridge sh -c 'ip link add br9 type bridge && ip link set v0 master br9 && ip link set v0 up && ip link set br9 up && ip addr add 10.99.0.1/24 dev br9'
r inside sh -c 'ip -n c1 addr add 10.99.0.2/24 dev v1 && ip -n c1 link set v1 up && ip -n c1 link set lo up && ip -n c1 route add default via 10.99.0.1'
r ping-in ping -c 2 -W 2 10.99.0.2
r ping-out ip netns exec c1 ping -c 2 -W 2 10.99.0.1
iptables -t mangle -A PREROUTING -s 10.99.0.2 -p icmp -j MARK --set-mark 5
iptables -A INPUT -m mark --mark 5 -j DROP
r marked-dropped sh -c '! ip netns exec c1 ping -c 1 -W 1 10.99.0.1'
iptables -t mangle -F; iptables -F
r unmarked-passes ip netns exec c1 ping -c 1 -W 2 10.99.0.1
echo 1 > /proc/sys/net/ipv4/ip_forward
r masquerade nft 'add table ip t; add chain ip t post { type nat hook postrouting priority 100; }; add rule ip t post ip saddr 10.99.0.0/24 oifname "eth0" masquerade'
r tcp-out-by-nat ip netns exec c1 wget -q -T 10 -O /dev/null http://dl-cdn.alpinelinux.org/alpine/latest-stable/releases/x86_64/latest-releases.yaml
ip -n c1 -br addr
r netns-del ip netns del c1
sleep 1
r veth-gone sh -c 'for i in 1 2 3 4 5; do ip link show v0 >/dev/null 2>&1 || exit 0; sleep 1; done; exit 1'   # (a namespace ends in the background)
ip link del br9; nft delete table ip t
ip tuntap add t9 mode tap user 1000
r tuntap-show sh -c 'ip tuntap show | grep -q "^t9: tap persist user 1000"'
r tuntap-del sh -c 'ip tuntap del t9 mode tap && ! ip link show t9'
# --- podman, its layers on overlayfs, its default network (a bridge, by netavark)
export STORAGE_DRIVER=overlay
mkdir -p /tmp/img/bin /tmp/img/etc /tmp/img/lib && cp /bin/busybox /tmp/img/bin/ && cp /lib/ld-musl-x86_64.so.1 /tmp/img/lib/
for a in sh ip ping wget cat; do ln -s busybox /tmp/img/bin/$a; done
r import sh -c 'tar -C /tmp/img -c . | podman import - localhost/bb:1'
P="--runtime crun --cgroups=disabled"
r run-no-net podman run --rm $P --network none localhost/bb:1 /bin/ip addr
r run-bridge podman run --rm $P localhost/bb:1 /bin/ip addr
podman run --rm $P localhost/bb:1 /bin/ip addr 2>&1 | grep -a 'inet \|rror' | head -5
r ping-gateway podman run --rm $P --cap-add NET_RAW localhost/bb:1 /bin/ping -c 1 -W 3 10.88.0.1
r out-by-nat podman run --rm $P localhost/bb:1 /bin/sh -c 'wget -q -T 10 -O /dev/null http://dl-cdn.alpinelinux.org/alpine/latest-stable/releases/x86_64/latest-releases.yaml'
r overlay-driver sh -c 'podman info 2>/dev/null | grep -q "graphDriverName: overlay"'
r overlay-root sh -c "podman run --rm $P --network none localhost/bb:1 /bin/sh -c '/bin/busybox grep \" / overlay \" /proc/mounts' | grep -q lowerdir || podman run --rm $P --network none localhost/bb:1 /bin/sh -c '/bin/busybox grep \" / overlay \" /proc/mounts'"
r layer-1 podman run --name k1 $P --network none localhost/bb:1 /bin/sh -c 'echo one > /f; /bin/busybox rm /bin/wget; /bin/busybox mkdir /d; echo x > /d/x'
r commit podman commit -q k1 localhost/bb:2
r layer-2 podman run --rm $P --network none localhost/bb:2 /bin/sh -c 'read a < /f; [ "$a" = one ] && [ ! -e /bin/wget ] && [ -e /d/x ] && /bin/busybox rm -r /d && [ ! -e /d ] && echo two > /f'
r layer-1-kept podman run --rm $P --network none localhost/bb:2 /bin/sh -c 'read a < /f; [ "$a" = one ] && [ -e /d/x ]'
r diff sh -c 'podman diff k1 | grep -q "^D /bin/wget"'
r remove podman rm k1
r remove-images podman rmi -f localhost/bb:2 localhost/bb:1
r overlay-gone sh -c '! grep " overlay " /proc/mounts'
