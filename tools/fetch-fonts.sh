#!/usr/bin/env bash
# NOT's own face (owner 12-08: a dyslexia-friendly font for what NOT draws and the
# system's default faces): OpenDyslexic 0.91.12 (SIL OFL 1.1), fetched into
# $RAINYDAY_PAYLOAD/fonts (default ~/rainyday-payload/fonts) with its licence.
# NOT finds it in its Fonts directory (usr/lib/not/c/ReactOS/Fonts).
#   tools/fetch-fonts.sh
set -euo pipefail
out=${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/fonts
url=https://github.com/antijingoist/opendyslexic/releases/download/v0.91.12/opendyslexic-0.910.12-rc2-2019.10.17.zip
mkdir -p "$out"
t=$(mktemp -d); trap 'chmod -R u+rwX "$t"; rm -rf -- "$t"' EXIT
curl -sfL -o "$t/od.zip" "$url"
(cd "$t" && unzip -qo od.zip '*.otf')
chmod -R u+rwX "$t"
find "$t" -name 'OpenDyslexic-*.otf' -exec cp {} "$out/" \;
curl -sfL -o "$out/OpenDyslexic-OFL.txt" https://raw.githubusercontent.com/antijingoist/opendyslexic/master/OFL.txt
ls "$out"/OpenDyslexic-*.otf | wc -l | sed 's/^/fetch-fonts: OpenDyslexic files: /'
