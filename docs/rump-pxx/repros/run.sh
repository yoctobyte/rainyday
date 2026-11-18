#!/bin/sh
# Compile every repro with gcc (reference) and pxx; print first pxx diagnostic.
# g* = refused by pxx, s* = accepted but wrong/ignored (see CHECK in the file).
PXX=${PXX:-$HOME/pxx-gbx/compiler/pascal26}
cd "$(dirname "$0")"
mkdir -p out
for f in g*.c s*.c; do
  b=${f%.c}
  if gcc -std=gnu11 -O2 -c -o out/$b.gcc.o $f 2>out/$b.gcc.txt; then g=ok; else g=FAIL; fi
  fl="--emit-obj --system-libs"
  case $b in g03*) fl="--emit-obj -nostdinc";; g11*) fl="--emit-obj";; g19*|g20*|g25*) fl="--emit-obj --freestanding --system-libs";; g22*|g2[6-9]*|g3[0-9]*) fl="--emit-obj --freestanding --system-libs -nostdinc";; esac
  if $PXX $fl $f out/$b.pxx.o >out/$b.pxx.txt 2>&1; then p=ok; else p=FAIL; fi
  printf '%-34s gcc=%-4s pxx=%-4s %s\n' $b $g $p "$(grep -v -E '^(ok:|function-sections)' out/$b.pxx.txt | head -1 | cut -c1-150)"
done
