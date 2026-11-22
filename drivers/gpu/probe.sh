#!/usr/bin/env bash
# drivers/gpu/probe.sh FILE.c: one file compiled on the kernel side, syntax
# only (COMPILE="-c ...": an object), its first errors (MAXERR=, 0: all).
here=$(cd "$(dirname "$0")" && pwd)
exec gcc ${COMPILE:--fsyntax-only} $("$here/kflags.sh") -fmax-errors=${MAXERR:-15} "$@"
