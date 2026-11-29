#!/usr/bin/env bash
# The ESP32-S3's Wi-Fi and PHY libraries (Espressif's, closed; ticket 0068).
# Rainyday ships none of them: they are fetched here, on the fly, at the
# commits ESP-IDF v6.0.1 pins (its submodules esp_wifi/lib and esp_phy/lib;
# the OS table's layout is checked by the library against that version's
# header), into a cache outside the tree, and checked against the sums
# below (the libraries' own: GitHub's tarballs are made on request, and
# their bytes may change). Prints the directory that holds the .a files.
#   tools/esp32-wifi-blobs.sh            (CACHE=dir, default ~/.cache/rainyday/esp32-blobs)
set -euo pipefail
cache=${CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/rainyday/esp32-blobs}
# name  repository                   commit (ESP-IDF v6.0.1's pin)
pins=(
  "wifi espressif/esp32-wifi-lib cd66d383a2634e2c7a1998a7d82c5ea41074c5af"
  "phy  espressif/esp-phy-lib    ac744ff2c5c39c63f8cdd503d4074905647fdbb6"
)
sums="$(dirname "$0")/esp32-wifi-blobs.sha256"
mkdir -p "$cache/esp32s3"
for p in "${pins[@]}"; do
  read -r name repo commit _ <<< "$p"
  tgz="$cache/$name-$commit.tar.gz"
  if [[ ! -s $tgz ]]; then
    curl -fsSL --retry 3 -o "$tgz.part" "https://codeload.github.com/$repo/tar.gz/$commit"
    mv "$tgz.part" "$tgz"
  fi
  d="$cache/$name-$commit"
  if [[ ! -d $d ]]; then
    mkdir -p "$d.part"
    tar -xzf "$tgz" -C "$d.part" --strip-components=1
    mv "$d.part" "$d"
  fi
  for a in "$d"/esp32s3/*.a; do
    want=$(awk -v f="$(basename "$a")" '$2 == f { print $1 }' "$sums")
    [[ -n $want ]] || continue          # (a library not used: not linked)
    got=$(sha256sum < "$a" | cut -c1-64)
    if [[ $got != "$want" ]]; then
      echo "esp32-wifi-blobs: $(basename "$a"): sum $got, not $want" >&2
      exit 1
    fi
    ln -sf "$a" "$cache/esp32s3/"
  done
done
echo "$cache/esp32s3"
