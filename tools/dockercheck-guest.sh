#!/bin/sh
# Rainyday: Docker (tickets 0164, 0206), run in an Alpine guest on Rainyday, e.g.
#   (this file copied to ROOT/root/docker.sh)
#   SPACE=2500 WAIT=200 QEMU_EXTRA="-m 2048 -smp 4" CMDS="sh /root/docker.sh" tools/alpineboot.sh KERNEL.elf ROOT
# One "DK ok|FAIL name" line per check; needs the network (apk, and one
# image pulled from Docker's registry). The other image is this guest's own busybox.
r() { n=$1; shift; if out=$(timeout 60 "$@" 2>&1); then echo "DK ok $n"; else echo "DK FAIL $n: $(echo "$out" | tail -4 | tr '\n' ' ' | cut -c1-600)"; fi; }
is() { n=$1 want=$2; shift 2; out=$(timeout 60 "$@" 2>&1); if [ "$out" = "$want" ]; then echo "DK ok $n"; else echo "DK FAIL $n: $(echo "$out" | tail -4 | tr '\n' ' ' | cut -c1-600)"; fi; }
mount -t sysfs sysfs /sys 2>/dev/null
mkdir -p /sys/fs/cgroup /dev/shm; mount -t cgroup2 cgroup2 /sys/fs/cgroup 2>/dev/null
mountpoint -q /dev/shm || mount -t tmpfs -o mode=1777 shm /dev/shm
printf 'https://dl-cdn.alpinelinux.org/alpine/v3.24/main\nhttps://dl-cdn.alpinelinux.org/alpine/v3.24/community\n' > /etc/apk/repositories
r apk-add timeout 150 apk add -q docker iptables
dockerd > /tmp/dockerd.log 2>&1 &
for i in $(seq 1 30); do docker info >/dev/null 2>&1 && break; sleep 1; done
r daemon docker info
is storage-driver overlayfs docker info -f '{{.Driver}}'
mkdir -p /tmp/img/bin /tmp/img/lib && cp /bin/busybox /tmp/img/bin/ && cp /lib/ld-musl-x86_64.so.1 /tmp/img/lib/
for a in sh ip ping wget cat rm mkdir nc sleep grep mknod dd; do ln -s busybox /tmp/img/bin/$a; done
r import sh -c 'tar -C /tmp/img -c . | docker import - bb:1'
# --- running
is output hello docker run --rm --network none bb:1 /bin/sh -c 'echo hello'
is exit-status 7 sh -c 'docker run --rm bb:1 /bin/sh -c "exit 7"; echo $?'
r run-detached docker run -d --name k1 bb:1 /bin/sleep 100
is exec in-it docker exec k1 /bin/sh -c 'echo in-it'
is logs said sh -c 'docker run --name l1 bb:1 /bin/sh -c "echo said" >/dev/null; docker logs l1; docker rm l1 >/dev/null'
r device-refused docker run --rm --cap-add MKNOD bb:1 /bin/sh -c 'mknod /d b 7 0; ! cat /d'
is pids-limit 20 docker run --rm --pids-limit 20 bb:1 /bin/cat /sys/fs/cgroup/pids.max
is memory-limit 33554432 sh -c 'docker run --rm --memory 32m bb:1 /bin/cat /sys/fs/cgroup/memory.max 2>/dev/null'   # (it warns: no swap here)
is memory-fits 0 sh -c 'docker run --rm --memory 32m bb:1 /bin/dd if=/dev/zero of=/dev/null bs=16M count=2 2>/dev/null; echo $?'
is memory-killed 137 sh -c 'docker run --name m1 --memory 32m bb:1 /bin/dd if=/dev/zero of=/dev/null bs=64M count=2 2>/dev/null; echo $?'
is oom-told true sh -c 'docker inspect -f "{{.State.OOMKilled}}" m1; docker rm m1 >/dev/null'
r stats sh -c 'docker stats --no-stream --format "{{.MemUsage}}" k1 | grep -q "[1-9].*iB / "'
is cpus-limit '50000 100000' docker run --rm --cpus 0.5 bb:1 /bin/cat /sys/fs/cgroup/cpu.max
r cpu-shares sh -c 'w=$(docker run --rm --cpu-shares 512 bb:1 /bin/cat /sys/fs/cgroup/cpu.weight) && echo "weight $w" && [ "$w" -ge 1 ] && [ "$w" -lt 100 ]'
# --- the bridge network
r ping-gateway docker exec k1 /bin/ping -c 1 -W 3 172.17.0.1
r out-by-nat docker exec k1 /bin/wget -q -T 10 -O /dev/null http://dl-cdn.alpinelinux.org/alpine/latest-stable/releases/x86_64/latest-releases.yaml
r web docker run -d --name web -p 8080:80 bb:1 /bin/sh -c 'while :; do printf "HTTP/1.0 200 OK\r\n\r\nfrom-container\n" | nc -l -p 80; done'
sleep 1
is published-address from-container wget -q -T 5 -O - http://10.0.2.15:8080/; sleep 1
is published-localhost from-container wget -q -T 5 -O - http://127.0.0.1:8080/; sleep 1
is container-address from-container wget -q -T 5 -O - "http://$(docker inspect -f '{{.NetworkSettings.Networks.bridge.IPAddress}}' web)/"
is user-port-80 hi docker run --rm --user 1000 --cap-drop ALL bb:1 /bin/sh -c 'echo hi | nc -l -p 80 & sleep 1; nc 127.0.0.1 80 </dev/null'
is sysctl 100 docker run --rm --sysctl net.core.somaxconn=100 bb:1 /bin/cat /proc/sys/net/core/somaxconn
r network-create docker network create n9
r in-n9 docker run -d --name srv --network n9 bb:1 /bin/sleep 100
r by-name docker run --rm --network n9 bb:1 /bin/ping -c 1 -W 3 srv
r networks-apart docker run --rm --network n9 bb:1 /bin/sh -c '! ping -c 1 -W 1 172.17.0.2'
# --- images
mkdir -p /root/b; printf 'FROM bb:1\nRUN echo built > /made\nCMD ["/bin/cat","/made"]\n' > /root/b/Dockerfile
r build env DOCKER_BUILDKIT=0 docker build -t made:1 /root/b
is built-runs built docker run --rm made:1
r change docker exec k1 /bin/sh -c 'echo x > /x; rm /bin/wget'
r diff sh -c 'docker diff k1 | grep -q "^A /x" && docker diff k1 | grep -q "^D /bin/wget"'
r commit docker commit k1 com:1
is commit-runs x docker run --rm com:1 /bin/sh -c '[ ! -e /bin/wget ] && cat /x'
r pull docker pull -q alpine:3
r pulled-runs docker run --rm alpine:3 apk --version
# --- volumes, and the end
r volume-write docker run --rm -v vol:/v bb:1 /bin/sh -c 'echo kept > /v/f'
is volume-kept kept docker run --rm -v vol:/v:ro bb:1 /bin/cat /v/f
r volume-read-only docker run --rm -v vol:/v:ro bb:1 /bin/sh -c '! echo no > /v/f'
r stop docker stop -t 2 k1 web srv
r rm docker rm k1 web srv
r network-rm docker network rm n9
r prune docker system prune -af --volumes
is none-left 0 sh -c 'docker ps -aq | wc -l'
r overlay-gone sh -c '! grep " overlay " /proc/mounts'
grep -a 'level=error\|level=fatal' /tmp/dockerd.log | cut -c1-300 | sort -u -t= -k4 | head -8
