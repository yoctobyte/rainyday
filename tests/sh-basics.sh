#!/bin/ash
# Rainyday rung 4: busybox sh with fork, exec, pipes, substitution and wait.
echo "arith $((6*7))"
x=$(echo substituted)
echo "subst $x"
echo hello | sed s/hello/world/
ls /bin | sort | head -n 3
printf 'b\na\nc\n' | sort | uniq | wc -l
uname -s -n
( echo sub-shell; exit 3 )
echo "status $?"
false || echo "or-else ok"
for i in 1 2 3; do echo "loop $i"; done
cd /tmp && echo data > f && cat f && pwd
echo "pid $$ ppid $PPID"
echo SH-BASICS-DONE
