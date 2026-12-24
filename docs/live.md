# The live image and the installer

A Rainyday live image is one ISO file. It boots in a virtual machine (QEMU/KVM
and VirtualBox; VMware is next) by BIOS or by UEFI, from a USB stick it is
written to, or over the network (`docs/netboot.md`); real PCs (an Intel NUC,
an AMD desktop) have run it. It runs a whole Alpine userland from memory, and it
can install itself on the machine's disk.

## Building it

Three steps. Each uses only the host's QEMU and ordinary tools, plus Rainyday
itself.

1. **The kernel**: `make -C kernel TOOLCHAIN=gcc` (or with pxx: `make -C
   kernel PXX=...`).
2. **The userland**: Alpine's minirootfs with what the installer uses, put
   there by Alpine's own `apk` running on Rainyday:

       KEEP=1 NIC=e1000e DISK=ahci SPACE=400 QEMU_EXTRA="-smp 4 -machine q35" WAIT=300 \
         CMDS='apk add e2fsprogs sfdisk grub grub-bios grub-efi mtools ntfs-3g fuse-exfat mount umount blkid; echo ALP-DONE' \
         tools/alpineboot.sh kernel/build/gcc/rainyday.elf
       debugfs -R "rdump / USERLAND" WORKDIR/disk.img    # WORKDIR: the one alpineboot kept

   (44 MiB, Alpine 3.24; rdump's complaints about changing owners are
   harmless: the archive makes everything root's.) ntfs-3g, fuse-exfat and
   util-linux's mount, umount and blkid (ticket 0126) make a plain
   `mount /dev/sdb1 /mnt` work by the type blkid finds: util-linux's mount
   runs /sbin/mount.TYPE, i.e. ntfs-3g (mklive links mount.ntfs3 to it:
   util-linux names NTFS ntfs3), fuse-exfat, our own fatfs and isofs for FAT
   and ISO 9660 (`make -C drivers` builds them), or rumpfs for UDF (busybox's
   mount runs a helper only if built with FEATURE_MOUNT_HELPERS; without it:
   `fatfs -d /dev/sdb1 /mnt`). `tools/livemounttest.sh KERNEL
   USERLAND` checks it.
3. **The image**: `tools/mklive.sh kernel/build/gcc/rainyday.elf USERLAND
   rainyday-live.iso` (55 MB).

## What the live system is

GRUB (tools/mkiso.sh: a hybrid ISO for BIOS and UEFI) loads the kernel with
Multiboot2 and the userland as its initramfs. busybox init runs
`/etc/rc.live`, which mounts /proc, /sys, /dev/pts, /run and /tmp and starts
the network by DHCP. It then logs root in on tty1 to tty6 (Alt+F1 to
Alt+F6). tty1 is shown on the screen and on the serial line, so either can
be used. Start one login, not
one on tty1 and another on ttyS0: both would read the same input and split
the keystrokes between them. The kernel
is in `/boot/rainyday.elf` for the installer to copy. The sources travel with
the image: Rainyday's own in `/usr/src/rainyday.tar.gz`, and in
`/usr/share/rainyday/SOURCES` every Alpine package with its version, licence
and the aports commit it was built from. The display drivers (below) have
their complete source in `/usr/src/drmhost-sources.tar.gz` (ticket 0088).
An image that carries drmhost-* binaries is for our own test machines, not
one to hand out: there they are built on site (`PROVENANCE.md`, the
owner's rule since 2026-12-22; ticket 0174).

The power button turns the machine off: init runs busybox `acpid`, which
runs `/etc/acpi/PWRF/00000080` (tools/live/acpi-power-button, a
`poweroff`) when the kernel reports KEY_POWER. A system the installer
made does the same. On the way down the kernel flushes each disk's
write cache and names it in the log ("sda: its write cache flushed").

USB keyboards and mice work through a userland driver (see
`docs/userland-drivers.md`), when `drivers/build/usbhid` was built before
the image. The kernel keeps every xHCI, EHCI, OHCI and UHCI controller for
the device gate. init starts eight `usbhid`, each taking the first controller nobody
holds, as the user `drv-usb`, and restarts any that dies. Each runs
under its own name (`usbhid.1` to `usbhid.8`, links to the one program):
busybox init keeps one entry per command, so eight identical inittab
lines used to start a single usbhid, and only one controller was driven.

Network cards: Rainyday's own drivers take theirs at boot (e1000, e1000e,
igb, virtio-net). Every other network card goes to the device gate in
`/etc/rc.live` (`rainyday-gate-nics`: Linux's `driver_override` and
`drivers_probe`), when `drivers/build/rumpnic` was built before the
image. init then runs `rumpnic.1` and `rumpnic.2`, NetBSD's driver for
the card as a process (docs/rump-nic.md), as the user `drv-net`. Their
interfaces come after rc.live's DHCP, so `/etc/rc.netlate` (run and
kept running by init) runs DHCP on each as it appears. Checked in QEMU
with an e1000e and two PCnet cards: eth0, eth1 and eth2 each get an
address.

USB network adapters (CDC-ECM, on xHCI so far) are usbhid's: each one
an interface with the adapter's own MAC, at boot or plugged in later.
rc.netlate gives each new interface DHCP, and one unplugged and plugged
back (or another in its place) gets it again. Checked in QEMU: an
e1000e and a usb-net, eth1 by DHCP; unplugged (eth1 gone) and another
plugged in, eth1 again with its MAC and a new address.

## On a new machine: rainyday-hwreport

`rainyday-hwreport [FILE]` (tools/live/rainyday-hwreport) prints what Rainyday
found and what it drives, and writes the same text to FILE when one is
given (a mounted USB stick, say). It changes nothing. Each PCI function
is listed with its driver: a kernel driver (ahci, nvme, e1000,
virtio-pci), vfio-pci (kept for a userland driver, as the USB controllers
are for usbhid), or "(no driver)", which marks what is missing. After the
PCI list come the USB controllers and input devices, the disks, the
network interfaces and the whole kernel log. The PCI list comes from
/sys/bus/pci/devices, in Linux's layout, so busybox's `lspci -k` shows
the same thing. Checked by tools/hwreporttest.sh.

On a real machine: boot the image, then run `rainyday-hwreport`. If the
keyboard works, also save the report to a USB stick: `mount /dev/nbd0p1
/mnt` (usbhid serves a USB disk as /dev/nbdN), then `rainyday-hwreport
/mnt/rainyday-report.txt`.

## The installer

`rainyday-install [DISK]` (tools/live/rainyday-install) asks for "yes" before it
changes anything, then:

- makes a GPT with a BIOS boot partition (1 MiB), an EFI system partition
  (64 MiB, FAT) and the rest as ext4, the root;
- copies the running system there, with its own inittab (getty on tty1),
  fstab and hostname, and asks for a root password;
- puts GRUB there for both kinds of firmware. For BIOS, a core image in
  the BIOS boot partition, set up with grub-bios-setup. For UEFI,
  `\EFI\BOOT\BOOTX64.EFI` on the EFI system partition, the path firmware
  tries by itself, so no NVRAM entry is needed. The FAT is written with
  mtools, so the kernel needs no FAT driver. Both start from a few
  embedded lines: they find the root by its filesystem UUID and read
  `/boot/grub/grub.cfg` there.

A USB disk (`rainyday-install nbd1`, say: `/dev/nbdN`, which usbhid serves)
gets a small initramfs too, `/boot/initrd-usb`, since the disk's driver is a
program: it starts usbhid, waits for the root by its UUID, mounts it and
starts its init (ticket 0180). Checked in QEMU by BIOS and UEFI; on no real
machine yet.

`tools/installtest.py ISO` goes through all of it in QEMU: the live image from
a CD drive or a USB stick, onto a SATA, NVMe or USB disk, which must then start
by BIOS and by UEFI and keep what was written just before a power-off.

Unattended: `RAINYDAY_INSTALL_YES=yes RAINYDAY_INSTALL_PASSWORD=keep rainyday-install
sda` (the second keeps the live system's empty root password; tests only).

## The screen's size

The firmware sets the screen's mode at boot: UEFI's GOP, or the video
BIOS's VBE (asked by GRUB, which loads only those: `efi_gop`, `vbe`, not
its own drivers for emulators' cards). Rainyday uses what it gets, one fixed
mode; `/sys/class/graphics/fb0` shows it, and the kernel's log has
`rainyday: screen: WxH`. By default nothing is asked for, so the screen stays
as the firmware left it during power-on, which is known to work with the
monitor (under BIOS, where that is text, GRUB picks a mode as before). A
size the firmware does not offer is not used: GRUB falls back to its own.

- The live ISO: the menu's "Rainyday, another screen size" has a list of
  sizes, for that boot.
- An installed system: `rainyday-screen try 1920x1080` sets a size to try at
  the next boot only (GRUB's environment block, `/boot/grub/grubenv`,
  clears it before booting). Then, early in the boot, `rainyday-screen
  confirm` asks on the console to type `keep`; without it within 30
  seconds (as with a dark screen; a stray Enter does not count) the
  machine restarts in the size it had.
  `rainyday-screen` shows the size and the setting; `rainyday-screen firmware`
  goes back to the firmware's own. GRUB's menu also has "Rainyday, the
  firmware's screen size", which ignores the setting. At GRUB's prompt (c),
  `videoinfo` lists the sizes the firmware offers.
- A network boot: `set rainyday_screen=WxH` in `local.cfg` or a machine's
  `mac-*.cfg`.
- The kernel's command line: `video=WxH` (or `video=efifb:WxH`), under
  UEFI only: the kernel's stub sets that mode itself, if the firmware
  offers it.

Under UEFI the kernel asks the firmware before it ends its boot services
(the UEFI stub, `kernel/arch/x86_64/efi.c`; GRUB enters it in 64-bit mode
with boot services kept, by the Multiboot2 header's tags 7 and 9). It
reads the sizes the firmware's Graphics Output Protocol offers
(`/sys/class/graphics/fb0/modes`, `U:WxHp-0` a line), the monitor's EDID
(`/sys/firmware/edid`, as Linux has it; QEMU's OVMF gives none), the
memory map and the ACPI root pointer; the kernel's log says `rainyday: UEFI:
N screen sizes offered, ...`. With those, `rainyday-screen` lists the
monitor's sizes (its own, native one first) and the firmware's, and `try`
takes only a size the firmware offers, and one the monitor does not list
only with `--force` (at your own risk; the trial still guards it). Under
BIOS none of this is known, and any size may be tried.

`tools/screentest.sh KERNEL` checks the installed system's part under OVMF:
a trial left unanswered (back to the firmware's size after a restart), one
kept, one the firmware does not offer (refused by `rainyday-screen` with the
stub's list, and falling back without it).

## Display drivers

The image carries no display driver, only what starts one: they are Linux's
DRM drivers (GPL-2.0), handed out as source and built on the machine
(PROVENANCE.md, ticket 0174). Until its driver is there a card keeps the
firmware's screen, and /run/gpu/wanted names the driver it needs. Put that
binary into /usr/libexec/rainyday (under another name first, then renamed)
and the card is taken within seconds, without a restart. `rainyday-gpu-driver`
does all of it: it says why it asks (GPL-2.0 code, handed out as source and
built on your own machine), and after a yes pxx builds the driver from the source
on the image. `-l` only lists. The source and the compiler are on an image made
with `GPU_RECIPES=DIR GPU_PXX=DIR tools/mklive.sh ...`; without them the command
says that they are missing.

Some cards' drivers need firmware: programs for the card's own processors, which
only their maker can build. Images carry none. A driver that ends for want of a
file leaves its card waiting, and `rainyday-gpu-firmware` lists the files, says why
it asks, shows their licence, asks once per licence, and fetches them from linux-firmware at one fixed release,
each checked against `drivers/gpu/firmware.txt` (made by
`drivers/gpu/mkfirmware.py`); then the driver starts by itself. `-l` only lists.

`GPU_BINARIES=1 tools/mklive.sh ...` puts drivers/gpu's drmhost binaries in,
for our own test machines, with their source in /usr/src: Linux's DRM drivers
as processes (ticket 0064), one binary per family: drmhost-radeon (which
also has bochs), drmhost-amdgpu, drmhost-i915, drmhost-nouveau and
drmhost-virtio (QEMU's virtio-gpu). Where two
tables claim a card (AMD's SI and CIK generations), the first in that order
takes it, unless the boot line says otherwise (`rainyday.gpu=amdgpu`: amdgpu
for such a card). Such an image also carries their firmware in /lib/firmware, unpacked
from the build host's linux-firmware: radeon/, amdgpu/, i915/, and the part
of nvidia/ nouveau loads (GSP 535.113.01, no Tegra, nothing of NVIDIA's own
driver). Those come to some 150 MB of the image's memory; the binaries are
installed without their debug information (their symbols kept).

Two small DRM clients come along to see a driver work: `gfxdemo` (moving
pictures, page-flipped on vblank) and `kmstest`.

init runs `rainyday-gpud` once. For each display controller no kernel
driver holds:
1. It looks the card up in the drivers' own PCI tables
   (/usr/share/rainyday/gpu/ids: drivers/gpu/pci-ids.txt, which
   drivers/gpu/mkids.sh makes from each binary's `--ids`).
2. It gives the card to the device gate.
3. It starts the matching drmhost, which runs as the user `drv-gpu` once
   it serves the card. For Intel graphics on bus 0 it first copies the
   configuration space of the host bridge and the PCH's ISA bridge (256
   bytes each) to /run/gpu/SLOT.pci, which the driver sees read-only
   beside its own device (i915 reads them; the gate gives it only the
   graphics function).
4. Once the driver serves /dev/dri/card0, the console moves onto the
   driver's screen.

If no driver serves the card within 60 s, or the driver exits, gpud stops
it and gives the card back (vfio-pci's unbind). While some process still
maps the card's memory (an X server, say) the card stays its driver's:
gpud names the holder once and gives the card back when it lets go. The console then returns
to the firmware's screen. That is certain when the driver never touched
the card; if it had, the picture may be gone, but the serial line still
has the console.

A card with no driver here keeps the firmware's screen.

GRUB's "Rainyday, safe graphics" entry (`rainyday.graphics=safe`) keeps
every driver away. Each driver's output goes to /run/gpu/SLOT.log, and
gpud's verdicts are in /run/gpu/gpud.log and on the console.
`rainyday-gpud -n` only says which driver each card would get
(SLOT VENDOR:DEVICE BINARY), without touching any.

Checked by tools/gpudtest.sh (QEMU's VGA through GRUB: auto, safe, a
failing driver, a card held after its driver's end, and a driver that comes after boot), which is part of
precommit. On real hardware: radeon on an AMD Bonaire card, and i915 on
an Intel NUC (HD 6000), where Vulkan (hasvk), VA-API (iHD) and vkmark run
from Alpine's packages (ticket 0087).

## A network that dies: rainyday-netwatch

For a box nobody watches: with `rainyday.netwatch=MINUTES[:DEVICE]` on
the command line, init's `rainyday-netwatch` pings the default gateway
every 30 s and, once it has answered, restarts the machine after MINUTES
without an answer. With DEVICE (a partition, or `LABEL=...`) it keeps the
machine's state there (log, processes, interrupts, interfaces) every two
minutes and at that restart. A hung kernel is the chipset watchdog's
(Intel's iTCO, AMD's SP5100 TCO), which the kernel pets.

## Consoles

Rainyday has consoles 1 to 12 (`/dev/tty1` to `/dev/tty12`), each a terminal
with its own text, made when first used. The screen with the keyboard,
and each serial port found (COM1 to COM4, `ttyS0` to `ttyS3`), are
endpoints. An endpoint shows one console, and one console may have
several endpoints, which all show its output and all type into it. By
default the screen and `ttyS0` are both on console 1, the console of
before: one terminal, the kernel's messages on it, `/dev/console`. The
other serial ports start on no console.

- **The screen:** `chvt N` (VT_ACTIVATE), or Alt+F1 to Alt+F12 (also
  Ctrl+Alt) while a console shows text. `/dev/tty0` is the console it
  shows; `/sys/class/tty/tty0/active` names it.
- **A serial port:** `echo N > /sys/class/tty/ttySk/rainyday_console` (0:
  none). `/dev/ttySk` opens the console its port is on (ENXIO on none).
- **At boot:** `rainyday.console=screen:1,ttyS0:1,ttyS1:2` on the kernel's
  command line (`nilix.console=`, the name before 2026-11-18, too).

A display server works as on Linux. It takes the screen on a console
with KDSETMODE KD_GRAPHICS, and the console's text stops being drawn
there. It holds the console with VT_SETMODE VT_PROCESS, so it is asked
before the screen leaves (VT_RELDISP) and told when it comes back.
KDSETMODE, KDSKBMODE and VT_SETMODE belong to the console. They are undone
when its last open file closes, so a display server that dies does not
leave a dead screen. COM2 is also the export line (`export=`): do not put
it on a console while exporting. `user/vttest.c` checks the consoles and
a serial port's move (`tools/units.sh` with a second `-serial`).

## Checked

In QEMU (q35, 4 CPUs, a 2 GiB SATA disk, e1000e): the live ISO boots under
OVMF and installs. The installed disk then boots by itself under OVMF (with
fresh NVRAM) and under SeaBIOS: GRUB, Rainyday, root on /dev/sda3 (ext4), a
login. Power off and restart go through ACPI (the FADT and `\_S5`), so the
virtual machine stops.
