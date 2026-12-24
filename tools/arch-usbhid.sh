#!/bin/sh
# drivers/usbhid for a port (tools/arch-cc.sh's compiler): ARCH=armv6 tools/arch-usbhid.sh OUT
here=$(cd "$(dirname "$0")" && pwd)
cd "$here/../drivers" || exit 1
# shellcheck disable=SC2046            # (its sources, a word each)
exec "$here/arch-cc.sh" -O2 -Wall -Wextra -pthread -I../include/uapi -o "${1:?arch-usbhid: OUT}" $(sed -n 's/^USBHID_SRC := //p' Makefile)
