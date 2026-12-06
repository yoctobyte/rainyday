#!/bin/sh
# Build libusb-1.0 with Rainyday's backend (rainyday_usb.c: USB through
# rumpusb's socket) in place of linux_usbfs, ticket 0080 route A.
#   build.sh LIBUSB_SRC OUT [CC]
# LIBUSB_SRC: an unpacked libusb release (1.0.29 tested). OUT gets
# libusb-1.0.a, libusb-1.0.so.0 (the same soname as everyone's, so
# programs built for Linux load it), libusb.h and the examples listdevs,
# xusb. CC (default gcc) picks the C library: gcc for Rainyday's own static
# programs, a musl gcc for Alpine's.
set -e
src=$(cd "$1" && pwd); out=$2; cc=${3:-gcc}
here=$(cd "$(dirname "$0")" && pwd)
[ -f "$src/libusb/core.c" ] && [ -n "$out" ] || { echo "usage: build.sh LIBUSB_SRC OUT [CC]" >&2; exit 2; }
mkdir -p "$out/obj"; out=$(cd "$out" && pwd)
# config.h: libusb's own configure, for Linux (the system Rainyday is to programs)
if [ ! -f "$out/obj/config.h" ]; then
  (cd "$out/obj" && CC=$cc "$src/configure" --disable-udev --enable-shared=no -q >/dev/null)
fi
cflags="-O2 -fPIC -Wall -Wno-unused-parameter -pthread -DHAVE_CONFIG_H -I$out/obj -I$src/libusb -I$src/libusb/os -I$here/../lib"
objs=
for f in core descriptor hotplug io strerror sync os/events_posix os/threads_posix; do
  o=$out/obj/$(basename $f).o
  $cc $cflags -c "$src/libusb/$f.c" -o "$o"
  objs="$objs $o"
done
$cc $cflags -Wextra -c "$here/rainyday_usb.c" -o "$out/obj/rainyday_usb.o"
objs="$objs $out/obj/rainyday_usb.o"
rm -f "$out/libusb-1.0.a"
ar rcs "$out/libusb-1.0.a" $objs
$cc -shared -pthread -Wl,-soname,libusb-1.0.so.0 -o "$out/libusb-1.0.so.0" $objs
cp "$src/libusb/libusb.h" "$out/"
for e in listdevs xusb; do
  $cc -O2 -pthread -I"$src/libusb" -static -o "$out/$e" "$src/examples/$e.c" "$out/libusb-1.0.a"
done
echo "built $out: libusb-1.0.a libusb-1.0.so.0 listdevs xusb"
