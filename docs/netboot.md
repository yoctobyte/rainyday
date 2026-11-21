# Network boot (PXE)

For test boxes: a machine boots Rainyday from the network, so a new kernel
or a test needs no USB stick, and a machine can be told what to run
next by a file on the server.

## The server's directory

    tools/mknetboot.sh KERNEL INITRD DIR [CMDLINE]
    NETDIR=DIR tools/mklive.sh KERNEL USERLAND OUT.iso     (the live system)

DIR is a TFTP root: GRUB's network images (`grub-mknetdir`, BIOS and
UEFI), `boot/rainyday.elf`, `boot/initrd` and `boot/grub/grub.cfg`, the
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

- `rainyday_cmdline`: the kernel's command line; `rainyday_extra`: more of it;
- `rainyday_initrd`: another initrd on the server (a test's);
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
  192.168.1.0/24 and the directory in /srv/rainyday-netboot, roughly:

      port=0                                   # no DNS
      dhcp-range=192.168.1.0,proxy
      pxe-service=x86PC,"Rainyday",boot/grub/i386-pc/core       # (dnsmasq adds .0)
      pxe-service=X86-64_EFI,"Rainyday",boot/grub/x86_64-efi/core.efi
      enable-tftp
      tftp-root=/srv/rainyday-netboot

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

## Tests on the box, half by themselves

The live system runs a job named on its command line (`/etc/rc.run`,
once the network has a default route):

- `rainyday.run=URL`: a shell script fetched and run;
- `rainyday.report=URL`: what it printed, and its exit status, POSTed there;
- `rainyday.poweroff=1`: then the machine off.
- `rainyday.reboot=1`: or restarted instead (a test box that goes back to its own system by itself, GRUB's `next_entry` from `grub-reboot`, say).

Each step is a line on the console (`rainyday.run: ...`). The kernel leaves
dotted words alone, as Linux does a module's parameters.

`tools/netboot-serve.py DIR [PORT] [ADDRESS]` is the server for it: DIR
by HTTP (kernel, initrd, the tests' scripts), and each POST to
`/report/NAME` kept as `DIR/reports/NAME-DATE-TIME.txt`. So for a box
whose card has MAC 00:11:22:33:44:55, with the server at 192.168.1.10:

    boot/grub/local.cfg:
        set root=(http,192.168.1.10:8069)
    boot/grub/mac-00:11:22:33:44:55.cfg:
        set rainyday_extra="rainyday.run=http://192.168.1.10:8069/tests/hw.sh rainyday.report=http://192.168.1.10:8069/report/box1 rainyday.poweroff=1"
    tests/hw.sh:
        rainyday-hwreport

and the box powered on (by hand, Wake-on-LAN, a smart plug) boots, runs
the test, reports and switches itself off. Checked in QEMU, the whole
round in 26 s: PXE, kernel and initrd by HTTP, the script fetched, run
(rainyday-hwreport), its report kept, the machine off. (`rainyday_extra` is
added to the command line; `rainyday_cmdline` would replace the live
system's own, which gates the USB controllers.)

Next: the regress checks that can run on bare metal as such scripts, and
power control for a box that cannot wake by itself.
