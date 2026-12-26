#!/bin/sh
# Rainyday: VPNs between network namespaces over veth (ticket 0164), run in an Alpine guest on Rainyday, e.g.
#   (this file copied to ROOT/root/vpn.sh)
#   SPACE=1500 WAIT=250 QEMU_EXTRA="-m 1024 -smp 4" CMDS="sh /root/vpn.sh" tools/alpineboot.sh KERNEL.elf ROOT
# A small internet: a bridge, on it a server and two clients, each a namespace
# with its veth; behind the server a LAN with one host. OpenVPN with
# certificates (UDP, then TCP), its routes pushed; then wireguard-go between
# the same. One "VP ok|FAIL name" line per check; needs the network for apk.
r() { n=$1; shift; if out=$(timeout 60 "$@" 2>&1); then echo "VP ok $n"; else echo "VP FAIL $n: $(echo "$out" | tail -4 | tr '\n' ' ' | cut -c1-500)"; fi; }
no() { n=$1; shift; if out=$(timeout 60 "$@" 2>&1); then echo "VP FAIL $n: it worked"; else echo "VP ok $n"; fi; }
f() { n=$1; shift; if out=$("$@" 2>&1); then echo "VP ok $n"; else echo "VP FAIL $n: $(echo "$out" | tail -4 | tr '\n' ' ' | cut -c1-500)"; fi; }   # (r, for the functions below)
until_() { n=$1 s=$2; shift 2; i=0; while [ $i -lt "$s" ]; do "$@" >/dev/null 2>&1 && { echo "VP ok $n (${i} s)"; return 0; }; sleep 1; i=$((i+1)); done; echo "VP FAIL $n: not in $s s"; return 1; }
mount -t sysfs sysfs /sys 2>/dev/null; mount -t tmpfs tmpfs /tmp 2>/dev/null
printf 'https://dl-cdn.alpinelinux.org/alpine/v3.24/main\nhttps://dl-cdn.alpinelinux.org/alpine/v3.24/community\n' > /etc/apk/repositories
r apk-add timeout 150 apk add -q openvpn openssl iproute2 nftables wireguard-tools wireguard-go python3 iputils tcpdump
mkdir -p /run/netns /dev/net /tmp/v; cd /tmp/v || exit
# --- the network
ip link add wan type bridge && ip link set wan up
k=1
for n in srv c1 c2; do
  ip netns add $n && ip link add w-$n type veth peer name wan0 netns $n && ip link set w-$n master wan up
  ip -n $n link set lo up; ip -n $n link set wan0 up; ip -n $n addr add 203.0.113.$k/24 dev wan0; k=$((k+1))
done
ip netns add lan; ip -n srv link add lan0 type veth peer name eth0 netns lan
ip -n srv link set lan0 up; ip -n srv addr add 192.168.50.1/24 dev lan0
ip -n lan link set lo up; ip -n lan link set eth0 up; ip -n lan addr add 192.168.50.10/24 dev eth0; ip -n lan route add default via 192.168.50.1
ip netns exec srv sh -c 'echo 1 > /proc/sys/net/ipv4/ip_forward'
r ends-see-each-other ip netns exec c1 ping -c 2 -W 2 203.0.113.1
ip -n srv -6 addr add fd00:113::1/64 dev wan0 nodad; ip -n c1 -6 addr add fd00:113::2/64 dev wan0 nodad
r first-packet-of-60000 ip netns exec c2 ping -c 1 -s 60000 -W 2 203.0.113.1
r first-packet-of-60000-ipv6 ip netns exec c1 ping -6 -c 1 -s 60000 -W 2 fd00:113::1
no lan-hidden ip netns exec c1 ping -c 1 -W 1 192.168.50.10
# --- certificates
q() { "$@" >> ssl.log 2>&1; }
q openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout ca.key -out ca.crt -days 30 -subj /CN=ca
for n in srv c1 c2; do
  u=clientAuth; [ $n = srv ] && u=serverAuth
  q openssl req -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout $n.key -out $n.csr -subj /CN=$n
  printf 'extendedKeyUsage=%s\nkeyUsage=digitalSignature\n' $u > ext
  q openssl x509 -req -in $n.csr -CA ca.crt -CAkey ca.key -CAcreateserial -days 30 -extfile ext -out $n.crt
done
r certificates openssl verify -CAfile ca.crt srv.crt c1.crt c2.crt
openvpn --genkey tls-crypt ta.key
head -c 20000000 /dev/urandom > blob; sum=$(md5sum < blob | cut -c1-32)
cat > web.py <<'EOP'
import http.server, socketserver, sys
class S(socketserver.ThreadingMixIn, http.server.HTTPServer): daemon_threads = True
class H(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a): pass
    def do_GET(self):
        if self.path == '/who':
            b = self.client_address[0].encode(); self.send_response(200); self.send_header('Content-Length', str(len(b))); self.end_headers(); self.wfile.write(b)
        else: super().do_GET()
S(('0.0.0.0', 80), H).serve_forever()
EOP
ip netns exec lan python3 web.py &
until_ web 30 ip netns exec lan wget -q -O /dev/null http://127.0.0.1/who
ovpn() { # PROTO
  p=$1; rm -f *.pid
  cs=$p; ss=$p; [ "$p" = tcp ] && { cs=tcp-client; ss=tcp-server; }
  ip netns exec srv openvpn --daemon --writepid srv.pid --log srv.log --proto $ss --port 1194 --dev tun0 --topology subnet --server 10.8.0.0 255.255.255.0 \
    --ca ca.crt --cert srv.crt --key srv.key --dh none --tls-crypt ta.key --client-to-client --keepalive 1 5 --persist-key --persist-tun \
    --push "route 192.168.50.0 255.255.255.0" --user nobody --group nobody
  for n in c1 c2; do
    ip netns exec $n openvpn --daemon --writepid $n.pid --log $n.log --client --proto $cs --remote 203.0.113.1 1194 --dev tun0 --nobind --connect-retry 1 2 \
      --ca ca.crt --cert $n.crt --key $n.key --remote-cert-tls server --tls-crypt ta.key --persist-key --persist-tun
  done
}
addr() { ip -n "$1" -4 -o addr show tun0 | sed 's/.*inet \([0-9.]*\).*/\1/'; }
get() { [ "$(ip netns exec "$1" timeout 60 wget -q -O - "http://$2/blob" | md5sum | cut -c1-32)" = "$sum" ]; }
both() { get c1 192.168.50.10 & a=$!; get c2 192.168.50.10 & b=$!; wait $a && wait $b; }
put() { ip netns exec c1 sh -c 'timeout 60 nc -l -p 9000 > got' & l=$!; sleep 0.5; ip netns exec c2 sh -c "timeout 60 nc -w 3 $(addr c1) 9000 < blob"; wait $l; [ "$(md5sum < got | cut -c1-32)" = "$sum" ]; }
who() { w=$(ip netns exec "$1" timeout 10 wget -q -O - http://192.168.50.10/who); echo "from $w, not $2"; [ "$w" = "$2" ]; }
for p in udp tcp; do
  ovpn $p
  until_ $p-up-c1 20 grep -q 'Initialization Sequence Completed' c1.log
  until_ $p-up-c2 20 grep -q 'Initialization Sequence Completed' c2.log
  r $p-server ip netns exec c1 ping -c 3 -i 0.2 -W 2 10.8.0.1
  r $p-lan-by-pushed-route ip netns exec c2 ping -c 3 -i 0.2 -W 2 192.168.50.10
  r $p-client-to-client ip netns exec c1 ping -c 3 -i 0.2 -W 2 "$(addr c2)"
  r $p-big-ping ip netns exec c1 ping -c 2 -s 4000 -W 2 192.168.50.10
  f $p-source-kept who c1 "$(addr c1)"
  t=$(date +%s); f $p-20MB get c1 192.168.50.10; echo "VP $p 20 MB in $(($(date +%s) - t)) s"
  f $p-both-at-once both
  f $p-client-to-client-20MB put
  no $p-encrypted sh -c 'timeout 4 ip netns exec srv tcpdump -l -A -i wan0 -c 200 2>/dev/null > cap & ip netns exec c1 wget -q -O - http://192.168.50.10/who >/dev/null; wait; grep -q "GET /who" cap'
  # the way out through the server, its address on it
  ip netns exec srv nft -f - <<'EON'
table ip vpn { chain post { type nat hook postrouting priority 100; ip saddr 10.8.0.0/24 oifname "lan0" masquerade
}
}
EON
  f $p-masqueraded who c2 192.168.50.1
  ip netns exec srv nft delete table ip vpn
  # the line cut for longer than keepalive allows, then back
  ip link set w-c1 down; sleep 9; ip link set w-c1 up
  until_ $p-back-after-a-cut 40 ip netns exec c1 ping -c 1 -W 1 192.168.50.10
  f $p-20MB-after get c1 192.168.50.10
  sleep 1; kill $(cat srv.pid c1.pid c2.pid); sleep 2        # (a FIN lost with the tunnel keeps its namespace for two minutes)
  no $p-gone sh -c 'pidof openvpn'
  no $p-tun-gone ip -n srv link show tun0
done
# --- wireguard-go
k=1
for n in srv c1 c2; do wg genkey > $n.wk; wg pubkey < $n.wk > $n.wp; done
for n in srv c1 c2; do
  ip netns exec $n wireguard-go wg0-$n > $n.wlog 2>&1 < /dev/null
  ip -n $n addr add 10.9.0.$k/24 dev wg0-$n; ip -n $n link set wg0-$n up; k=$((k+1))
done
r wg-set ip netns exec srv wg set wg0-srv listen-port 51820 private-key srv.wk peer "$(cat c1.wp)" allowed-ips 10.9.0.2/32 peer "$(cat c2.wp)" allowed-ips 10.9.0.3/32
for n in c1 c2; do
  ip netns exec $n wg set wg0-$n private-key $n.wk peer "$(cat srv.wp)" endpoint 203.0.113.1:51820 allowed-ips 10.9.0.0/24,192.168.50.0/24 persistent-keepalive 1
  ip -n $n route add 192.168.50.0/24 dev wg0-$n
done
until_ wg-up 10 ip netns exec c1 ping -c 1 -W 1 10.9.0.1
r wg-lan ip netns exec c2 ping -c 3 -i 0.2 -W 2 192.168.50.10
r wg-client-to-client ip netns exec c1 ping -c 3 -i 0.2 -W 2 10.9.0.3
f wg-20MB get c1 192.168.50.10
f wg-both-at-once both
ip -n c1 addr del 203.0.113.2/24 dev wan0; ip -n c1 addr add 203.0.113.77/24 dev wan0
until_ wg-roamed 10 ip netns exec c1 ping -c 1 -W 1 192.168.50.10
r wg-endpoint-followed sh -c 'ip netns exec srv wg show wg0-srv endpoints | grep -q 203.0.113.77'
for n in srv c1 c2 lan; do ip netns pids $n | xargs -r kill; done; sleep 1
for n in srv c1 c2 lan; do r netns-del-$n ip netns del $n; done
gone() { ! ip link show "$1"; }          # (a namespace's end is a kernel thread's work, on Linux too)
until_ veth-gone-with-them 5 gone w-c1
for f in srv.log c1.log; do echo "VP log $f:"; grep -iE 'error|warn|fail|cannot' $f | sort | uniq -c | head -8; done
dmesg | grep -iE 'panic|BUG|unimpl|leak' | head
echo VP done
