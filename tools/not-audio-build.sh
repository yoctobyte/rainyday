#!/usr/bin/env bash
# NOT's sound (ticket 0101) into OUTDIR: notaud.drv (not/drv/notaud.c: winmm's driver, a PE DLL) and not-audio
# (not/not-audio.c: its helper, static).
#   tools/not-audio-build.sh OUTDIR
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=$1
b=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-audio.XXXXXX")
trap 'rm -rf -- "$b"' EXIT
printf 'LIBRARY notaud.drv\nEXPORTS\nDriverProc\nwodMessage\nmxdMessage\nwidMessage\nauxMessage\n' > "$b/notaud.def"
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -shared -o "$out/notaud.drv" "$here/../not/drv/notaud.c" "$b/notaud.def" -lwinmm
${NOTCC:-gcc -O2 -Wall -static} -o "$out/not-audio" "$here/../not/not-audio.c"
