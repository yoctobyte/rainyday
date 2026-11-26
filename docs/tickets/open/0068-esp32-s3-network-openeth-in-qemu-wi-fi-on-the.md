---
id: 0068
type: feature
area: esp32
prio: 30
parent: 
blocked-by:
owner:
created: 2026-11-27
summary: stages 5-6 of 0014: openeth in QEMU, then Wi-Fi through the radio blobs (the user's call on shipping them)
---

# 0068 ESP32-S3 network: openeth in QEMU, Wi-Fi on the board

Stages 5 and 6 of 0014 (closed when its done-when was met: a shell on the
serial console, programs from flash, regress booting both kernels).

- **openeth in QEMU**: Espressif's QEMU emulates an OpenCores Ethernet MAC
  (`-nic user,model=open_eth`) at its documented address; a driver in
  the kernel's net stack (or gated, as the PC's NICs), DHCP, a ping and a
  TCP connection from a program.
- **Wi-Fi on the board**: the closed radio blobs reach the OS through
  `wifi_osi_funcs_t` (notes: ~/rainyday-payload/esp32/wifi-osi.md).
  Whether Rainyday images may carry them is the user's decision, asked
  when this starts (0014's decisions).
- Also open from 0014: quad PSRAM (the SuperMini's), shared code or XIP
  for programs that are not linked at fixed addresses (pipelines of PIE
  programs: each copy in PSRAM), the pxx register allocator for code size
  (pxx's side).

Done when: in QEMU, an S3 program talks TCP and UDP over openeth, both
kernels, in regress (done); Wi-Fi after the user's decision on the blobs.

## Log

- 2026-11-27: opened.
- 2026-11-27: openeth (arch/xtensa/openeth.c): QEMU's OpenCores MAC at 0x600CD000 (found by info mtree), interrupt source 0 (QEMU's esp32s3.c wires it to ETS_ETH_MAC_INTR_SOURCE, an alias of the Wi-Fi MAC's); probed by MODER's reset value, 2 TX and 6 RX buffers in SRAM (16 KiB, only when found), eth0 with QEMU's 10.0.2.15 as on the PC. tests/xtensa/net.c: TCP to a host server (a reply over one segment) and a UDP echo; in esp32test (11/11, gcc and pxx kernels), so in regress. Warning-clean on both toolchains.
