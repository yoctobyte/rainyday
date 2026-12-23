#!/usr/bin/env bash
# What is on disk against not/upstream.conf, NOT's userland manifest (0146): the live CD and the tests' system32
# (its own commit), ros-build's pins, cached tarballs' hashes, the toolchain's versions; and not/UPSTREAM.md
# against the tree: every ReactOS patch and notext.dll export listed there, nothing listed that is gone.
# A missing cache (a tarball not fetched yet) is said, not failed. No network, no VM.
#   tools/upstream-check.sh        (ROS_SYSTEM32 as the tests'; default /scratch/rainyday/ros-iso/system32)
set -u
here=$(cd "$(dirname "$0")" && pwd)
source "$here/../not/upstream.conf"
bad=0
ok() { echo "upstream-check: ok: $*"; }
no() { echo "upstream-check: FAIL: $*"; bad=1; }
note() { echo "upstream-check: note: $*"; }
hash_is() {   # FILE SHA256 WHAT
  if [[ ! -f $1 ]]; then note "$3: $1 not here (not fetched yet)"; return; fi
  [[ $(sha256sum < "$1" | cut -c1-64) == "$2" ]] && ok "$3: $1" || no "$3: $1's SHA-256 is not the pinned one"
}

hash_is "$ROS_ISO_ARCHIVE" "$ROS_ISO_ARCHIVE_SHA256" "ReactOS live CD archive"
hash_is "$ROS_ISO" "$ROS_ISO_SHA256" "ReactOS live CD"
sys32=${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}
c=$(strings -a "$sys32/ntoskrnl.exe" 2>/dev/null | grep -o 'Commit [0-9a-f]\{40\}' | head -1 | cut -d' ' -f2)
[[ $c == "$ROS_SYSTEM32_COMMIT" ]] && ok "the tests' system32 is $c" || no "the tests' system32 ($sys32) is ${c:-unknown}, not $ROS_SYSTEM32_COMMIT"
[[ $ROS_CORE_COMMIT == "$ROS_SYSTEM32_COMMIT" ]] && ok "ros-build's core commit is the system32's" ||
  no "ROS_CORE_COMMIT $ROS_CORE_COMMIT is not the system32's ($ROS_SYSTEM32_COMMIT): their private ABIs differ (0129)"
for t in "$ROS_CORE_COMMIT" "$ROS_SHELL_COMMIT"; do
  d=/scratch/rainyday/ros-${t:0:7}
  [[ -e $d/.git ]] || { note "tree $d not here (ros-build makes it)"; continue; }
  h=$(git -C "$d" rev-parse HEAD 2>/dev/null)
  [[ $h == "$t" ]] && ok "tree $d at its pin" || no "tree $d is at $h, not $t"
done
hash_is "${WINE_WORK:-/scratch/rainyday/us/wine}/${WINE_TARBALL_URL##*/}" "$WINE_SHA256" "Wine $WINE_TAG"
hash_is "${MESA_WORK:-/scratch/rainyday/us/mesa}/mesa-$MESA_VERSION.tar.xz" "$MESA_SHA256" "Mesa $MESA_VERSION"
hash_is "/scratch/rainyday/us/virgl/virglrenderer-$VIRGLRENDERER_VERSION.tar.bz2" "$VIRGLRENDERER_SHA256" "virglrenderer $VIRGLRENDERER_VERSION"
grep -q "wine-mono-$WINE_MONO_VERSION-" "$here/apps.list" && ok "wine-mono $WINE_MONO_VERSION is apps.list's" ||
  no "tools/apps.list does not fetch wine-mono $WINE_MONO_VERSION"

v=$(clang --version 2>/dev/null | grep -o 'clang version [0-9]*' | grep -o '[0-9]*$')
[[ $v == "$CLANG_MAJOR" ]] && ok "clang $v" || no "clang ${v:-missing}, the manifest's is $CLANG_MAJOR"
v=$(x86_64-w64-mingw32-gcc -dumpversion 2>/dev/null | cut -d. -f1 | grep -o '^[0-9]*')
[[ $v == "$MINGW_GCC_MAJOR" ]] && ok "mingw gcc $v" || no "mingw gcc ${v:-missing}, the manifest's is $MINGW_GCC_MAJOR"

# not/UPSTREAM.md lists every patch (by number) and notext.dll export, and nothing that is gone
doc=$here/../not/UPSTREAM.md
for p in "$here"/../not/reactos/*.patch "$here"/../not/reactos/*/*.patch; do
  n=$(basename "$p" | cut -c1-4)
  grep -q "\b$n\b" "$doc" || no "not/reactos's $(basename "$p") is not in not/UPSTREAM.md"
done
for n in $(grep -o '\b00[0-9][0-9]\b' <(sed -n '/^## The ReactOS patches/,/^## The compat/p' "$doc") | sort -u); do
  compgen -G "$here/../not/reactos/$n-*.patch" > /dev/null || compgen -G "$here/../not/reactos/*/$n-*.patch" > /dev/null ||
    no "not/UPSTREAM.md lists patch $n, which is gone"
done
for e in $(sed -n 's/^[[:space:]]*\([A-Za-z_][A-Za-z0-9_]*\)[[:space:]]*=.*/\1/p' "$here/../not/drv/notext.def"); do
  case $e in K32*) e=K32 ;; ovr_*_*) e=${e#ovr_*_} ;; esac   # (an override: by the function's own name)
  grep -q "$e" "$doc" || no "notext.dll's $e is not in not/UPSTREAM.md"
done
((bad)) && { echo "upstream-check: FAILED"; exit 1; }
echo "upstream-check: PASS"
