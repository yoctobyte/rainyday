#!/usr/bin/env bash
# Are the Spectre v1 masks of kernel/uaccess.c (user_mask, 0163) in what the
# compiler makes of it? Once they were not: it knew the range check had
# passed, worked each mask out to be all ones and dropped it, and nothing
# showed. Looks at x86-64's code: one arithmetic shift by 63 a copy function.
#   tools/nospec-check.sh DIR-OF-CONFIG.H     (make -C kernel check-units runs it)
set -uo pipefail
[[ -f ${1:-}/config.h ]] || { echo "usage: tools/nospec-check.sh DIR-OF-CONFIG.H (kernel/build/gcc/include)"; exit 2; }
cd "$(dirname "$0")/../kernel" || exit 1
want=5
n=$("${CC:-gcc}" -std=gnu11 -O2 -ffreestanding -w -I"$1" -Iinclude -Iarch/x86_64/include -Iarch/x86_64 \
    -I../include/uapi -S -o - uaccess.c | grep -cE 'sar[q ].*63')
if [[ $n -lt $want ]]; then
  echo "uaccess.c: the compiler dropped the Spectre v1 masks ($n of $want there; 0163)"
  exit 1
fi
