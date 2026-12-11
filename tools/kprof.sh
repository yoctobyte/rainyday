#!/usr/bin/env bash
# tools/kprof.sh KERNEL.elf SAMPLES [N]: /proc/kprof's samples (kernel/kprof.c)
# as the N (default 30) functions with the most, with their share.
#   on the box: echo 1 > /proc/kprof; ...load...; echo 0 > /proc/kprof; cat /proc/kprof > s
set -euo pipefail
elf=$1 samples=$2 n=${3:-30}
total=$(wc -l < "$samples")
echo "kprof: $total samples"
sort "$samples" | uniq -c | awk '{ print $2, $1 }' > "${samples}.u"
cut -d' ' -f1 "${samples}.u" | sed 's/^/0x/' | addr2line -f -e "$elf" | paste - - | cut -f1 |
  paste -d' ' - "${samples}.u" | awk '{ c[$1] += $3 } END { for (f in c) print c[f], f }' | sort -rn | head -"$n" |
  awk -v t="$total" '{ printf "%6d %5.1f%%  %s\n", $1, 100 * $1 / t, $2 }'
rm -f "${samples}.u"
