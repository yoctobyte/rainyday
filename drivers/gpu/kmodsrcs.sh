#!/usr/bin/env bash
# drivers/gpu/kmodsrcs.sh MAKEFILE [OPTION...]: the .c files a drm-kmod
# module Makefile's SRCS names (SRCS= and every SRCS+=), those under
# ".if !empty(KCONFIG:MX)" only when X is one of the OPTIONs
mk=$1; shift
awk -v opts=" $* " '
/^\.if !empty\(KCONFIG:M/ { o = $0; sub(/.*KCONFIG:M/, "", o); sub(/\).*/, "", o); skip = index(opts, " " o " ") == 0; next }
/^\.if/ { skip = 1; next }
/^\.else/ { skip = !skip; next }
/^\.endif/ { skip = 0; next }
/^SRCS\+?=/ { on = 1 }
on && !skip { for (i = 1; i <= NF; i++) if ($i ~ /\.c$/) print $i }
on && !/\\$/ { on = 0 }
' "$mk"
