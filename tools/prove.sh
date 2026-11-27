#!/usr/bin/env bash
# tools/prove.sh [HARNESS...]: the core's small functions checked by CBMC
# against their contracts (ticket 0052). Each tools/prove/NAME.c includes
# the kernel source its function lives in and states, in harness(), what the
# function promises for every input; CBMC checks it, with no overflow, no
# out-of-bounds access, no bad pointer, for all of them (bounded only where
# the harness says so: a line "/* cbmc: OPTIONS */" in it, e.g. an unwinding
# bound with --unwinding-assertions, so a bound too small fails). --plant: each bug planted in a copy of the source
# (tools/prove/plants: harness, file, text, replacement, " ~~ " between)
# must make its harness fail, the harness verified without it.
#
# The source is checked as a copy with one rewrite CBMC needs and C does
# not: "c ? array : 0" becomes "c ? &array[0] : 0" on each line CBMC 6.11
# rejects for it (it does not let an array decay there; same meaning).
# CBMC=... (default $RAINYDAY_PAYLOAD/cbmc/x/usr/bin/cbmc: Diffblue's
# ubuntu-24.04 .deb, unpacked with dpkg -x). Prints "prove: N/M ok".
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd); top=$(dirname "$here")
cbmc=${CBMC:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/cbmc/x/usr/bin/cbmc}
[[ -x $cbmc ]] || { echo "prove: no cbmc at $cbmc"; exit 1; }
plant=0; [[ ${1:-} == --plant ]] && { plant=1; shift; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-prove.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
# the kernel's sources, rewritten as above, at the same place under $work
mkdir -p "$work/kernel"
cp -a "$top/kernel/." "$work/kernel/"
rm -rf -- "$work/kernel/build"
mkdir -p "$work/tools/prove"
cp "$here"/prove/*.c "$work/tools/prove/"
inc=(-I"$work/kernel" -I"$work/kernel/include" -I"$work/kernel/arch/x86_64/include"
     -I"$top/kernel/build/gcc/include" -I"$top/include/uapi" -D__x86_64__)
checks=(--bounds-check --pointer-check --signed-overflow-check --unsigned-overflow-check
        --pointer-overflow-check --div-by-zero-check --drop-unused-functions)
run() {                                 # harness file -> 0 if verified
  for _ in $(seq 40); do
    # shellcheck disable=SC2046
    timeout 900 "$cbmc" "$1" --function harness "${inc[@]}" "${checks[@]}" \
      $(sed -n 's|^/\* cbmc: \(.*\) \*/$|\1|p' "$1") > "$work/out" 2>&1
    local at
    at=$(grep -m1 -oE "^file [^ ]+ line [0-9]+ function [a-z_0-9]+: operator \?: not defined for types '[^']*\[" "$work/out") || break
    local f=${at#file }; f=${f%% *}; local l=${at#* line }; l=${l%% *}
    sed -i -E "${l}s/\? ([a-z_][a-z_0-9]*) : 0/? \&\1[0] : 0/" "$f"
  done
  grep -q '^VERIFICATION SUCCESSFUL' "$work/out"
}
names=("$@")
[[ ${#names[@]} -gt 0 ]] || for f in "$here"/prove/*.c; do names+=("$(basename "$f" .c)"); done
ok=0 n=0
if [[ $plant == 0 ]]; then
  for h in "${names[@]}"; do
    n=$((n + 1))
    if run "$work/tools/prove/$h.c"; then
      ok=$((ok + 1)); echo "prove: $h: verified ($(grep -c ': SUCCESS$' "$work/out") properties)"
    else
      echo "prove: $h: FAILED"; grep -E 'FAILURE|ERROR|error' "$work/out" | head -8
    fi
  done
  echo "prove: $ok/$n ok"
else
  declare -A good
  while IFS= read -r line; do
    [[ -z $line || $line == \#* ]] && continue
    h=${line%% ~~ *}; rest=${line#* ~~ }; file=${rest%% ~~ *}; rest=${rest#* ~~ }
    from=${rest%% ~~ *}; to=${rest#* ~~ }
    [[ $# -gt 0 && " ${names[*]} " != *" $h "* ]] && continue
    n=$((n + 1))
    if [[ -z ${good[$h]:-} ]]; then     # (a harness that fails as it is finds nothing)
      run "$work/tools/prove/$h.c" && good[$h]=1 || good[$h]=0
    fi
    [[ ${good[$h]} == 1 ]] || { echo "prove: $h: not verified as it is: no plant counts"; continue; }
    cp "$work/kernel/$file" "$work/orig"
    if ! grep -qF -- "$from" "$work/kernel/$file"; then
      echo "prove: plant in $file not placed: $from"; continue
    fi
    python3 -I -c 'import sys; p,a,b=sys.argv[1:]; s=open(p).read(); open(p,"w").write(s.replace(a,b,1))' \
      "$work/kernel/$file" "$from" "$to"
    if run "$work/tools/prove/$h.c"; then
      echo "prove: $h: MISSED the plant: $to"
    else
      ok=$((ok + 1)); echo "prove: $h: found: $to"
    fi
    cp "$work/orig" "$work/kernel/$file"
  done < "$here/prove/plants"
  echo "prove: $ok/$n plants found"
fi
[[ $ok == "$n" ]]
