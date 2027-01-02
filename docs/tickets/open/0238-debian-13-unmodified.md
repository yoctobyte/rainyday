---
id: 0238
type: chore
area: boot
prio: 70
parent:
blocked-by:
owner: kernel session
created: 2026-12-29
summary: Debian 13's unmodified nocloud image on Rainyday: it reaches multi-user with no failed unit (growfs and /sys/firmware/efi since 01-02); left /boot/efi (vfat), interface names, networkd BPF.
---

(Numbered 0234 until 2026-12-30, as in the commits up to b8cec845: that number was
already the KeePassXC ticket's.)

## What was seen (poke, 2026-12-29; faf3a1a5 with a timerfd clamp, q35, 2 CPUs)

Works: systemd 257 to multi-user in 7.8 s, logind, networkd with DHCP,
ping, TCP to the internet, 291 MB used. Needed: systemd.mask=boot-efi.mount
and systemd.mask=systemd-firstboot.service.

Fails, in this order:
1. timerfd/POSIX timers at INT64_MAX s were due at once (f5cd831d's
   overflow): systemd looped on "Time has been changed". Fixed by
   ns_until (this ticket's first commit).
2. (user space is enough: fatfs + helpers, see log) /boot/efi: mount -t vfat is "unknown filesystem type" (FAT is the
   user-space driver's, 0126); Debian's fstab has no nofail, so a UEFI
   Debian ends in the emergency shell.
3. (fixed, 4ca7a195) Name lookup: getent and apt fail through systemd-resolved and with a
   nameserver straight in resolv.conf (glibc 2.41); a plain UDP query
   works, TCP works. Suspects, not checked: connected UDP, sendmmsg,
   poll, FIONREAD on UDP, IP_RECVERR.
4. systemd-sysctl: kernel.sysrq = 0x01b6 (hex) EINVAL (fixed: sysctl
   integers in base 0, as proc_dointvec; sysctltest); vm.max_map_count
   missing.
5. systemd-growfs-root: ext4's online resize ioctl ENOTTY.
Not judged: systemd-firstboot waited for a terminal (no screen there).

Done when: the image boots without the two masks, and apt update works.
Also: one Arch and one Debian boot in the daily full run.

## /boot/efi: how a stock distribution reaches a user-space driver

Linux mounts vfat from a module the kernel's package ships in
/lib/modules/$(uname -r); request_module runs modprobe for it. Rainyday's
FAT is fatfs, a confined program over FUSE (0126/0181), shipped today only
in our own images (tools/live/mount.vfat). The like-for-like answer: a
kernel package for Debian (as linux-image-*: the kernel plus its
user-space drivers, fatfs and the mount.vfat/mount.msdos helpers, under
/usr/lib/rainyday/$(uname -r)), and mount(2) of a type the kernel lacks
runs that tree's helper, as request_module runs modprobe. Until then
ENODEV is Linux's own answer without the module. Proposed, not built:
owner question queued (is "unmodified Debian + our kernel package" the
yardstick, as with any Linux kernel?).

## Log

- 2026-12-29: opened from poke's report.
- 2026-12-29 (seven 20261229-131328-5fd6, main c82eb9e1 + this commit):
  boots, systemd-sysctl clean, only growfs-root failed (masks as above).
  With nameserver 10.0.2.3 in resolv.conf, getent answers in every mode
  (default, single-request, single-request-reopen, use-vc) and apt-get
  update fetches 28.8 MB. Through systemd-resolved (127.0.0.53) getent
  still gets nothing: item 3 is resolved's path now, not glibc's.
- 2026-12-29 (seven 20261229-131751-72f5): resolved's cause found: it
  sets IP_UNICAST_IF on each upstream socket and a failure is fatal there
  (dns_scope_socket); ours gives ENOPROTOOPT, so every transaction ends
  attempts-max-reached. SO_BINDTOIFINDEX, IP_PKTINFO, IP_RECVERR,
  IP_RECVTTL, IP_MTU_DISCOVER work; IP_RECVFRAGSIZE ENOPROTOOPT too
  (resolved ignores that). IP_UNICAST_IF/IPV6_UNICAST_IF handed to
  rainyday-2 (sockopt.c/socket.c are theirs today).
- 2026-12-29: the daily full run (out of the repo) now ends with
  systemdtest (Arch) and a Debian 13 boot (failed units, getent, apt-get
  update), so a boot regression shows the next day.
- 2026-12-29 (seven, main 4ca7a195: rainyday-2's IP_UNICAST_IF): name
  lookup through systemd-resolved works (getent, resolvectl query), apt-get
  update fetches 28.8 MB. Only growfs-root fails now. Left: /boot/efi
  (owner question above), growfs (ext4 online resize), and whether
  systemd-firstboot's prompt is ours or the image's on a screenless VM.
- 2026-12-29: owner (via poke): no mount(2) that starts a helper; the
  user-space way first, an in-kernel FAT only if that is not enough. Tried
  (seven 20261229-140509-7b81): fatfs, mount.vfat and mount.msdos put in
  the stock image and nothing else: mount /boot/efi from fstab, mount with
  no type (blkid finds vfat), mount -t vfat, umount, a 900 KB file written
  and read back whole, apt-get install hello, and after a reboot with
  boot-efi.mount unmasked: active, the files there. So user space is
  enough: no kernel FAT. Next: a small .deb (kernel, fatfs, helpers).
- 2026-12-29: found on the way: umount left the volume marked dirty, as
  fatfs was never told to close (no FUSE_DESTROY). Each systemd service
  has a slave copy of the mounts; umount checked for "the last mount"
  before taking the copies off, so none was ever the last (ext4 alike:
  never unmounted). Copies now go first (fs/mount.c); fusetest checks it
  with a copy in a slave namespace; on Debian the bit is clean after
  umount and fsck.fat is quiet.
- 2026-12-29: systemd-firstboot with a screen (VGA, no console= given):
  still "activating" after 42 s, its prompt on the screen, not the
  serial line. Debian's own kernel would ask the same on a first boot;
  not judged a Rainyday fault. Since seen on Debian's own kernel 6.12:
  the same "Please configure your system! Press any key" on the first
  boot. The image's, not ours.
- 2026-12-29: tools/mkdeb.sh: rainyday-kernel_VERSION_amd64.deb (the
  kernel as /boot/rainyday-VERSION.elf, fatfs, mount.vfat/.msdos, and
  /etc/grub.d/42_rainyday: a multiboot2 entry with root=UUID, plus
  GRUB_CMDLINE_RAINYDAY; Debian's kernel stays the default). Seven
  20261229-143549-aba0: on the stock image, booted on Rainyday, dpkg -i
  and update-grub (grub-probe, grub-mkconfig) worked; with GRUB_DEFAULT=
  rainyday-0.test the disk then booted by its own GRUB (BIOS) into
  Rainyday: /boot/efi mounted by boot-efi.mount, name lookup, only
  growfs-root failed. So: unmodified Debian + this package boots without
  workarounds (firstboot aside: Linux asks the same on a first boot).
- 2026-12-29 (seven 20261229-145701-24ac): under UEFI (OVMF) too. Installed
  (dpkg -i, update-grub), grub-reboot rainyday-VERSION: one boot of
  Rainyday by the image's own UEFI GRUB (/boot/efi mounted, lookup works,
  powered off cleanly), the next boot Debian's 6.12 again (the default);
  there apt-get remove rainyday-kernel took the kernel, fatfs, the helpers
  and the GRUB entry away, and Debian's kernel boots as before (its own
  vfat /boot/efi). Gap seen: no /sys/firmware/efi on Rainyday (efivarfs,
  the EFI system table's variables): grub-install and efibootmgr need
  it; booting does not.
- 2026-12-29: the package for a real PC (poke's list): usbhid (8 units,
  rainyday-gate-usb first: USB controllers to the gate, as the live
  image's vfio-pci.ids=) and rumpnic (rainyday-gate-nics, 2 units; its
  rump kernel pxx's of 11-27, NOTICE.netbsd in /usr/share/doc), as users
  drv-usb/drv-net by sysusers.d, every unit ConditionKernelVersion=
  *rainyday*. Found on the way, kernel: no uevents for interfaces made,
  gone or renamed (udevd never saw a TAP, networkd never configured it);
  no RTM_NEWLINK after SIOCSIFNAME (networkd kept "tun0", unmanaged);
  name_to_handle_at on cgroup2 wanted 16 bytes where systemd gives 8
  (Linux's kernfs handle: 8, the cgroup id). Seven 20261229-161240-a267:
  builds of 5 arches, units 9/9 (ueventtest: add/move/remove and the
  NEWLINK; handletest: kernfs); Debian with only a Realtek 8139C+ (re) and
  a USB keyboard and mouse on xHCI: eth0 routable by networkd, lookup,
  apt-get update; the keyboard's "a" read from its event device. On
  Debian's own kernel the units are skipped (ConditionResult=no, js99).
- 2026-12-29, item 4 (grub-install from Rainyday): Debian 13's grub
  postinst (grub-cloud-amd64 here; grub-efi-amd64/grub-pc alike) runs
  grub-install itself: on Rainyday the BIOS one wrote the boot code to
  /dev/vda (it "worked"), the EFI one failed ("cannot find EFI directory")
  and left the package half-configured, so every later apt run errored.
  The package now diverts grub-install (preinst; postrm takes it back):
  on Rainyday the call is recorded in /var/lib/rainyday-kernel and exits
  0; rainyday-grub-install-replay.service (ConditionKernelVersion=
  !*rainyday*) makes the calls at the next boot of Debian's kernel. Seven
  20261229-180204: on Rainyday, every grub/shim package reinstalled:
  apt 0, dpkg --audit clean, ESP and first 2 MiB untouched; then UEFI on
  Debian's kernel: both grub-install calls made, ESP updated; BIOS: apt
  remove, the diversion gone, Debian's ELF grub-install back, no Rainyday
  entry; BIOS boot after: running.
- 2026-12-29, item 3: /usr/share/doc/rainyday-kernel/copyright (DEP-5):
  the kernel and our programs MIT; the pxx runtime (zlib) in what pxx
  built; rumpnic NetBSD's notices (NOTICE.netbsd, per file). The
  programs must be built by pxx to be published: gcc's static link
  carries glibc (LGPL-2.1+); mkdeb warns and the copyright says so.
  rumpnic for the package: the all-pxx one (tools/rump-pxx-build.sh
  ALLPXX=1) from recorded inputs (NetBSD 6e3f6e42f352, buildrump.sh
  6cccd46), its source bundle made from what the compiles read (gcc -MD),
  reproducible at a fixed build path (the path is in the binaries).
- 2026-12-30: 12-30: landed 87d6cf76, with seven-run's default tree now sys-aj. Audacity 4 on sys-ak (0089): PASS, no stub calls left (remainder had flooded the log; once it even kept the window from appearing). Its splash draws (UpdateLayeredWindow). Its main window (1158x826) is one colour: Qt Quick's D3D11 RHI fails ('Failed to create RHI (backend 3)'), and Audacity's own GraphicsApiProvider ignores QT_QUICK_BACKEND. Audacity notes the failure in required_graphicsapi.dat and moves to opengl from the next start, so a two-start run is being tried (gl=1, Mesa).
- 2026-12-30: 12-30: Audacity 4's main window draws with QSG_RHI_BACKEND=opengl (Mesa softpipe; Audacity's own provider leaves the choice to Qt while it is 'default'): its layout, toolbar shapes, timeline (with its painted labels), meter and the Getting started dialog. Qt Quick's Text items and its icon font are still blank, with QT_QPA_PLATFORM=windows:fontengine=gdi as well and with QT_QUICK_DEFAULT_TEXT_RENDER_TYPE=CurveRendering. The log has no font errors, only 'Unable to assign [undefined] to QFont' in AppMenuBar.qml and AppTitleBar.qml (its theme's fonts undefined). Next: the theme's font loading (QFontDatabase::addApplicationFont from resources, i.e. AddFontMemResourceEx under GDI), then the D3D11 RHI. Also seen: NtUserFlashWindowEx is not implemented (harmless).
- 2027-01-02: growfs-root: ext4's online resize (EXT4_IOC_RESIZE_FS) is in
  (ext2.c ext2_resize): growing only, as Linux, with the reserved descriptor
  blocks of the resize inode taken when the groups need another block, as
  Linux's add_new_gdb; no reserved block left (or no resize inode): EOPNOTSUPP
  (Linux converts to meta_bg, which we do not mount). tools/resizetest.sh:
  five kinds (ext4 1 KiB blocks across four new descriptor blocks, Debian's
  feature set, no resize inode, ext2, ext4 to 9 GiB), each grown and filled,
  e2fsck -fn clean; both kernels. Debian 13 on a 6 GiB disk: no failed unit.
  /sys/firmware/efi: there when UEFI started the kernel (fw_platform_size;
  efivars/ empty, efivarfs not offered: the runtime services are not used);
  efifwtest by BIOS and by UEFI (GRUB, OVMF). Left: /boot/efi (the owner
  question above), the interface names and networkd's BPF EINVAL.
