#!/usr/bin/env bash
# not-wl's keyboard on the host (tools/not-wl-keys-test.c): the host's layouts
# told NOT, each group's characters. Needs cc, xkbcomp, xkeyboard-config.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/not-wl-keys.XXXXXX")
trap 'rm -rf -- "${work:?}"' EXIT
cc -O2 -Wall -Wno-unused-function -I"$here/../not" -o "$work/t" "$here/not-wl-keys-test.c" || exit 1
"$work/t"
