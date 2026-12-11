#!/usr/bin/env bash
# drivers/gpu/kdeps.sh SRC OBJ: what kcc.sh SRC OBJ would read, as make
# dependencies in OBJ.d (the same flags, preprocessing only; srcs.sh)
here=$(cd "$(dirname "$0")" && pwd)
exec ${CC:-gcc} -M -MT "$2" -MF "$2.d" -O2 -fno-strict-aliasing -fno-common -Wno-pointer-sign -w $("$here/kflags.sh") $KCFLAGS "$1"
