# Hardware wishlist for the CPU ports (ticket 0167)

Asked for by the owner on 2026-12-23. Every port so far has run in QEMU only. Board details here are from memory:
check the exact model and revision before buying. Second-hand is fine for all of them.

Always useful: a USB serial adapter for 3.3 V (never 5 V on these boards), and a board that can start from the network or an SD card.

| Prio | For | Board | Why this one | Watch out |
|---|---|---|---|---|
| 1 | aarch64 | Raspberry Pi 4 | UEFI firmware with ACPI exists for it, which the port can start from | its Ethernet, SD and USB want drivers or a check |
| 1 | ARMv7 | Orange Pi One or PC (Allwinner H3) | Cortex-A7: has LPAE, the usual interrupt controller and timer | Ethernet and SD drivers to write |
| 1 | ARMv6 | Raspberry Pi Zero W | the target the owner named | no Ethernet: serial and SD first. |
| 2 | riscv64 | VisionFive 2 (JH7110) | PCIe with an M.2 slot, so our NVMe driver has something to do | its PCIe bridge and Ethernet want drivers |
| 2 | MIPS, big-endian | a TP-Link WR1043ND | an Atheros router that OpenWrt knows well | 32 or 64 MB of RAM, by revision; needs a serial header soldered |
| 3 | MIPS, little-endian | a router with MediaTek MT7621 (e.g. Ubiquiti EdgeRouter X) | the common newer MIPS router | flash and Ethernet drivers |
| 3 | riscv32 | none known with an MMU | QEMU only; the ESP32-C3 has no MMU | |
| 4 | loongarch64, ppc64le, s390x | none: dear | a cloud machine or an account on somebody's would do (s390x: its large pages have never run, QEMU emulates none) | |

Nothing to buy: **i686** (any 64-bit PC starts a 32-bit kernel: the NUC and ford, on their usual terms; an old
Pentium-class machine would later test what those cannot, such as a CPU without PAE or NX).
