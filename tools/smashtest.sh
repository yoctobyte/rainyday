#!/usr/bin/env bash
# Rainyday: the kernel's last-ditch protections (ticket 0030), each in a
# boot of its own (each ends it):
#   smashtest  the kernel overflows a stack buffer: a gcc kernel panics
#              "stack smashed"; a pxx kernel (no protector yet) says ENODEV
#   dftest     a double fault: a panic "double fault" on its IST stack,
#              not a silent reset
#   tools/smashtest.sh KERNEL.elf      prints "smashtest: PASS" or FAIL
here=$(cd "$(dirname "$0")" && pwd)
ok=1
out=$("$here/units.sh" "$1" smashtest 2>&1)
if ! grep -q "stack smashed" <<< "$out" && ! grep -q "smashtest: ok (no stack protector" <<< "$out"; then
    echo "$out" | tail -5; echo "smashtest: the overflow was not caught"; ok=0
fi
out=$("$here/units.sh" "$1" dftest 2>&1)
if ! grep -q "panic: double fault" <<< "$out"; then
    echo "$out" | tail -5; echo "smashtest: the double fault was not reported"; ok=0
fi
[[ $ok == 1 ]] && echo "smashtest: PASS" || echo "smashtest: FAIL"
