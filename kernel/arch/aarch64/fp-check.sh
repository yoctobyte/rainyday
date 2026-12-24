#!/bin/sh
# No C file's code may load an FP/SIMD register: a program's are in them, and
# the kernel does not save them on entry (user/simdkeeptest.c). For a compiler
# without -mgeneral-regs-only. Stores do no harm (a variadic function's entry).
#   fp-check.sh OBJECT...
dump=$(command -v llvm-objdump || command -v llvm-objdump-21 || command -v aarch64-linux-gnu-objdump) || { echo "fp-check: no objdump"; exit 1; }
bad=0
for o; do
    n=$("$dump" -d --no-show-raw-insn "$o" | awk -F'\t' '
        NF < 3 || $1 !~ /^ *[0-9a-f]+:/ { next }
        $(NF - 1) !~ /^(ld[pr]|ldur|ld[1-4]|fmov|movi|dup|cnt|[su]cvtf|f(add|sub|mul|div))$/ { next }   # (pxx has data among the code)
        $NF ~ /^[{]? *[bhsdqv][0-9]+[,. ]/ { n++ }
        END { print n + 0 }')
    [ "$n" = 0 ] || { echo "fp-check: $o: $n instructions write FP registers"; bad=1; }
done
exit $bad
