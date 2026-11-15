# Network boot (PXE)

For test boxes: a machine boots Gibux from the network, so a new kernel
or a test needs no USB stick, and a machine can be told what to run
next by a file on the server.

## The server's directory

    tools/mknetboot.sh KERNEL INITRD DIR [CMDLINE]
    NETDIR=DIR tools/mklive.sh KERNEL USERLAND OUT.iso     (the live system)

DIR is a TFTP root: GRUB's network images (`grub-mknetdir`, BIOS and
UEFI), `boot/gibux.elf`, `boot/initrd` and `boot/grub/grub.cfg`, the
same menu as the ISO's. The firmware's PXE loads GRUB by TFTP; GRUB then
loads its modules, its menu, the kernel and the initrd from the same
server.

| firmware | the boot file to name |
|---|---|
| BIOS (PXE) | `boot/grub/i386-pc/core.0` |
| UEFI | `boot/grub/x86_64-efi/core.efi` |

What a machine does this time, without changing the image: GRUB reads
`boot/grub/local.cfg` (every machine), then `boot/grub/mac-MAC.cfg` (the
machine whose booting card has MAC, lower case with colons, e.g.
`mac-52:54:00:12:34:56.cfg`), when they are there. They may set:

- `gibux_cmdline`: the kernel's command line;
- `gibux_initrd`: another initrd on the server (a test's);
- `root=(http,SERVER[:PORT])`: the kernel and the initrd by HTTP from
  SERVER (the same directory served there), much faster than TFTP for
  the live system's 60 MB;
- anything else of GRUB's (`default`, `timeout`).

(GRUB cannot ask a TFTP server whether a file is there, so it simply
reads both; one that is not there costs nothing.)

## The network's side (to set up on the test box's network)

The box's DHCP answer must name the server and the boot file. Two ways:

- **The router's own DHCP**, if it can: "next server" (option 66 / siaddr)
  the TFTP server, "boot file" (option 67) by firmware as above.
- **dnsmasq as proxy DHCP** beside the router, which stays as it is: it
  adds only the boot answer, and serves TFTP itself. For a LAN
  192.168.1.0/24 and the directory in /srv/gibux-netboot, roughly:

      port=0                                   # no DNS
      dhcp-range=192.168.1.0,proxy
      pxe-service=x86PC,"Gibux",boot/grub/i386-pc/core       # (dnsmasq adds .0)
      pxe-service=X86-64_EFI,"Gibux",boot/grub/x86_64-efi/core.efi
      enable-tftp
      tftp-root=/srv/gibux-netboot

  (Not tried on a real network yet: check the names against dnsmasq's
  manual there.) A Synology's DSM has a TFTP server and PXE settings of
  its own as well.

For the HTTP route, any web server over the same directory.

## Checked

In QEMU (its user network has a TFTP server: `-netdev
user,tftp=DIR,bootfile=...`, `-boot n`): BIOS and UEFI (OVMF) each boot
a small initrd from TFTP; `local.cfg` and `mac-MAC.cfg` change the
command line and the initrd, the MAC one only for its machine; the live
system boots by TFTP (slowly: QEMU's TFTP) and by HTTP (`local.cfg`
naming `python3 -m http.server` on the host), to its shell, with DHCP.

## Next: tests on the box, half by themselves

A test is an initrd whose `/init` runs the checks and reports: on the
serial line (another machine reading it), or by HTTP back to the server
(busybox `wget --post-file`). `mac-MAC.cfg` names the test; the box is
powered on (Wake-on-LAN, or a smart plug) and boots it; the server
collects the report. Then the same for the regress checks that can run
on bare metal.
