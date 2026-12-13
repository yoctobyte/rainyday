---
id: 0073
type: feature
area: dev
prio: 60
parent: 
blocked-by:
owner:
created: 2026-12-04
summary: a hung kernel resets the machine by itself: AMD's SP5100/SB800/FCH TCO watchdog, petted by a kernel thread; for unattended test boxes (ford)
---

# 0073 Hardware watchdog: AMD's chipset TCO timer (sp5100_tco), so a hung kernel reboots unattended

Asked by the owner through poke and pixx-cc (2026-12-04): ford is powered
on once and every test cycle after that is automated; a hung Rainyday
kernel was the one case that still needed the owner. ford's chipset is
AMD Hudson-2 (SMBus 1022:780B), with the TCO watchdog Linux drives in
drivers/watchdog/sp5100_tco.c. With it, a hung kernel resets ford, which
then netboots the active config again.

Done when: on ford, ktest=hang resets the machine by itself and the next
boot comes up from the netboot config; a normal boot runs for hours
without a reset.

Done when: 

## Log

- 2026-12-04: opened.
- 2026-12-04: The driver: kernel/arch/x86_64/sp5100_tco.c, after Linux's sp5100_tco. Found by its SMBus function (1022:780B Hudson-2, 1022:790B FCH before the Zen revisions, 1002:4385 SB800 from revision 0x40), the layout by revision as Linux (EFCH: Hudson-2 from 0x41, FCH from 0x49; else SB800). The power-management registers through 0xCD6/0xCD7: resolution 1 s, decoding on and not disabled; the timer where the chipset decodes it (EFCH: 0xFEB00000 or the ACPI MMIO block's +0xB00, turned on at 0xFEB00000 if neither; SB800: PM 0x48 or the ACPI MMIO block), mapped uncached; the count, reset as the action, running. A kernel thread (FIFO 50) triggers it every timeout/6 s, so a kernel holding the big lock, with interrupts off, or halted by a panic stops petting and the chipset resets the machine. watchdog=N (10..600 s, default 60), watchdog=0 off. Stopped at halt and power off (machine_halt, but not for a panic), and across suspend and hibernation (its PCI function claimed, pci_set_pm hooks; started again on resume, as firmware may reset it). A fired watchdog at boot is said ('the last boot ended by this watchdog') and cleared. ktest=hang: 10 s after init starts, a kernel thread spins holding the big lock: the test for the watchdog (the next boot is the answer). Tried: gcc and pxx build clean; QEMU (no such chipset) boots as before, watchdog=5 refused with a warning. Not yet tried on ford: needs a boot of a Rainyday config there (pixx's, or ours with ktest=hang).
- 2026-12-04: ktest=hang only when a hardware watchdog is running (arch_watchdog_running; xtensa: none), so a ford whose chipset has it off does not stay hung for the owner; QEMU: 'hang not done'. gcc, pxx and the esp32s3 build compile. ford configs made (netboot root, not the repo): mac-<ford>.cfg.rainyday-wdhang (ktest=hang) and .rainyday-wd (normal boot), kernel /boot/rainyday-wd.elf; hw.sh's report greps sp5100 and ktest lines. Slot agreed with pixx-7c: after pixx-xfce's report, then the active config goes back to pixx-xfce.
- 2026-12-05: poke-bc/owner: add Intel TCO (iTCO, PCH LPC 8086:9cc3 on the NUC) to the scope: a headless box's hangs (see the NUC benchmark ticket) would self-heal.
- 2026-12-05: Intel's TCO watchdog (v2) added: kernel/arch/x86_64/itco.c, for ICH9 (QEMU q35), Cougar/Panther/Lynx/Wildcat Point and -LP (the NUC's 9cc3); NO_REBOOT cleared in GCS, TCO_EN's SMI off, petted by a kernel thread, watchdog=N shared with sp5100_tco. QEMU q35: ktest=hang watchdog=10 resets ~19 s after the hang (one to two timeouts); without the hang, alive past 45 s.
- 2026-12-11: NUC (Intel iTCO, Wildcat Point-LP 9cc3), head 393aac0 (full mklive): found ('itco: ... TCO at 0x1860, 60 s, petted by the kernel'). A temporary GRUB entry with ktest=hang, booted once (removed afterwards; grub.cfg as before): the hang at 02:11:43, the NUC reset by itself and was back in Alpine (the one-shot's return) at 02:12:49, within one 60 s timeout plus a boot. The next Rainyday boot did not say 'ended by this watchdog': Alpine's iTCO_wdt, loaded in between, clears the status at probe. A long normal boot: soaking now on the NUC. Left: ford (AMD sp5100) needs a slot with pixx (the configs are made: rainyday-wdhang, rainyday-wd).
- 2026-12-11: NUC (Intel; iTCO watchdog through the kernel's petter): head kernel (bc0baab era) soaked 3.26 h in Rainyday with USB load, no reset. The 12-08 soak's unexplained reset came at 2.8 h; not seen again.
- 2026-12-13: Ford (SB800 TCO), head c6eb5ea: 'sp5100_tco: SB800 at 0xfec000f0, 60 s, petted by the kernel'. A one-shot config with ktest=hang (the normal one put back right after GRUB fetched it): userland up 14:42:56, hung ~10 s later; ford reset by itself and netbooted again at 14:43:54, and the normal boot came up. A normal boot: no reset in 10 min; a 2 h soak is running.
