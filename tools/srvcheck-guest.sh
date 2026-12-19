#!/bin/sh
# Rainyday as a server (ticket 0164): run in an Alpine guest on Rainyday, e.g.
#   CMDS="sh /root/srv.sh" tools/alpineboot.sh KERNEL.elf ROOT  (this file copied to ROOT/root/srv.sh)
# One "SRV ok|FAIL name" line per check; needs the network (apk, pip).
# Rainyday as a server: what via runs, tried on Alpine. One line per check: SRV ok|FAIL name [detail]
r() { n=$1; shift; if out=$(timeout 180 "$@" 2>&1); then echo "SRV ok $n"; else echo "SRV FAIL $n: $(echo "$out" | tail -3 | tr '\n' ' ')"; fi; }
export L=/var/log/srv; mkdir -p $L /srv/www /dev/shm; mountpoint -q /dev/shm || mount -t tmpfs -o mode=1777 shm /dev/shm
printf 'https://dl-cdn.alpinelinux.org/alpine/v3.24/main\nhttps://dl-cdn.alpinelinux.org/alpine/v3.24/community\n' > /etc/apk/repositories
r apk-add apk add -q nginx python3 py3-pip openssl curl iproute2 nftables iptables wireguard-tools wireguard-go openvpn tailscale socat sqlite
# --- nginx: static, TLS, reverse proxy to python
echo hello-static > /srv/www/index.html
dd if=/dev/urandom of=/srv/www/big bs=1M count=8 2>/dev/null
openssl req -x509 -newkey ed25519 -nodes -keyout /etc/nginx/k.pem -out /etc/nginx/c.pem -days 2 -subj /CN=t 2>/dev/null
cat > /etc/nginx/http.d/default.conf <<'C'
server { listen 80; listen 443 ssl; http2 on; ssl_certificate c.pem; ssl_certificate_key k.pem;
  root /srv/www; sendfile on; location /app/ { proxy_pass http://127.0.0.1:8000/; }
  location /auth/ { auth_basic x; auth_basic_user_file htpasswd; } }
C
echo "u:$(openssl passwd -apr1 p)" > /etc/nginx/htpasswd
r nginx-t nginx -t
r nginx-start nginx
sleep 1
ps -o pid,stat,args | grep -E '[n]ginx'
echo "--- plain curl"; timeout 15 curl -m 10 -sv http://127.0.0.1/ 2>&1 | tail -8
echo "--- busybox wget"; timeout 15 wget -qO- http://127.0.0.1/ 2>&1 | tail -3
echo "--- nginx error.log"; tail -20 /var/log/nginx/error.log
cat /proc/net/tcp 2>/dev/null | head; netstat -tln 2>/dev/null | head
r nginx-static sh -c 'curl -m 10 -sf http://127.0.0.1/ | grep -q hello-static'
r nginx-tls sh -c 'curl -m 10 -sfk https://127.0.0.1/ | grep -q hello-static'
r nginx-http2 sh -c 'curl -m 10 -sfk --http2 -o /dev/null -w "%{http_version}" https://127.0.0.1/ | grep -q 2'
r nginx-sendfile-8M sh -c 'curl -m 10 -sf http://127.0.0.1/big | cmp - /srv/www/big'
r nginx-auth sh -c 'test "$(curl -m 10 -s -o /dev/null -w %{http_code} http://127.0.0.1/auth/)" = 401 && test "$(curl -m 10 -s -o /dev/null -w %{http_code} -u u:p http://127.0.0.1/auth/)" = 404'
r nginx-reload nginx -s reload
# --- firewall
r nft-table sh -c 'nft add table inet f && nft add chain inet f in "{ type filter hook input priority 0; }" && nft add rule inet f in tcp dport 9999 drop && nft list ruleset | grep -q 9999'
r iptables-nft sh -c 'iptables -A INPUT -p tcp --dport 9998 -j REJECT && iptables -S | grep -q 9998'
r ip6tables sh -c 'ip6tables -S >/dev/null'
socat TCP-LISTEN:9999 /dev/null >/dev/null 2>&1 </dev/null &
sleep 1
r nft-drop-works sh -c '! curl -s -m 3 http://127.0.0.1:9999/'
# --- VPN
r ipv6-socket python3 -c "import socket; socket.socket(socket.AF_INET6)"
r iptables-legacy sh -c "iptables-legacy -S >/dev/null"
r tun-dev test -c /dev/net/tun
r wg-kernel-absent sh -c '! ip link add wgk type wireguard 2>/dev/null'
wg genkey > /tmp/a; wg pubkey < /tmp/a > /tmp/A; wg genkey > /tmp/b; wg pubkey < /tmp/b > /tmp/B
r wg-go-up sh -c 'wireguard-go wg0 >$L/wg0 2>&1 </dev/null && wireguard-go wg1 >$L/wg1 2>&1 </dev/null'
r wg-conf sh -c 'wg set wg0 listen-port 51820 private-key /tmp/a peer $(cat /tmp/B) endpoint 127.0.0.1:51821 allowed-ips 10.9.0.2/32 persistent-keepalive 1 &&
  wg set wg1 listen-port 51821 private-key /tmp/b peer $(cat /tmp/A) endpoint 127.0.0.1:51820 allowed-ips 10.9.0.1/32 persistent-keepalive 1 &&
  ip addr add 10.9.0.1/24 dev wg0 && ip addr add 10.9.0.2/24 dev wg1 && ip link set wg0 up && ip link set wg1 up'
sleep 6
r wg-handshake sh -c 'wg show wg0 latest-handshakes | awk "{n++; if (\$2>0) ok=1} END {exit !(n && ok)}"'
r wg-transfer sh -c 'wg show wg0 transfer | awk "{n++; if (\$2>0 && \$3>0) ok=1} END {exit !(n && ok)}"'
openvpn --genkey secret /tmp/ovpn.key 2>/dev/null
openvpn --dev tun8 --ifconfig 10.8.0.1 10.8.0.2 --secret /tmp/ovpn.key --lport 1194 --rport 1195 --remote 127.0.0.1 --cipher AES-256-CBC --allow-deprecated-insecure-static-crypto --daemon --log $L/ov1 </dev/null >/dev/null 2>&1
openvpn --dev tun9 --ifconfig 10.8.0.2 10.8.0.1 --secret /tmp/ovpn.key --lport 1195 --rport 1194 --remote 127.0.0.1 --cipher AES-256-CBC --allow-deprecated-insecure-static-crypto --daemon --log $L/ov2 </dev/null >/dev/null 2>&1
sleep 15
r openvpn-p2p sh -c "grep -q 'Initialization Sequence Completed' $L/ov1 && grep -q 'Initialization Sequence Completed' $L/ov2"
tailscaled --no-logs-no-support --state=mem: --tun=tailscale0 --socket=/tmp/ts.sock >$L/tsd 2>&1 </dev/null &
sleep 6
r tailscaled-tun sh -c 'ip link show tailscale0'
r tailscale-status sh -c 'tailscale --socket=/tmp/ts.sock status 2>&1 | grep -qiE "logged out|needslogin|log in"'
tailscaled --no-logs-no-support --state=mem: --tun=userspace-networking --socket=/tmp/ts2.sock --port 41642 >$L/tsd2 2>&1 </dev/null &
sleep 4
r tailscaled-userspace sh -c 'tailscale --socket=/tmp/ts2.sock status 2>&1 | grep -qiE "logged out|needslogin|log in"'
# --- python
r py-stdlib python3 -c 'import sqlite3,ssl,asyncio,threading,multiprocessing,subprocess,json,hashlib,zlib,socket,selectors
c=sqlite3.connect("/tmp/t.db"); c.execute("create table t(x)"); c.executemany("insert into t values(?)",[(i,) for i in range(10000)]); c.commit(); assert c.execute("select sum(x) from t").fetchone()[0]==49995000
async def m(): await asyncio.sleep(0.01); return 7
assert asyncio.run(m())==7
with multiprocessing.Pool(2) as p: assert p.map(abs,[-1,-2])==[1,2]
assert subprocess.run(["true"]).returncode==0
print(ssl.OPENSSL_VERSION)'
r py-venv-pip sh -c 'python3 -m venv /opt/v && /opt/v/bin/pip install -q flask gunicorn'
cat > /opt/app.py <<'P'
from flask import Flask
a = Flask(__name__)
@a.route("/")
def i(): return "hello-flask"
P
(cd /opt && /opt/v/bin/gunicorn -w 2 -b 127.0.0.1:8000 --daemon --error-logfile $L/gunicorn app:a </dev/null >/dev/null 2>&1)
sleep 3
r gunicorn-behind-nginx sh -c 'curl -m 10 -sf http://127.0.0.1/app/ | grep -q hello-flask'
r gunicorn-50-requests sh -c 'for i in $(seq 50); do curl -m 10 -sf http://127.0.0.1/app/ >/dev/null || exit 1; done'
python3 -m http.server 8001 -d /srv/www >/dev/null 2>&1 </dev/null &
sleep 15
r py-threaded-server sh -c 'curl -m 10 -sf http://127.0.0.1:8001/ | grep -q hello-static'
socat TCP-LISTEN:8090,fork,reuseaddr TCP:127.0.0.1:80 >/dev/null 2>&1 </dev/null &
sleep 1
r socat-proxy sh -c 'curl -m 10 -sf http://127.0.0.1:8090/ | grep -q hello-static'
r outbound-https sh -c 'curl -m 10 -sfI https://dl-cdn.alpinelinux.org/ >/dev/null'
for f in $L/*; do echo "== $f"; tail -5 $f; done
echo "SRV-END"
