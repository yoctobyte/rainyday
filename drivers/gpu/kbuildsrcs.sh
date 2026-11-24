#!/usr/bin/env bash
# drivers/gpu/kbuildsrcs.sh DIR [CONFIG...]: the .c files a Linux driver's
# Kbuild in DIR builds (relative to DIR), its includes followed
# ("include $(src)/X/Kbuild"); NAME-y lines always, NAME-$(CONFIG_X) and
# "ifdef CONFIG_X" blocks only when X is one of the CONFIGs. For drivers
# drm-kmod does not carry (nouveau), from Linux's tree.
dir=$1; shift
walk() {
  local f=$1
  awk -v opts=" $* " '
    /^ifdef CONFIG_/ { o = $2; sub(/^CONFIG_/, "", o); skip = index(opts, " " o " ") == 0; next }
    /^(ifn?def|ifeq|ifneq)/ { skip = 1; next }
    /^else/ { skip = !skip; next }
    /^endif/ { skip = 0; next }
    skip { next }
    /^include \$\(src\)\// { p = $2; sub(/^\$\(src\)\//, "", p); print "INCLUDE " p; next }
    /^[a-z0-9_]+-(y|\$\(CONFIG_[A-Z0-9_]+\))[ \t]*[:+]?=/ {
      c = $1; if (c ~ /\$\(CONFIG_/) { sub(/.*\$\(CONFIG_/, "", c); sub(/\).*/, "", c); if (index(opts, " " c " ") == 0) next }
      for (i = 2; i <= NF; i++) if ($i ~ /\.o$/) { s = $i; sub(/\.o$/, ".c", s); print s }
    }
  ' "$f" | while read -r a b; do
    if [ "$a" = INCLUDE ]; then walk "$dir/$b" "${@:2}"; else echo "$a"; fi
  done
}
walk "$dir/Kbuild" "$@"
