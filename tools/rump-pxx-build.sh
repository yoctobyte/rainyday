#!/usr/bin/env bash
# drivers/rumpnic with its rump kernel (NetBSD's wm, re, pcn, ... and the
# kernel under them) compiled by pxx (ticket 0050):
#   tools/rump-pxx-build.sh TREE OUT
# TREE: a gcc rump build (tools/rump-build.sh TREE), read only: its
# cc-commands.log, sources, archives and headers. OUT afterwards:
#   pass/        every compile of TREE's log replayed through pxx
#                (tools/rump-pxx/pxxcc.py): obj/, logs/, results.tsv
#   obj/         the archives rumpnic links (drivers/Makefile rump-libs),
#                each rebuilt from pxx's objects in gcc's member order, with
#                NetBSD's rumpns_ renaming (tools/rump-pxx/mkarch.py)
#   rumpnic      the driver: make -C drivers RUMP=OUT/obj RUMPNIC=OUT/rumpnic
# In OUT/rumpnic, still gcc's (ALLPXX=1 for none): rumpnic.c and its vfiodev/confine glue, and librumpuser (the
# host side of rump: threads, memory, clock on the C library), as in
# frank-user's build this follows. Their harness (~/rump-pxx-work) and the
# shims (docs/rump-pxx/harness) are the source of the method.
#   PXX=...      pxx's compiler (default ~/pxx-frozen/latest/compiler/pascal26);
#                latest-eb4fa82035 or newer (older: a panic at config_attach)
#   JOBS=3       compiles at once
#   ALLPXX=1     also OUT/rumpnic.pxx: the same linked by pxx, librumpuser
#                and rumpnic's own files compiled by pxx too (no gcc in it;
#                pxx latest-6aead4aca4 or newer: ELF TLS in pxx --link)
#                Runs from latest-37dc0dfe2d (per-thread __thread in hosted
#                objects, so pthread keys too); older: librumpuser's curlwp
#                assertion at boot
set -euo pipefail
[[ $# == 2 ]] || { echo "usage: $0 TREE OUT" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
tree=$(cd "$1" && pwd -P)          # (physical: the gcc log has real paths, not a symlink's)
mkdir -p "$2"
out=$(cd "$2" && pwd -P)
export PXX=${PXX:-$HOME/pxx-frozen/latest/compiler/pascal26}
export JOBS=${JOBS:-3}
shims=$here/../docs/rump-pxx/harness
t0=$(date +%s)
say() { echo "rump-pxx-build: $* ($(( $(date +%s) - t0 ))s)"; }

[[ -f $tree/cc-commands.log && -d $tree/obj/lib/librump ]] || { echo "rump-pxx-build: $tree is no rump-build.sh tree" >&2; exit 1; }
[[ -x $PXX ]] || { echo "rump-pxx-build: no pxx at $PXX" >&2; exit 1; }
[[ -e $out/pass || -e $out/obj ]] && { echo "rump-pxx-build: $out already has a build; remove it first" >&2; exit 1; }
say "pxx $(readlink -f "$PXX" | sed 's|.*/latest-|latest-|; s|/compiler.*||')"

# 1. Every compile, through pxx (kernel objects freestanding; rumpcomp_user
#    objects see the C library's headers through --system-libs).
say "compiling $(grep -c ' -c ' "$tree/cc-commands.log") commands with pxx, $JOBS at once"
nice -n 19 python3 -I "$here/rump-pxx/pxxcc.py" "$tree/cc-commands.log" "$out/pass" \
  --freestanding --system-libs -include "$shims/gcc-predef.h" -include "$shims/layer-none.h" > "$out/pass.log"
fails=$(awk -F'\t' '$2 != 0' "$out/pass/results.tsv" | wc -l)
say "compiled: $(wc -l < "$out/pass/results.tsv") files, $fails failed"
if [[ $fails != 0 ]]; then
  awk -F'\t' '$2 != 0 { print "  " $1 ": " $3 }' "$out/pass/results.tsv" | head -20
  exit 1
fi

# 2. The archives, as gcc's, from pxx's objects.
libs=$(env -u PXX make -s -C "$here/../drivers" rump-libs)
say "archiving"
# shellcheck disable=SC2086
python3 -I "$here/rump-pxx/mkarch.py" "$tree/cc-commands.log" "$tree/obj" "$out/pass" "$out/obj" $libs | tee "$out/archives.log"
# the headers and the host side stay gcc's
ln -s "$tree/obj/dest.stage" "$out/obj/dest.stage"
mkdir -p "$out/obj/lib/librumpuser"
ln -s "$tree/obj/lib/librumpuser/librumpuser.a" "$out/obj/lib/librumpuser/librumpuser.a"

# 3. The driver.
say "linking rumpnic"
# (without PXX in the environment: with it drivers/Makefile builds pxx's way, no rumpnic)
env -u PXX make -s -C "$here/../drivers" RUMP="$out/obj" RUMPNIC="$out/rumpnic" rumpnic
[[ -x $out/rumpnic ]] || { echo "rump-pxx-build: no $out/rumpnic made" >&2; exit 1; }
say "done: $out/rumpnic"

# ALLPXX=1: rumpnic linked by pxx too ($out/rumpnic.pxx), nothing of gcc's
# in it: pxx --link reads no archives, so the archives' members (pxx's,
# from above) are taken out and named; the hosted parts compiled hosted
# (virtif_user.c, a RUMPCOMP_USER file, its freestanding twin left out;
# librumpuser but for rumpuser_mem.c, whose calls rumpnic makes itself;
# rumpnic.c, rumphost.c, vfiodev.c, confine.c), all --threadsafe (pthreads).
[[ ${ALLPXX:-} == 1 ]] || exit 0
say "all-pxx: the archives' members"
ap=$out/allpxx
mkdir -p "$ap/members" "$ap/hosted"
for a in $libs; do
  d=$ap/members/$(basename "$a" .a)
  mkdir -p "$d" && (cd "$d" && ar x "$out/obj/$a")
done
rm -f "$ap"/members/librumpnet_virtif/*virtif_user.o
inc=$tree/obj/dest.stage/usr/include
hosted() {   # SRC OBJ ARGS...
  local src=$1 obj=$2; shift 2
  "$PXX" --emit-obj --threadsafe "$@" "$src" "$obj" > "$obj.log" 2>&1 || { echo "rump-pxx-build: $src (hosted) failed:"; tail -5 "$obj.log"; exit 1; }
}
say "all-pxx: the hosted parts"
hosted "$tree/netbsd/sys/rump/net/lib/libvirtif/virtif_user.c" "$ap/hosted/virtif_user.o" \
  -I"$inc" -DVIRTIF_BASE=virt -I"$tree/netbsd/sys/rump/net/lib/libvirtif"
for c in "$tree"/netbsd/lib/librumpuser/rumpuser*.c; do
  [[ ${c##*/} == rumpuser_mem.c ]] && continue
  grep -q " -c .*${c##*/}" "$tree/cc-commands.log" || continue     # (only what the gcc build compiled)
  hosted "$c" "$ap/hosted/$(basename "$c" .c).o" -DRUMPUSER_CONFIG=yes -I"$tree/tools/autoconf" \
    -I"$tree/tools/compat/include" -I"$inc" -DLIBRUMPUSER -D_REENTRANT
done
drv=$here/../drivers
for c in rumpnic/rumpnic.c lib/rumphost.c lib/vfiodev.c lib/confine.c; do
  hosted "$drv/$c" "$ap/hosted/$(basename "$c" .c).o" -I"$inc" -I"$drv/../include/uapi"
done
say "all-pxx: linking ($(find "$ap/members" -name '*.o' | wc -l) rump objects, $(ls "$ap"/hosted/*.o | wc -l) hosted)"
"$PXX" --link --threadsafe -o "$out/rumpnic.pxx" "$ap"/hosted/*.o $(find "$ap/members" -name '*.o' | sort) > "$ap/link.log" 2>&1 ||
  { echo "rump-pxx-build: pxx --link failed:"; tail -20 "$ap/link.log"; exit 1; }
say "done: $out/rumpnic.pxx"
