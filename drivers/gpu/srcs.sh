#!/usr/bin/env bash
# drivers/gpu/srcs.sh OUT.tar.gz BINARY...: the complete source of the
# drmhost binaries named (ticket 0088): every file of the upstream trees
# (drm-kmod, freebsd-src, linux-6.14 under GPUREF) their objects were
# compiled from or included, found by preprocessing each object's compile
# as the Makefile gives it (kdeps.sh); the headers FreeBSD's build
# generates (gen/); the patched copies the build compiles (build/*src/).
# drivers/gpu itself (Makefile, patches, our own code) is in Rainyday's
# source archive. The compiler's own headers are not taken.
# JOBS= parallel preprocessing (default 2).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=$(realpath -m "$1"); shift
ref=$(realpath "${GPUREF:-$HOME/gpu-ref}")
gen=$(realpath -m "${TMPDIR:-/tmp}/rainyday-gpu-arch")
cd "$here"
work=$(mktemp -d); trap 'chmod -R u+rwX "${work:?}"; rm -rf -- "${work:?}"' EXIT
for b in "$@"; do
  make -n -B "build/${b##*/}"
done > "$work/cmds" 2>/dev/null
grep -F './kcc.sh' "$work/cmds" | sed 's#\./kcc\.sh#./kdeps.sh#' | sort -u > "$work/deps"
echo "srcs.sh: $(wc -l < "$work/deps") objects to scan"
tr '\n' '\0' < "$work/deps" | xargs -0 -P "${JOBS:-2}" -n 1 bash -c >/dev/null
# every object's dependency file: the paths, resolved
grep -F './kdeps.sh' "$work/deps" | sed 's/.*\.\/kdeps\.sh [^ ]* \([^ ]*\).*/\1.d/' | sort -u |
  xargs cat | sed 's/^[^:]*://; s/\\$//' | tr ' ' '\n' | grep -v '^$' | sort -u |
  xargs realpath -e 2>/dev/null | sort -u > "$work/files"
mkdir "$work/t"
n=0
while read -r f; do
  case $f in
    "$ref"/*) d="${f#"$ref"/}" ;;
    "$gen"/*) d="generated/${f#"$gen"/}" ;;
    "$here"/build/*) d="drivers-gpu-build/${f#"$here"/build/}" ;;
    *) continue ;;                      # (drivers/gpu's own: Rainyday's archive; the compiler's)
  esac
  mkdir -p "$work/t/$(dirname "$d")"; cp "$f" "$work/t/$d"; n=$((n + 1))
done < "$work/files"
# the patched copies' originals (the build copies them, then patches)
grep '^cp ' "$work/cmds" | sed 's/^cp /echo /' | bash | awk '{ print $1 }' | sort -u | while read -r f; do
  f=$(realpath -e "$f") || continue
  [[ $f == "$ref"/* ]] || continue
  d=${f#"$ref"/}; mkdir -p "$work/t/$(dirname "$d")"; cp "$f" "$work/t/$d"
done
for r in drm-kmod freebsd-src linux-6.14; do
  printf '%s %s\n' "$r" "$(git -C "$ref/$r" rev-parse HEAD 2>/dev/null || echo '?')"
done > "$work/t/COMMITS"
cat > "$work/t/README" <<'R'
The complete source of the drmhost display drivers on this image: the files
of FreeBSD's drm-kmod, FreeBSD's source and Linux that their objects were
compiled from or included (each tree's path kept; COMMITS: the commits),
the headers FreeBSD's build generates (generated/), and the copies the build
patches before compiling (drivers-gpu-build/). How they are built, and our
patches and own code: drivers/gpu in /usr/src/rainyday.tar.gz.
R
tar -C "$work/t" --owner=0 --group=0 --sort=name -czf "$out" .
echo "srcs.sh: $n files, $(du -h "$out" | cut -f1) in $out"
