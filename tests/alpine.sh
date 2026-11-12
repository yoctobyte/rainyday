#!/bin/sh
# Gibux: Alpine Linux's own dynamically linked (musl) userland.
echo "alpine $(cat /etc/alpine-release) on $(uname -sr)"
ls /bin | wc -l
echo hello | sed 's/hello/sed works/'
busybox --list | wc -l
cd /tmp && echo data > f && sha256sum f
ps
seq 1 5 | awk '{s+=$1} END {print "awk sum", s}'
sleep 0.2 && echo slept
echo ALPINE-DONE
