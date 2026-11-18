#!/bin/sh
: "${R:?R: the work directory (netbsd/, buildrump.sh/, gccbuild/, scripts/, shim/)}"
# usage: pass.sh NAME [LAYER]  (shim/gcc-predef.h + LAYER (default shim/layer-none.h: layer.h undefines va_start and breaks rumpuser.c); PXXEXTRA adds flags)
out=$R/pxx-$1
layer=${2:-$R/shim/layer-none.h}
python3 -I $R/scripts/pxxcc.py $R/gccbuild/cc-commands.log $out --freestanding --system-libs -include $R/shim/gcc-predef.h -include $layer $PXXEXTRA > /dev/null
awk -F'\t' '{print $2}' $out/results.tsv | sort | uniq -c
awk -F'\t' '$2!=0{print $3}' $out/results.tsv | sed "s#$R#\$R#g; s/pascal26:[0-9]*/pascal26:N/" | cut -c1-230 | sort | uniq -c | sort -rn | head -60
