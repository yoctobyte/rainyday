#!/usr/bin/env bash
# drivers/gpu/kcc.sh SRC OBJ: one kernel-side object (the Makefile's compiler:
# the flags stay quoted as kflags.sh gives them; KCFLAGS: more, for one file)
here=$(cd "$(dirname "$0")" && pwd)
exec ${CC:-gcc} -c -O2 -g -fno-strict-aliasing -fno-common -ftls-model=initial-exec -Wno-pointer-sign -w $("$here/kflags.sh") $KCFLAGS "$1" -o "$2"
