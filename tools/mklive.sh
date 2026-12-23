#!/usr/bin/env bash
# mklive.sh KERNEL USERLAND OUT.iso
# The live image: GRUB (BIOS and UEFI) loads the kernel and, as its
# initramfs, the whole system: USERLAND (a directory: an Alpine root with
# what the installer needs, e2fsprogs sfdisk grub grub-bios grub-efi
# mtools, and ntfs-3g fuse-exfat mount umount blkid for sticks, as Alpine
# on Rainyday installs them: see docs/live.md), set up to
# start as a live system (root logged in on the console, the network by
# DHCP), with the kernel in /boot and the installer, rainyday-install.
# USB keyboards, mice and disks: the kernel keeps every xHCI, EHCI,
# OHCI and UHCI controller for the gate, and init runs drivers/build/usbhid
# (USBHID=... another), when it was built, eight times (each takes the
# first controller nobody holds; usbhid.1 to .8), as its own user drv-usb under seccomp;
# without it they are left alone.
# USBDRIVER=rumpusb: drivers/build/rumpusb (RUMPUSB=... another) instead:
# NetBSD's USB stack takes the controllers (rumpusb.1 and .2, each the first
# nobody holds) and serves every device as the kernel's /dev/bus/usb
# (usbfs: Linux's libusb unchanged; ticket 0080; it runs as root:
# /dev/usb-host wants CAP_SYS_ADMIN); keyboards, mice, USB disks and network
# adapters through usbhid's class drivers over usbfs (usbhid-bus: usbhid -b,
# ticket 0089), the rest left to libusb programs.
# Network cards no kernel driver takes: when drivers/build/rumpnic was
# built (RUMPNIC=... another), rc.live gives them to the gate
# (rainyday-gate-nics), init runs rumpnic for them (NetBSD's drivers, as the
# user drv-net under seccomp), and their interfaces get DHCP as they come.
# NETDIR=DIR: the same system for a network boot too, DIR a TFTP root
# (tools/mknetboot.sh; docs/netboot.md).
# NOT_PROGS="notepad.exe ...": NOT (ticket 0084) and those ReactOS programs with
# all they need (tools/not-bundle.sh: ROS_SYSTEM32 ReactOS's system32, its
# Fonts and winsxs beside it; Rainyday's patched DLLs), NOT's own face
# OpenDyslexic with its licence (tools/fetch-fonts.sh into the payload first).
# NOT_GPU=1 (with NOT_PROGS): the host GPU for Windows programs' GL and D3D
# (0120): Mesa's virgl opengl32 (MESA_OUT), not-gpu and the Alpine packages it
# runs on (tools/notgpu-overlay.sh NOTGPU_HW=1) at /opt/alp.
# SSH_KEYS=FILE: an ssh server too (dropbear, unless the userland has it
# from DROPBEAR=a bundle, default $RAINYDAY_PAYLOAD/dropbear.tgz: the
# binaries and their libraries), root's authorized_keys FILE; keys only
# (root has no password on the live system: dropbear refuses that).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 userland=$2 out=$3
[[ -f $kernel && -d $userland && -n $out ]] || { echo "usage: mklive.sh KERNEL USERLAND OUT.iso" >&2; exit 2; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-live.XXXXXX")
[[ ${KEEP:-} == 1 ]] || trap 'rm -rf -- "$work"' EXIT
t=$work/root
cp -a "$userland" "$t"
rm -rf "$t/lost+found"
mkdir -p "$t/boot" "$t/proc" "$t/sys" "$t/dev" "$t/run" "$t/tmp" "$t/mnt"
chmod 1777 "$t/tmp"
cp "$kernel" "$t/boot/rainyday.elf"
install -m 755 "$here/live/rainyday-install" "$t/usr/sbin/rainyday-install"
install -m 755 "$here/live/rainyday-hwreport" "$t/usr/sbin/rainyday-hwreport"
install -m 755 "$here/live/rainyday-screen" "$t/usr/sbin/rainyday-screen"
for c in install hwreport screen gate-nics; do   # (the names before 2026-11-18)
  ln -sf "rainyday-$c" "$t/usr/sbin/nilix-$c"
done
if [[ -n ${SSH_KEYS:-} ]]; then
  install -D -m 600 "$SSH_KEYS" "$t/root/.ssh/authorized_keys"
  chmod 700 "$t/root/.ssh"
  if [[ ! -x $t/usr/sbin/dropbear ]]; then
    db=$work/dropbear
    mkdir -p "$db" && tar -xzf "${DROPBEAR:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/dropbear.tgz}" -C "$db"
    install -m 755 "$db/dropbear" "$t/usr/sbin/dropbear"
    install -m 755 "$db/dropbearkey" "$t/usr/bin/dropbearkey"
    for l in "$db"/lib/*; do [[ -e $t/usr/lib/${l##*/} || -e $t/lib/${l##*/} ]] || install -m 755 "$l" "$t/usr/lib/"; done
  fi
  mkdir -p "$t/etc/dropbear"
fi
if [[ -n ${NOT_PROGS:-} ]]; then
  : "${ROS_SYSTEM32:?mklive: NOT_PROGS needs ROS_SYSTEM32, the system32 of a ReactOS tree}"
  if [[ ${NOT_GPU:-0} != 0 ]]; then    # (0120, the owner 12-22: the host GPU for Windows' GL/D3D, in the image)
    : "${MESA_OUT:=/scratch/rainyday/us/mesa/out-notgpu}"; export MESA_OUT   # (Mesa's virgl opengl32: mesa-build.sh NOTGPU=1)
    [[ -f $MESA_OUT/opengl32.dll ]] || { echo "mklive: NOT_GPU needs $MESA_OUT/opengl32.dll (NOTGPU=1 tools/mesa-build.sh)"; exit 1; }
  fi
  # shellcheck disable=SC2086
  "$here/not-bundle.sh" "$t" $NOT_PROGS
  if [[ ${NOT_GPU:-0} != 0 ]]; then    # not-gpu and the Alpine packages it runs on (virglrenderer, Mesa's drivers: MIT)
    ov=${NOTGPU_OVERLAY:-/scratch/rainyday/us/notgpu-overlay-hw}
    [[ -f $ov/alp.tar ]] || NOTGPU_HW=1 "$here/notgpu-overlay.sh" "$ov" || exit 1
    mkdir -p "$t/opt/alp"
    tar -C "$t/opt/alp" -xf "$ov/alp.tar"
    install -m 755 "$ov/not-gpu.sh" "$t/usr/lib/not/not-gpu"   # (no render node, as in a VM: the programs draw with softpipe)
  fi
fi
usbhid=${USBHID:-$here/../drivers/build/usbhid}
rumpusb=
if [[ ${USBDRIVER:-usbhid} == rumpusb ]]; then
  rumpusb=${RUMPUSB:-$here/../drivers/build/rumpusb}
  [[ -x $rumpusb ]] || { echo "mklive: USBDRIVER=rumpusb, but no $rumpusb"; exit 1; }
  # the class drivers (keyboards, mice, disks, USB network adapters) as
  # usbfs clients of rumpusb's devices: usbhid -b (ticket 0089)
  [[ -x $usbhid ]] && install -m 755 "$usbhid" "$t/usr/sbin/usbhid-bus"
  usbhid=/nonexistent
  install -m 755 "$rumpusb" "$t/usr/sbin/rumpusb"
  mkdir -p "$t/usr/share/rainyday"
  install -m 644 "$here/../drivers/rumpusb/NOTICE.netbsd" "$t/usr/share/rainyday/NOTICE.netbsd-usb"
  install -m 644 "$here/../drivers/rumpnic/NOTICE.netbsd" "$t/usr/share/rainyday/NOTICE.netbsd"
fi
gate=
if [[ -x $usbhid || -n $rumpusb ]]; then
  [[ -n $rumpusb ]] || install -m 755 "$usbhid" "$t/usr/sbin/usbhid"
  # its own user, which it becomes once it holds the controller
  grep -q '^drv-usb:' "$t/etc/passwd" || {
    echo 'drv-usb:x:150:150:USB input driver:/var/empty:/sbin/nologin' >> "$t/etc/passwd"
    echo 'drv-usb:x:150:' >> "$t/etc/group"
    echo 'drv-usb:!::0:::::' >> "$t/etc/shadow"
  }
  gate="vfio-pci.ids=ffffffff:ffffffff:ffffffff:ffffffff:0c0330:ffffff,ffffffff:ffffffff:ffffffff:ffffffff:0c0320:ffffff,ffffffff:ffffffff:ffffffff:ffffffff:0c0310:ffffff,ffffffff:ffffffff:ffffffff:ffffffff:0c0300:ffffff"
fi
# removable media's filesystems (ISO 9660, FAT, UDF): drivers/build/rumpfs,
# when built (ticket 0126), and mount(8)'s helpers for them
rumpfs=${RUMPFS:-$here/../drivers/build/rumpfs}
if [[ -x $rumpfs ]]; then
  install -m 755 "$rumpfs" "$t/usr/sbin/rumpfs"
  mkdir -p "$t/sbin" "$t/usr/share/rainyday"
  install -m 755 "$here/live/mount.rumpfs" "$t/sbin/mount.rumpfs"
  for ty in vfat msdos iso9660 udf; do ln -sf mount.rumpfs "$t/sbin/mount.$ty"; done
  install -m 644 "$here/../drivers/rumpfs/NOTICE.netbsd" "$t/usr/share/rainyday/NOTICE.netbsd-fs"
fi
# ISO 9660 by our own reader, drivers/build/isofs, when built (ticket 0173): before rumpfs's
isofs=${ISOFS:-$here/../drivers/build/isofs}
if [[ -x $isofs ]]; then
  install -m 755 "$isofs" "$t/usr/sbin/isofs"
  mkdir -p "$t/sbin"; rm -f "$t/sbin/mount.iso9660"
  install -m 755 "$here/live/mount.iso9660" "$t/sbin/mount.iso9660"
fi
# FAT by our own fatfs the same way (ticket 0181)
fatfs=${FATFS:-$here/../drivers/build/fatfs}
if [[ -x $fatfs ]]; then
  install -m 755 "$fatfs" "$t/usr/sbin/fatfs"
  mkdir -p "$t/sbin"; rm -f "$t/sbin/mount.vfat" "$t/sbin/mount.msdos"
  install -m 755 "$here/live/mount.vfat" "$t/sbin/mount.vfat"
  ln -s mount.vfat "$t/sbin/mount.msdos"
fi
# NTFS and exFAT: Alpine's ntfs-3g and fuse-exfat in USERLAND (docs/live.md), as their own helpers; util-linux's
# mount(8) names blkid's "ntfs" ntfs3, the kernel's, and looks for mount.ntfs3 (ticket 0126 step 3)
[[ -e $t/sbin/mount.ntfs-3g && ! -e $t/sbin/mount.ntfs3 ]] && ln -s mount.ntfs-3g "$t/sbin/mount.ntfs3"
rumpnic=${RUMPNIC:-$here/../drivers/build/rumpnic}
if [[ -x $rumpnic ]]; then
  install -m 755 "$rumpnic" "$t/usr/sbin/rumpnic"
  # it carries NetBSD's code: their notices go with it (NOTICE)
  mkdir -p "$t/usr/share/rainyday"
  install -m 644 "$here/../NOTICE" "$t/usr/share/rainyday/NOTICE"
  install -m 644 "$here/../drivers/rumpnic/NOTICE.netbsd" "$t/usr/share/rainyday/NOTICE.netbsd"
  install -m 755 "$here/live/rainyday-gate-nics" "$t/usr/sbin/rainyday-gate-nics"
  install -m 755 "$here/live/rainyday-netwatch" "$t/usr/sbin/rainyday-netwatch"
  install -m 755 "$here/live/rainyday-ttylogin" "$t/usr/sbin/rainyday-ttylogin"
  grep -q '^drv-net:' "$t/etc/passwd" || {
    echo 'drv-net:x:151:151:network card driver:/var/empty:/sbin/nologin' >> "$t/etc/passwd"
    echo 'drv-net:x:151:' >> "$t/etc/group"
    echo 'drv-net:!::0:::::' >> "$t/etc/shadow"
  }
fi
# display drivers (tickets 0065, 0174): rainyday-gpud, which init runs, and
# its table of cards (drivers/gpu/pci-ids.txt), but no driver: they are
# Linux's (GPL-2.0), handed out as source only and built on the machine
# (PROVENANCE.md); gpud takes the card when its driver has come.
# GPU_BINARIES=1, for our own test machines: drivers/gpu's drmhost binaries
# too, those built (GPUDIR=... another place), one per driver family: drmhost
# (bochs and radeon: installed as drmhost-radeon), drmhost-i915,
# drmhost-amdgpu, ...; their firmware from FIRMWARE= (default /lib/firmware,
# the build host's linux-firmware: .zst and .xz unpacked) and their source.
# rainyday.graphics=safe (GRUB's "safe graphics") keeps them off the cards.
gpudir=${GPUDIR:-$here/../drivers/gpu/build}
fwsrc=${FIRMWARE:-/lib/firmware}
# a family's firmware (FIRMWARE/radeon, amdgpu, i915; nvidia for nouveau),
# subdirectories and links kept (nvidia's chips share files by links),
# decompressed (the kernel's loader reads them as they are); not what the
# drivers here never load: NVIDIA's own driver's (nvidia/5xx.*, and GSP
# images other than 535.113.01, nouveau's) and SoCs' (Tegra)
fwcopy() {
  local src=$1 dst=$2 f g rel
  mkdir -p "$dst"
  for f in "$src"/*; do
    g=${f##*/}
    case $g in [0-9][0-9][0-9].*|tegra*|gk20a|gm20b|gp10b|*-5[0-9][0-9].*) [[ $g == *535.113.01* ]] || continue ;; esac
    if [[ -L $f ]]; then
      rel=$(readlink "$f"); rel=${rel%.zst}; rel=${rel%.xz}
      ln -sfn "$rel" "$dst/${g%.zst}"; continue
    fi
    if [[ -d $f ]]; then fwcopy "$f" "$dst/$g"; continue; fi
    case $g in
      *.zst) zstd -q -d -c < "$f" > "$dst/${g%.zst}" ;;
      *.xz) xz -d -c < "$f" > "$dst/${g%.xz}" ;;
      *) cp "$f" "$dst/$g" ;;
    esac
  done
}
gpus=()
if [[ ${GPU_BINARIES:-0} == 1 ]]; then for b in "$gpudir"/drmhost "$gpudir"/drmhost-*; do
  [[ -x $b && -f $b ]] || continue
  n=${b##*/}; [[ $n == drmhost ]] && n=drmhost-radeon
  gpus+=("$n")
  install -D -m 755 "$b" "$t/usr/libexec/rainyday/$n"
  strip --strip-debug "$t/usr/libexec/rainyday/$n"   # (its symbols kept: backtraces)
  fam=${n#drmhost-}
  case $fam in nouveau) fw=nvidia ;; *) fw=$fam ;; esac
  [[ -d $fwsrc/$fw ]] && fwcopy "$fwsrc/$fw" "$t/lib/firmware/$fw"
done; fi
if ((${#gpus[@]})); then
  "$here/../drivers/gpu/mkids.sh" "$gpudir" 2>/dev/null | cmp -s - "$here/../drivers/gpu/pci-ids.txt" ||
    echo "mklive: WARNING: drivers/gpu/pci-ids.txt is not these binaries' table (drivers/gpu/mkids.sh)" >&2
  # their complete source beside them (GPL-2.0; ticket 0088): GPUSRC= a
  # tarball made for these binaries, else drivers/gpu/srcs.sh makes one
  # (kept in GPUDIR, made again when a binary is newer)
  gsrc=${GPUSRC:-$gpudir/drmhost-sources.tar.gz}
  if [[ -z ${GPUSRC:-} ]]; then
    bins=(); for b in "$gpudir"/drmhost "$gpudir"/drmhost-*; do [[ -x $b && -f $b ]] && bins+=("$b"); done
    stale=0; for b in "${bins[@]}"; do [[ $b -nt $gsrc ]] && stale=1; done
    ((stale)) && { echo "mklive: the display drivers' sources (drivers/gpu/srcs.sh)..." >&2; "$here/../drivers/gpu/srcs.sh" "$gsrc" "${bins[@]}" >&2; }
  fi
  [[ -s $gsrc ]] || { echo "mklive: no source for the display drivers ($gsrc): not shipping them without it" >&2; exit 1; }
  install -D -m 644 "$gsrc" "$t/usr/src/drmhost-sources.tar.gz"
fi
install -D -m 644 "$here/../drivers/gpu/pci-ids.txt" "$t/usr/share/rainyday/gpu/ids"
install -m 755 "$here/live/rainyday-gpud" "$t/usr/sbin/rainyday-gpud"
# (the firmware its drivers may ask for is fetched on the machine, after a yes: only its table here)
install -m 755 "$here/live/rainyday-gpu-driver" "$t/usr/sbin/rainyday-gpu-driver"
# GPU_RECIPES=DIR (recipe/gpu-NAME, dl/gpu-NAME-src.tar.xz: pxx's tools/nodisx/gpu) and GPU_PXX=DIR (pxx's
# compiler/ and lib/): the drivers' source and the compiler, for rainyday-gpu-driver to build them there
if [[ -n ${GPU_RECIPES:-} ]]; then
  gs=$t/usr/src/rainyday-gpu
  : "${GPU_PXX:?mklive: GPU_RECIPES needs GPU_PXX, a directory with the compiler/ and lib/ of pxx}"
  mkdir -p "$gs/recipe" "$gs/dl" "$gs/pxx/compiler"
  cp "${GPUREF:-$HOME/gpu-ref}/linux-6.14/LICENSES/preferred/GPL-2.0" "$gs/GPL-2.0"
  for r in "$GPU_RECIPES"/recipe/gpu-*; do
    cp -r "$r" "$gs/recipe/"; cp "$GPU_RECIPES/dl/${r##*/}-src.tar.xz" "$gs/dl/"
  done
  install -m 755 "$GPU_PXX/compiler/pascal26" "$gs/pxx/compiler/pascal26"
  cp -rL "$GPU_PXX/lib" "$gs/pxx/lib"
  [[ -d $GPU_PXX/compiler/builtin ]] && cp -rL "$GPU_PXX/compiler/builtin" "$gs/pxx/compiler/"
fi
install -m 755 "$here/live/rainyday-gpu-firmware" "$t/usr/sbin/rainyday-gpu-firmware"
install -m 644 "$here/../drivers/gpu/firmware.txt" "$t/usr/share/rainyday/gpu/firmware"
mkdir -p "$t/usr/libexec/rainyday"
# and two DRM clients to see a driver work: gfxdemo (moving pictures,
# page-flipped, for GFX_SECONDS) and kmstest (bars, flips, fences)
gcc -O2 -static -idirafter "$here/../include/uapi" -o "$t/usr/bin/gfxdemo" "$here/../user/gfxdemo.c" -lm
gcc -O2 -static -idirafter "$here/../include/uapi" -o "$t/usr/bin/kmstest" "$here/../user/kmstest.c"
grep -q '^drv-gpu:' "$t/etc/passwd" || {
  echo 'drv-gpu:x:152:152:display driver:/var/empty:/sbin/nologin' >> "$t/etc/passwd"
  echo 'drv-gpu:x:152:' >> "$t/etc/group"
  echo 'drv-gpu:!::0:::::' >> "$t/etc/shadow"
}
ln -sf /sbin/init "$t/init"
# Each driver instance under its own name (usbhid.1 ... usbhid.8, links
# to the one program): busybox init keeps one entry per command, so eight
# identical lines would start one usbhid.
{
  echo "::sysinit:/etc/rc.live"
  # (logged in on tty1..tty6: Alt+F1..F6; busybox init tells these entries
  # apart by their terminal)
  for i in 1 2 3 4 5 6; do echo "tty$i::respawn:/bin/login -f root"; done
  if [[ -x $usbhid ]]; then
    for i in 1 2 3 4 5 6 7 8; do
      ln -sf usbhid "$t/usr/sbin/usbhid.$i"
      echo "::respawn:/usr/sbin/usbhid.$i -w -u drv-usb"
    done
  fi
  if [[ -n $rumpusb ]]; then
    for i in 1 2; do                    # (one that finds no controller ends: tried again 30 s later, not at once)
      ln -sf rumpusb "$t/usr/sbin/rumpusb.$i"
      echo "::respawn:/bin/sh -c '/usr/sbin/rumpusb.$i -S - >> /var/log/rumpusb.$i.log 2>&1; sleep 30'"   # (what took what: its log)
    done
    # (root's ids but no capabilities, in a root of its own with only /dev/bus/usb and /sys, under seccomp;
    #  cameras and sound cards in a process of their own: a stream never waits on
    #  another driver's synchronous transfers, such as a card reader's medium polled)
    [[ -x $t/usr/sbin/usbhid-bus ]] && echo "::respawn:/bin/sh -c '/usr/sbin/usbhid-bus -b -w -c hid,storage,net,serial >> /var/log/usbhid-bus.log 2>&1'"
    [[ -x $t/usr/sbin/usbhid-bus ]] && echo "::respawn:/bin/sh -c '/usr/sbin/usbhid-bus -b -w -c video,sound >> /var/log/usbhid-video.log 2>&1'"
  fi
  if [[ -x $rumpnic ]]; then
    for i in 1 2; do
      ln -sf rumpnic "$t/usr/sbin/rumpnic.$i"
      echo "::respawn:/usr/sbin/rumpnic.$i -w -u drv-net"
    done
  fi
  echo "::respawn:/etc/rc.netlate"       # (rumpnic's interfaces, USB adapters')
  echo "::once:/usr/sbin/rainyday-gpud"
  # ssh (SSH_KEYS=): host keys made at first use (-R), keys only (-s)
  [[ -n ${SSH_KEYS:-} ]] && echo "::respawn:/usr/sbin/dropbear -F -R -E -s"
  if [[ -e $t/sbin/acpid ]]; then        # the power button: busybox acpid, its handler a poweroff
    install -D -m 755 "$here/live/acpi-power-button" "$t/etc/acpi/PWRF/00000080"
    echo "::respawn:/sbin/acpid -f"
  fi
  echo "::once:/usr/sbin/rainyday-ttylogin"   # (rainyday.logtty=ttyACMn|ttyUSBn: a root login there too)
  echo "::once:/usr/sbin/rainyday-netwatch"   # (rainyday.netwatch=MIN[:DEV]: a dead network reboots)
  echo "::once:/etc/rc.run"
  echo "::ctrlaltdel:/sbin/reboot"
  echo "::shutdown:/bin/umount -a -r"
} > "$t/etc/inittab"
cat > "$t/etc/rc.live" <<'EOF'
#!/bin/sh
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mkdir -p /dev/pts
mount -t devpts devpts /dev/pts 2>/dev/null
mount -t tmpfs tmpfs /run
mount -t tmpfs tmpfs /tmp
hostname -F /etc/hostname
# network cards no kernel driver took: to the gate, for rumpnic
[ -x /usr/sbin/rainyday-gate-nics ] && rainyday-gate-nics | tee /run/gated-nics
ifup -a 2>&1 | grep -v "^udhcpc: \(started\|broadcasting\)\|can't find device"
EOF
# the interfaces that come after rc.live (rumpnic's, a USB adapter's,
# also one plugged in later): each new one still down gets DHCP once as
# it appears; one that goes and comes back (unplugged and plugged again)
# is new again. (Polled every 2 s; nothing to do costs a few reads.)
cat > "$t/etc/rc.netlate" <<'EOF'
#!/bin/sh
seen=" "
while :; do
  now=" "
  for i in $(ls /sys/class/net); do
    case $i in lo|tun*) continue ;; esac     # (rumpnic's is tun0 until it renames it)
    now="$now$i "
    case $seen in *" $i "*) continue ;; esac
    ip -o link show "$i" | grep -q '[<,]UP[,>]' || ifup -f "$i" 2>&1 | grep -v "^udhcpc: \(started\|broadcasting\)"
  done
  seen=$now
  sleep 2
done
EOF
# a job named on the kernel's command line (a test box's, docs/netboot.md):
#   rainyday.run=URL     a shell script fetched, once the network is up, and run
#   rainyday.report=URL  what it printed, and its exit status, sent there (POST)
#   rainyday.poweroff=1  then the machine off
#   rainyday.reboot=1    or restarted (a test box that boots back into its
#                        own system by itself: GRUB's next_entry, say)
# (nilix.run= and gibux.run= etc., the names before 2026-11-18 and
# 2026-11-17, are still taken)
# and one line on the console for each step, for whoever reads that.
cat > "$t/etc/rc.run" <<'EOF'
#!/bin/sh
arg() { tr ' ' '\n' < /proc/cmdline | sed -En "s/^(rainyday|nilix|gibux)\.$1=//p" | tail -n 1; }   # (nilix.*, gibux.*: the names before)
run=$(arg run) report=$(arg report) off=$(arg poweroff) again=$(arg reboot)
[ -n "$run" ] || exit 0
say() { echo "rainyday.run: $*" > /dev/console; }
t=0; while ! ip route | grep -q '^default' && [ $t -lt 60 ]; do sleep 1; t=$((t + 1)); done
out=/tmp/rainyday-run.out
if wget -q -T 30 -O /tmp/rainyday-run "$run"; then
  say "running $run"
  sh /tmp/rainyday-run > "$out" 2>&1
  status=$?
else
  status=fetch-failed
  echo "rainyday.run: could not fetch $run" > "$out"
fi
echo "rainyday.run: exit $status" >> "$out"
say "exit $status"
if [ -n "$report" ]; then
  if wget -q -T 30 -O /dev/null --header "Content-Type: text/plain" --post-file "$out" "$report"; then
    say "reported to $report"
  else
    say "could not report to $report"
  fi
fi
[ "$off" = 1 ] && { say "powering off"; sync; poweroff; }
[ "$again" = 1 ] && { say "restarting"; sync; reboot; }
exit 0
EOF
chmod 755 "$t/etc/rc.live" "$t/etc/rc.netlate" "$t/etc/rc.run"
mkdir -p "$t/etc/network"
cat > "$t/etc/network/interfaces" <<'EOF'
auto lo
iface lo inet loopback

auto eth0
iface eth0 inet dhcp
EOF
for i in 1 2 3 4 5 6 7; do printf '\niface eth%d inet dhcp\n' "$i" >> "$t/etc/network/interfaces"; done
echo rainyday-live > "$t/etc/hostname"
cat > "$t/etc/motd" <<'EOF'

Rainyday live. Everything here is in memory.
To install it on a disk: rainyday-install (it asks before it changes anything).
What this machine has and what Rainyday drives of it: rainyday-hwreport [FILE].
Moving pictures on the display driver (when one serves the card): gfxdemo.
Alpine's packages: apk add ... (needs the network).
Where the sources are: /usr/share/rainyday/SOURCES.

EOF
sed -i 's/^root:[^:]*:/root::/' "$t/etc/shadow"
grep -qx console "$t/etc/securetty" 2> /dev/null || echo console >> "$t/etc/securetty"
# the sources: Rainyday's own, and where each Alpine package's is (its
# aports commit, from apk's database), with the licences
mkdir -p "$t/usr/src" "$t/usr/share/rainyday"
git -C "$here/.." archive --format=tar.gz -o "$t/usr/src/rainyday.tar.gz" HEAD
{
  echo "The sources of what is on this image."
  echo
  echo "Rainyday: /usr/src/rainyday.tar.gz (commit $(git -C "$here/.." rev-parse --short HEAD); MIT, see LICENSE and NOTICE)."
  echo
  if [[ -x $rumpnic ]]; then
    echo "NetBSD (in /usr/sbin/rumpnic): NetBSD-current 6e3f6e42f352, https://github.com/NetBSD/src,"
    echo "built with buildrump.sh 6cccd46 (docs/rump-nic.md in the Rainyday sources); BSD"
    echo "licences, their notices in /usr/share/rainyday/NOTICE.netbsd."
    echo
  fi
  if ((${#gpus[@]})); then
    echo "Display drivers (in /usr/libexec/rainyday: ${gpus[*]}): FreeBSD's drm-kmod"
    echo "(https://github.com/freebsd/drm-kmod) and LinuxKPI, and Linux's DRM drivers"
    echo "(https://kernel.org), built as drivers/gpu in the Rainyday sources says"
    echo "(drivers/gpu/README.md), from these commits:$(for r in drm-kmod freebsd-src linux-6.14; do
      printf ' %s %s' "$r" "$(git -C "${GPUREF:-$HOME/gpu-ref}/$r" rev-parse --short HEAD 2>/dev/null || echo '?')"; done);"
    echo "MIT, BSD and GPL-2.0. Their complete source: /usr/src/drmhost-sources.tar.gz"
    echo "(every upstream file they were built from) with drivers/gpu in rainyday.tar.gz."
    echo "Their firmware in /lib/firmware: linux-firmware"
    echo "(https://gitlab.com/kernel-firmware/linux-firmware), each file under its own"
    echo "licence (WHENCE there)."
    echo
  fi
  echo "Alpine Linux packages: built from https://gitlab.alpinelinux.org/alpine/aports"
  echo "at the commit given for each (package, version, origin, licence, commit);"
  echo "their source archives are named in each origin's APKBUILD there."
  echo
  awk -F: '/^P:/{p=$2} /^V:/{v=$2} /^o:/{o=$2} /^L:/{l=$2} /^c:/{c=$2} /^$/{ if (p) printf "%s %s %s %s %s\n", p, v, o, l, c; p="" } END { if (p) printf "%s %s %s %s %s\n", p, v, o, l, c }' \
    "$t/lib/apk/db/installed" | sort
} > "$t/usr/share/rainyday/SOURCES"
[[ -n $gate ]] || sed -i '/usbhid\|rumpusb/d' "$t/etc/inittab"    # (before the cpio: it is the image)
python3 "$here/mkcpio.py" --page-align-big "$work/live.cpio" "=$t/" > /dev/null   # (the firmware's pages used in place)
"$here/mkiso.sh" "$kernel" "$work/live.cpio" "$out" "$gate" > /dev/null
[[ -z ${NETDIR:-} ]] || "$here/mknetboot.sh" "$kernel" "$work/live.cpio" "$NETDIR" "$gate"
ls -la "$out"
