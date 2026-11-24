#!/usr/bin/env bash
# drivers/gpu/kmodpaths.sh MAKEFILE path|inc|src [OPTION...]: a drm-kmod
# module Makefile's source directories (.PATH, with the directory lists it
# names under ".if !empty(KCONFIG:MX)" only when X is an OPTION), its
# include directories (CFLAGS+= -I...), or its sources (kmodsrcs.sh's)
# each where .PATH finds it first, as full paths. ${SRCDIR}, ${DRM} and
# ${.CURDIR:H:H} as that Makefile sets them; ${SYSDIR}'s are left out (the
# kernel side has FreeBSD's already).
mk=$1 what=$2; shift 2
if [ "$what" = src ]; then
  mapfile -t dirs < <("$0" "$mk" path "$@")
  for f in $("$(dirname "$0")/kmodsrcs.sh" "$mk" "$@"); do
    for d in "${dirs[@]}"; do [ -f "$d/$f" ] && { echo "$d/$f"; break; }; done
  done
  exit 0
fi
top=$(cd "$(dirname "$mk")/../.." && pwd)
awk -v opts=" $* " -v what="$what" -v top="$top" '
function expand(s) {
  gsub(/\$\{\.CURDIR:H:H\}/, top, s)
  gsub(/\$\{SRCDIR:H:H\}/, top "/drivers/gpu", s)
  gsub(/\$\{SRCDIR\}/, srcdir, s)
  gsub(/\$\{DRM\}/, top "/drivers/gpu/drm", s)
  return s
}
/^SRCDIR=/ { srcdir = $2; sub(/\$\{\.CURDIR:H:H\}/, top, srcdir) }
/^\.if !empty\(KCONFIG:M/ { o = $0; sub(/.*KCONFIG:M/, "", o); sub(/\).*/, "", o); skip = index(opts, " " o " ") == 0; next }
/^\.if/ { skip = 1; next }
/^\.else/ { skip = !skip; next }
/^\.endif/ { skip = 0; next }
/^[_a-z]+=/ { v = $0; sub(/=.*/, "", v); cur = v; sub(/^[^=]*=/, ""); if (!skip) lists[cur] = 1 }
/^\.PATH:/ { cur = ".PATH"; sub(/^\.PATH:/, "") }
cur != "" && !skip {
  for (i = 1; i <= NF; i++) if ($i != "\\") {
    if ($i ~ /^\$\{_[a-z]+\}$/) { n = substr($i, 3, length($i) - 3); for (k = 1; k <= cnt[n]; k++) add(cur, item[n, k]) }
    else add(cur, expand($i))
  }
}
cur != "" && !/\\$/ { cur = "" }
/^CFLAGS\+=[ \t]*-I/ && !skip { d = $2; sub(/^-I/, "", d); if (d !~ /SYSDIR/) inc[++ni] = expand(d) }
function add(l, x) { item[l, ++cnt[l]] = x }
END {
  if (what == "path") for (k = 1; k <= cnt[".PATH"]; k++) print item[".PATH", k]
  else for (k = 1; k <= ni; k++) print inc[k]
}
' "$mk"
