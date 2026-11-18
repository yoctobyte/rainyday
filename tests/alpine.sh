#!/bin/sh
# Rainyday: Alpine Linux's own dynamically linked (musl) userland.
echo "alpine $(cat /etc/alpine-release) on $(uname -sr)"
ls /bin | wc -l
echo hello | sed 's/hello/sed works/'
busybox --list | wc -l
cd /tmp && echo data > f && sha256sum f
ps
seq 1 5 | awk '{s+=$1} END {print "awk sum", s}'
sleep 0.2 && echo slept
# AF_UNIX: syslogd listens on /dev/log (datagrams), logger writes to it
syslogd -n -O /tmp/messages &
sleep 0.3
logger -t unixtest "through /dev/log"
sleep 0.3
grep -c "unixtest: through /dev/log" /tmp/messages
kill %1
# a stream socket: nc -lU, then nc -U into it
if nc -h 2>&1 | grep -q -- -U; then
  nc -lU /tmp/s.sock > /tmp/got &
  sleep 0.3
  echo "unix stream ok" | nc -U /tmp/s.sock
  sleep 0.3; cat /tmp/got
fi
# a named pipe: the writer waits for the reader
mkfifo /tmp/ff && ls -l /tmp/ff | cut -c1
echo "through a fifo" > /tmp/ff &
cat /tmp/ff
wait
echo ALPINE-DONE
