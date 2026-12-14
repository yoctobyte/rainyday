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

Seen 2026-12-07 (0084's NOT-on-X test on ford; netboot config not-xfce = pixx-xfce with only the kernel swapped: the pxx build at c0d12c7):
- pixx's run loop polls pixx-cmd.sh every 6-7 s on ea96fbf; on c0d12c7 every 20-40 s from the start, then not at all (~4 min after it began a download).
- ping 400-1200 ms with loss, then 75% loss. Plexus's TCP view of a 4 MB HTTP download to ford: rtt 6 s (min 0.64 s), receive-window limited 72% of the time, ~7 KB/s: ford's receiving side starved, not the wire.
- Before NOT ran: the bundle never finished, so neither not nor a Windows program ran. Both boots the same (the first one hung the same way at the same step).
- The NUC (Intel, Alpine graphics root in a tmpfs, Xorg on fbdev) on the same kernel source: fine all day. So: AMD/ford hardware, or pixx's desktop stack (drmhost/amdgpu, usbhid, the XFCE session) on the newer kernel.
- 68 kernel commits in ea96fbf..c0d12c7.

Next: reproduce in QEMU with pixx's image (pixx-alpine-desktop) and the current kernel, see whether it starves there; else bisect on ford (each hang needs the owner's power button: few, well-chosen steps; or a watchdog config first, rainyday-wd).

Done when: the current kernel runs pixx's XFCE image on ford at ea96fbf's speed.

## Log

- 2026-12-07: opened.
- 2026-12-07: QEMU (pixx's image, virtio-gpu desktop, e1000): the current kernel and pixx's 12-05 kernel alike, 4 MB in 0.3 s, load 0: not reproduced; ford-specific. Baseline correction: pixx's ford kernel is the 12-05 07:17 build (about f2943ef; it already has sp5100_tco, whose petter sleeps 10 s: not it); range f2943ef..c0d12c7, ~16 kernel commits. CPU clock (0e070f8) is Intel-only. Ford-only paths left: rumpnic RTL8168, OHCI USB (usbfs/rumpusb 546a6bf), radeon, no IOMMU; and the TCP rework (73b919f) under ford's timing. Next on ford: an early top + /proc/interrupts report.
- 2026-12-12: Ford is back, on Tuya plug PM4 with the BIOS set to power on after power loss, so it can be power-cycled remotely (15 s off). Findings:
  - The baseline, c0d12c7 under nnt-xfce, one minute after boot: 77% kernel time, 27 processes runnable (drmhost-radeon, every usbhid), loadavg reading 0.00 (a separate bug), a 1.5 MB download in 24 s.
  - Head did not come up at all on this image. A bisect over gcc builds found 4493ddc, the vDSO: the image's static rumpnic is from before 50e37bb and crashes at start under any vDSO, so ford had no network. New boot option vdso=0 (Linux's) gives no process a vDSO. Head with vdso=0 comes up on ford in 45 s, idle 98.8%, polling every 5 s. But pixx's XFCE session died about 12 s after boot (Wnck: default_icon_at_size: assertion failed (base); the session ends, X exits), so that boot has no desktop and the grind can't show.
  - 5aeba08 and 60b7c59 (with vdso=0 where needed) come up, then stop answering within about 3 minutes without posting their status: the grind.
  - pixx's own kernel (pixx-rainyday.elf, 12-04) did NOT come up twice from a cold PM4 boot today (it fetched the kernel and initrd, then nothing). So "pixx's kernel is fine" no longer holds as a baseline, or ford's cold boots are flaky under this image. Left ford on nnt-xfce (c0d12c7), which comes up.
  - Next: a fresh pixx image with current drivers (rumpnic after 50e37bb), so there's no vdso=0 and no 11-26 userland. Then measure the grind with the desktop up, using an early probe through pixx-cmd.sh. Don't bisect on single boots: they aren't reliable here.
- 2026-12-13: Ford by hand (PM4, owner OK), head c6eb5ea (gcc):
  - pixx's new 1213 image (drivers by pxx d7f056e5cf at fcf2e5b) does not come up on ford under any kernel: head, head with vdso=0, and c0d12c7 all give no network, so no report. The same image with our gcc rumpnic (head) laid over it as a second cpio comes up in ~60 s. So the pxx-built rumpnic fails on ford's RTL8168; QEMU has no re(4) device, so pixx's QEMU runs can't see it. Told pixx-7c.
  - With that image: XFCE up (xfwm4, panel), and no grind. At 33 s 92% idle; at 2.4 and 9.3 min 97% idle; a 1.5 MB download in 0.16-0.21 s (c0d12c7: 77% kernel time and 24 s). A 2 h soak is running (probes every 10 min).
- 2026-12-13 (2): "no network" on ford, with pixx-7c (single PM4 cold boots, 300-400 s each; ford's cold boots vary 30-270 s to network and are sometimes flaky, so single results are weak):
  - Not rumpnic: 1212 with 1213's pxx rumpnic (1212x) has network on c0d12c7; the pxx bisect (rounds of 3) was abandoned as built from mixed drivers.
  - One-driver swaps into 1212x on c0d12c7: usbhid yes, gpud yes, drmhost (fcf2e5b) no, twice. pixx's rc.live ran gpud synchronously before ifup (fixed in pixx bc3cb77: in the background); 1213c (that fix) still had no network on head and on c0d12c7.
  - With 1213c and gpud started 600 s late (an rc.live overlay): network in 32 s, and at 600 s drmhost-radeon served card0 ('the console on the driver's buffer') and the system stayed up (probes every 15 s through 900 s). So 1213's drmhost works when it starts after the network; started at boot alongside rumpnic, the network never comes. Interrupts looked normal (the NIC on its own MSI vector).
  - Kernel side, with 1212 (drmhost of 85e17e1) and vdso=0: 9ab5274, 71062e6, 422f276, bf2ac5d, 9416009 yes; 654ad03, fe9c3d1, head no: the three 0087 DRM commits (0e629b4, 50a8f0b, 90c1fd3) lie between; not narrowed (built: /boot/bis-*.elf on the netboot root). A timing effect fits both sides (the drmhost build and the kernel's DRM call path change when the two drivers' startups overlap).
  - Next: a deterministic order on ford (drmhost first, rumpnic held until it serves card0; then the reverse), with the kernel log kept to a RAM file posted once the network is up; then 0e629b4/50a8f0b/90c1fd3 each, repeated.
  - Also seen: a SysRq 't' dump every 10 s from 30 s after boot left 1212x without network (not followed up).
- 2026-12-13: ford, 2026-12-13 evening: ce5cfe9 (head) with 1213c-late2 (gpud 600 s late) has no network either (with and without ramoops), so it is not only drmhost's start alongside rumpnic. 9416009 (+pstore) with 1213c-late2: none too; c0d12c7 with it, which had network at 18:47, had none at 21:38 (4 cold boots in a row without network; Alpine right after: up in 54 s): ford's cold boots are worse than thought. Its kernel log after a watchdog reset can now be read (0148): the next step is ktest=hang at ~60 s on a failing boot, then Alpine reads why.
- 2026-12-14: 2026-12-14: found, with the RAM crash log (0148: ktest=hangN, Alpine reads the log after the watchdog's reset) and a debug kernel (not committed): no eth0 because rumpnic (the 1213 image's, pxx-built) panics at every start, ~once a second for minutes (init respawns it). The chain: rumpnic drops to drv-net after rump_init; pxx's crtl setxid broadcast tgkills each thread with signal 63 (CRTL_SETXID_SIG, pthread.c); a rump thread in nanosleep gets EINTR (right, as Linux); pxx's crtl nanosleep (time.c) returns the raw syscall result, -4, not -1 with errno EINTR, and zeroes rem; librumpuser's rumpuser_clock_sleep loops only on -1/EINTR, so kpause's KASSERT(rv == 0) (emul.c:151) panics the rump kernel. Not the kernel's: our nanosleep returns -EINTR and a right remainder. Why kernels differ (c0d12c7 fine, head not): timing (which thread sleeps when the broadcast comes; 50a8f0b's exact short sleeps make kpause's sleeps short and frequent); ford's flaky cold boots the same race. Fix belongs in pxx's crtl (nanosleep: -1/errno, rem from the kernel); until then, the gcc-built rumpnic or dropping privileges before rump_init. Reported to pxx and pixx-7c.
- 2026-12-14: check: head 320adb4 with pixx's 1214gcc image (1213 with the gcc-built rumpnic and usbhid of fcf2e5b): 3 cold boots in a row (PM4), network after 42 s each. pxx's crtl fix (nanosleep: -1/errno, the kernel's rem) is 419c2c2aa9 on pxx's branch claude/nanosleep; to check again with a pxx-rumpnic image once it is on master.
- 2026-12-14: closed: head 320adb4 with pixx's 1214pxx image (rumpnic and usbhid by pxx c3167d963b, the nanosleep fix; sha fbce7785…): 3 cold boots in a row on ford, network after 39, 39, 43 s.
- 2026-12-14: open -> done.
