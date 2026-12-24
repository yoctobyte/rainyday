#!/bin/sh
# Rainyday: docker compose with real images (ticket 0164): nginx in front of a
# Node program that keeps rows in PostgreSQL and a counter in Redis. In an
# Alpine guest on Rainyday, as dockercheck-guest.sh; the images are pulled, or
# loaded from /root/images/*.tar if they are there (docker save's, or OCI
# layouts). One "CC ok|FAIL name" line a check. LONG=n: seconds of load (60).
r() { n=$1; shift; if out=$(timeout ${T:-90} "$@" 2>&1); then echo "CC ok $n"; else echo "CC FAIL $n: $(echo "$out" | tail -6 | tr '\n' ' ' | cut -c1-900)"; fi; }
is() { n=$1 want=$2; shift 2; out=$(timeout ${T:-90} "$@" 2>&1); if [ "$out" = "$want" ]; then echo "CC ok $n"; else echo "CC FAIL $n: $(echo "$out" | tail -6 | tr '\n' ' ' | cut -c1-900)"; fi; }
mount -t sysfs sysfs /sys 2>/dev/null
mkdir -p /sys/fs/cgroup /dev/shm; mount -t cgroup2 cgroup2 /sys/fs/cgroup 2>/dev/null
mountpoint -q /dev/shm || mount -t tmpfs -o mode=1777 shm /dev/shm
printf 'https://dl-cdn.alpinelinux.org/alpine/v3.24/main\nhttps://dl-cdn.alpinelinux.org/alpine/v3.24/community\n' > /etc/apk/repositories
T=200 r apk-add apk add -q docker iptables docker-cli-compose docker-cli-buildx
dockerd > /tmp/dockerd.log 2>&1 &
for i in $(seq 1 30); do docker info >/dev/null 2>&1 && break; sleep 1; done
for t in /root/images/*.tar; do [ -f "$t" ] && T=200 r "load $(basename "$t")" docker load -i "$t"; done
mkdir -p /srv/shop/app && cd /srv/shop || exit 1
cat > compose.yaml <<'Y'
services:
  db:
    image: postgres:17-alpine
    environment: { POSTGRES_PASSWORD: test, POSTGRES_DB: shop }
    volumes: [ "data:/var/lib/postgresql/data" ]
    healthcheck: { test: [ "CMD-SHELL", "pg_isready -U postgres -d shop" ], interval: 2s, timeout: 5s, retries: 30 }
    restart: unless-stopped
  cache:
    image: redis:8-alpine
    command: [ redis-server, --appendonly, "yes" ]
    volumes: [ "cache:/data" ]
    healthcheck: { test: [ "CMD", "redis-cli", "ping" ], interval: 2s, retries: 15 }
    restart: unless-stopped
  app:
    build: app
    environment: { PGHOST: db, PGUSER: postgres, PGPASSWORD: test, PGDATABASE: shop }
    depends_on: { db: { condition: service_healthy }, cache: { condition: service_healthy } }
    healthcheck: { test: [ "CMD", "wget", "-qO", "/dev/null", "http://127.0.0.1:3000/health" ], interval: 2s, retries: 15 }
    mem_limit: 256m
    cpus: 1.5
    restart: unless-stopped
  web:
    image: nginx:alpine
    volumes: [ "./site.conf:/etc/nginx/conf.d/default.conf:ro" ]
    ports: [ "8080:80" ]
    depends_on: { app: { condition: service_healthy } }
    healthcheck: { test: [ "CMD", "wget", "-qO", "/dev/null", "http://127.0.0.1/health" ], interval: 2s, retries: 15 }   # (--wait: until it listens)
    restart: unless-stopped
volumes: { data: {}, cache: {} }
Y
cat > site.conf <<'Y'
server { listen 80; location / { resolver 127.0.0.11 valid=2s; set $up http://app:3000; proxy_pass $up; } }
Y
cat > app/Dockerfile <<'Y'
FROM node:22-alpine
WORKDIR /app
RUN npm init -y >/dev/null && npm install --no-audit --no-fund pg redis
COPY server.js .
USER node
CMD [ "node", "server.js" ]
Y
cat > app/server.js <<'Y'
const http = require('http'), { Pool } = require('pg'), { createClient } = require('redis');
const db = new Pool({ max: 8 }), cache = createClient({ url: 'redis://cache:6379' });
db.on('error', e => console.log('db:', e.message)); cache.on('error', e => console.log('cache:', e.message));
http.createServer(async (q, a) => {
  try {
    if (q.url == '/health') { await db.query('SELECT 1'); return a.end('ok'); }
    if (q.url == '/quit') { a.end('bye\n'); return setTimeout(() => process.exit(3), 50); }
    if (q.url == '/count') return a.end((await db.query('SELECT count(*) n FROM hits')).rows[0].n + '\n');
    const n = await cache.incr('hits');
    await db.query('INSERT INTO hits(n) VALUES($1)', [n]);
    a.end('hit ' + n + '\n');
  } catch (e) { a.statusCode = 500; a.end(e.message + '\n'); }
}).listen(3000, async () => { await cache.connect(); await db.query('CREATE TABLE IF NOT EXISTS hits(n int, at timestamptz DEFAULT now())'); console.log('up'); });
process.on('SIGTERM', () => process.exit(0));
Y
mkdir -p /srv/bin; PATH=/srv/bin:$PATH
printf '#!/bin/sh\nexec wget -q -T 10 -O - "http://127.0.0.1:8080$1"\n' > /srv/bin/get
printf '#!/bin/sh\nfor i in $(seq 1 60); do get /health >/dev/null 2>&1 && exit 0; sleep 1; done; exit 1\n' > /srv/bin/wait-for
printf '#!/bin/sh\nfor i in $(seq 1 $1); do get / >/dev/null || exit 1; done\n' > /srv/bin/hits
chmod +x /srv/bin/*
T=250 r build docker compose --progress plain build
T=200 r up docker compose up -d --wait
is first-hit 'hit 1' get /
r hits hits 50
is rows 51 get /count
is psql 51 docker compose exec -T db psql -U postgres -At shop -c 'SELECT count(*) FROM hits'
is redis 51 docker compose exec -T cache redis-cli get hits
is not-root node docker compose exec -T app id -un
is names 4 sh -c 'docker compose ps -q | wc -l'
r logs sh -c 'docker compose logs app | grep -q up'
r top sh -c 'docker compose top db | grep -q checkpointer'
r stats sh -c 'docker stats --no-stream | grep -q shop-app'
# --- restarts
T=120 r restart-db docker compose restart db
r after-db wait-for
is rows-kept 51 get /count
get /quit >/dev/null; sleep 1
r app-comes-back wait-for
is restarted 1 sh -c 'docker inspect -f "{{.RestartCount}}" shop-app-1'
docker compose kill -s KILL db >/dev/null 2>&1; docker compose start db >/dev/null 2>&1
r after-crash wait-for
is recovered 51 get /count
T=120 r down docker compose down
T=200 r up-again docker compose up -d --wait
is volumes-kept 51 get /count
is counter-kept 'hit 52' get /
# --- load
free=$(awk '/MemAvailable/ { print $2 }' /proc/meminfo)
r pgbench-init docker compose exec -T db pgbench -q -i -s 2 -U postgres shop
out=$(docker compose exec -T db pgbench -c 8 -j 2 -T "${LONG:-60}" -U postgres shop 2>&1)
echo "CC $(echo "$out" | grep -q 'number of failed transactions: 0 ' && echo ok || echo FAIL) pgbench: $(echo "$out" | grep -E 'tps|failed|rror' | tr '\n' ' ' | cut -c1-500)"
is balances 1 docker compose exec -T db psql -U postgres -At shop -c 'SELECT ((SELECT sum(abalance) FROM pgbench_accounts) = (SELECT sum(delta) FROM pgbench_history))::int'
echo "CC redis: $(docker compose exec -T cache redis-benchmark -q -n 50000 -t set,get 2>&1 | tr '\r' '\n' | grep 'requests per' | tr '\n' ' ')"
end=$(($(date +%s) + ${LONG:-60})); n=0 e=0
while [ "$(date +%s)" -lt $end ]; do get / >/dev/null || e=$((e + 1)); n=$((n + 1)); done
echo "CC $([ $e = 0 ] && echo ok || echo FAIL) web-load: $n requests, $e failed"
echo "CC memory: available before $free kB, after $(awk '/MemAvailable/ { print $2 }' /proc/meminfo) kB"
is all-up 4 sh -c 'docker compose ps --status running -q | wc -l'
T=120 r down-v docker compose down -v
is volumes-gone 0 sh -c 'docker volume ls -q | wc -l'
is nothing-left 0 sh -c 'docker ps -aq | wc -l'
grep -iE 'level=(error|fatal)|panic' /tmp/dockerd.log | cut -c1-400 | tail -5
echo CC-DONE
