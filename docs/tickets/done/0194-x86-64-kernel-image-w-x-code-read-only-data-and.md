---
id: 0194
type: hardening
area: arch
prio: 1
parent: 0015
blocked-by:
owner:
created: 2026-12-24
summary: x86-64: the kernel image is mapped writable and executable as a whole (boot.S's kernel window), and so is its alias in the direct map: code can be overwritten, data run. Found by the ports session (doing the same for i686).
---

# 0194 x86-64 kernel image W^X: code read-only, data and the direct map not executable

What and why.

Done when: 

## Log

- 2026-12-24: opened.
- 2026-12-24: 12-24: the main part. vm_protect_image (arch/x86_64/vm.c), once on the boot CPU before the others start: in the kernel window (4 KiB pages) the code and read-only data, from __executable_start to the page of kernel_delta, lose write; everything else there (data, bss, the rest of the 64 MiB) gets no-execute. The direct map's 0..4 GiB (boot.S's 2 MiB pages) gets no-execute, and the few 2 MiB pages over the image's code become 4 KiB ones whose code pages lose write. Nothing writes to kernel code at run time (the CPU and S3 trampoline is patched in its copy at 0x7000). The trampoline used to run through boot.S's first PD, the direct map's: it now has its own identity tables (the first 2 MiB executable, the rest of the first GiB not). pxx links without a script and has no symbol for the code's end: arch/x86_64/image-check.sh runs after every link (gcc and pxx) and fails it unless kernel_delta's page is the writable segment's first; the first pxx images had no post-link check at all. ktest=imagewx walks the tables as the CPU does. Tests: ktest=imagewx ok on gcc (1 and 4 CPUs) and pxx (4); gcc's quick list 148/148 at 4 CPUs; 9 units with pti=on; 15 on pxx; check-units. vdsotest failed once along the way, not because of this (5/5 with and without on its own): its 'bad clock' -100 is pid 12's thread clock, valid when the test is pid 12; now -1. Left: the direct map above 4 GiB (arch_direct_map) still runs code (nx_supported is known by then; to be done with the next look), and the trampoline's own tables map the first GiB writable.
- 2026-12-24: open -> done.
- 2026-12-24: done -> open.
- 2026-12-24: 12-24: the direct map above 4 GiB (arch_direct_map, 1 GiB or 2 MiB pages) no longer runs code either (nx_supported is known by then: cpu_init in arch_init_early, before pmm_init); ktest=imagewx also looks at the first address past 4 GiB when it is mapped. ktest=imagewx ok with -m 6G on gcc and pxx; 8 units (oomtest, kvmtest, thptest, mmaptest ...) with -m 6G; i686 and x86-64 build. Left: the trampoline's own identity map keeps its first 2 MiB writable and executable (only the AP and S3 start run on it).
- 2026-12-24: 12-24: the start-up map (vm_tramp_tables) runs code from one 4 KiB page now, the trampoline's at 0x7000, not the first 2 MiB: the rest of the first GiB is writable data. That page stays writable as well: the far jump to 64-bit code loads CS with paging on, and the CPU then sets the accessed bit in the trampoline's GDT (type 0x9A), on that page, with no fault handler yet. 8 CPUs online with ktest=imagewx ok (gcc). Nothing left of the ticket's findings.
- 2026-12-24: open -> done.
