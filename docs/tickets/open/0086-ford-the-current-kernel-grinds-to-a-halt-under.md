---
id: 0086
type: bug
area: proc
prio: 1
parent: 
blocked-by:
owner:
created: 2026-12-07
summary: on ford (AMD A10, RTL8168 via rumpnic, pixx's Alpine XFCE image) the kernel at c0d12c7 slows until it stops answering; pixx's ea96fbf kernel on the same image runs fine
---

# 0086 ford: the current kernel grinds to a halt under pixx's XFCE image (ea96fbf was fine)

Seen 2026-12-07 (0084's NNT-on-X test on ford; netboot config nnt-xfce = pixx-xfce with only the kernel swapped: the pxx build at c0d12c7):
- pixx's run loop polls pixx-cmd.sh every 6-7 s on ea96fbf; on c0d12c7 every 20-40 s from the start, then not at all (~4 min after it began a download).
- ping 400-1200 ms with loss, then 75% loss. Plexus's TCP view of a 4 MB HTTP download to ford: rtt 6 s (min 0.64 s), receive-window limited 72% of the time, ~7 KB/s: ford's receiving side starved, not the wire.
- Before NNT ran: the bundle never finished, so neither nnt nor a Windows program ran. Both boots the same (the first one hung the same way at the same step).
- The NUC (Intel, Alpine graphics root in a tmpfs, Xorg on fbdev) on the same kernel source: fine all day. So: AMD/ford hardware, or pixx's desktop stack (drmhost/amdgpu, usbhid, the XFCE session) on the newer kernel.
- 68 kernel commits in ea96fbf..c0d12c7.

Next: reproduce in QEMU with pixx's image (pixx-alpine-desktop) and the current kernel, see whether it starves there; else bisect on ford (each hang needs the owner's power button: few, well-chosen steps; or a watchdog config first, rainyday-wd).

Done when: the current kernel runs pixx's XFCE image on ford at ea96fbf's speed.

## Log

- 2026-12-07: opened.
- 2026-12-07: QEMU (pixx's image, virtio-gpu desktop, e1000): the current kernel and pixx's 12-05 kernel alike, 4 MB in 0.3 s, load 0: not reproduced; ford-specific. Baseline correction: pixx's ford kernel is the 12-05 07:17 build (about f2943ef; it already has sp5100_tco, whose petter sleeps 10 s: not it); range f2943ef..c0d12c7, ~16 kernel commits. CPU clock (0e070f8) is Intel-only. Ford-only paths left: rumpnic RTL8168, OHCI USB (usbfs/rumpusb 546a6bf), radeon, no IOMMU; and the TCP rework (73b919f) under ford's timing. Next on ford: an early top + /proc/interrupts report.
