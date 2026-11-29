#!/bin/bash
# Rainyday: kernel/lib/wcrypto.c (Wi-Fi's WPA crypto, 0068) checked on the
# host against Python's cryptography and hashlib: random inputs, every
# call, the CCMP framing from its own reading of IEEE 802.11 12.5.3; and
# kernel/lib/wpa.c's handshakes against tools/wpatest.py's authenticator.
#   tools/wcryptotest.sh [ROUNDS]       prints "wcryptotest: ok", "wpatest: ok"
set -euo pipefail
cd "$(dirname "$0")/.."
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-wcrypto.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
gcc -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -o "$w/cli" tests/lib/wcrypto_cli.c kernel/lib/wcrypto.c
gcc -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -o "$w/wpa" tests/lib/wpa_cli.c kernel/lib/wpa.c kernel/lib/wcrypto.c
python3 -I tools/wcryptotest.py "$w/cli" "${1:-300}"
python3 -I tools/wpatest.py "$w/wpa" "${1:-300}"
