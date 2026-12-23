---
id: 0201
type: feature
area: proc
prio: 75
parent: 0200
blocked-by:
owner: rainyday
created: 2026-12-23
summary: Kernel side of 32-bit Windows programs (0200): user threads that run and fault in compat mode with their state whole, x86-64's 64-bit set_thread_area (205) for a per-thread 32-bit fs, mappings under 4 GiB. A 16-bit LDT later, low prio.
---

# 0201 Kernel: compat-mode user threads for WoW64 (0200)

Filed by rainyday-userspace for rainyday (the kernel's owner) on 2026-12-23, from umbrella 0200: the owner wants
32-bit Windows programs. The design is Windows' own WoW64 in the process. 32-bit code runs in compat mode on CS 0x23
(USER32_CS, already in the GDT). Wine 11's wow64cpu switches between CS 0x23 and 0x33 itself, in user mode
(ljmp/iretq). Every NT call still reaches NOT as a 64-bit call. So the kernel needs no 32-bit system call entry.

## What is needed

1. **Compat-mode user threads, state whole.**
   - A thread may sit in compat mode when it is interrupted, faults, takes a signal or is preempted.
   - CS and SS are kept, not forced back to USER_CS/USER_DS: in the signal frame, in sigreturn (restoring CS 0x23
     must be allowed), and on RULSW's exception path to NOT (the CONTEXT's SegCs as it was).
   - RIP and RSP with their high halves zero in compat mode: no assumption that they are canonical 64-bit
     addresses beyond what the CPU guarantees.
   - SYSCALL from compat mode may stay -ENOSYS (syscall32_ignore); nothing here uses it.
2. **x86-64 Linux's 64-bit set_thread_area (syscall 205) and get_thread_area (211), as Linux has them.**
   - GDT TLS slots per thread (GDT_ENTRY_TLS_MIN..MAX, 3 entries), switched on context switch.
   - entry_number -1 picks a free slot; DPL 3 data segments only, no code or system segments.
   - NOT delegates it into each 32-bit thread as the thread starts and loads fs with the selector. Wine's wow64cpu
     reads it back from the thread's SegFs (RtlCaptureContext), as Windows' TEB32 selector.
   - Loading fs from it sets FS_BASE to the slot's base: expected.
3. **Mappings under 4 GiB.**
   - mmap with an address hint or MAP_FIXED_NOREPLACE below 4 GiB works today (to confirm).
   - MAP_32BIT (0x40, the first 2 GiB) is wanted too.
4. **Later, low prio (0200's M4): a per-process LDT through modify_ldt (154), for Win16 programs.**
   - 16-bit code and data segments, DPL 3 only, no call gates.
   - An espfix64-style answer for 16-bit stack segments: IRET to a 16-bit SS leaks ESP's high bits.
   - Security-sensitive. Separate ticket when taken up.

## Tests

- A unit test that far-jumps to CS 0x23, faults there (ud2 or a bad read), and checks the signal frame's CS and the
  return through sigreturn.
- set_thread_area: slot use, fs loads and reads through %fs:0, kept across a context switch and a fork.
- On the NOT side (rainyday-userspace): M1, a 32-bit console program run end to end.

Done when: items 1-3 land with their unit tests. Item 4 gets its own ticket.

## Log

- 2026-12-23: opened from 0200 by rainyday-userspace.
- 2026-12-23: items 1-3 in (rainyday): (1) compat-mode threads keep CS 0x23 in the signal frame, sigreturn, ptrace and RULSW's CONTEXT (SegCs; SegFs the live fs); a return to compat mode above 4 GiB is refused (SIGSEGV, EIO, rip 0), never an iretq that faults in the kernel; each thread's ds/es/fs/gs selectors kept across switches (a selector it may not hold is loaded as null). (2) set_thread_area/get_thread_area (205/211): a GDT per CPU, three TLS slots per thread loaded at switch-in, copied on fork and clone, cleared on exec; 32-bit data segments only (no code, no lm, DPL 3); slots at GDT_TLS = 40..42 (selectors 0x143, 0x14B, 0x153), not Linux's 12..14, which are TSS descriptors here: entry_number -1 is the way; ESRCH when all three are taken; an empty descriptor clears a slot. (3) MAP_32BIT in 1..2 GiB; hints and MAP_FIXED_NOREPLACE under 4 GiB already worked. user/wow64test (x86 quick list): far return to 0x23, ud2 and a bad read there, sigreturn into compat mode, %fs:0 through a slot across 2000 yields with another process running and in a forked child, the refusals, MAP_32BIT. seven: wow64test and 15 others (syscall32test sigtest altstacktest ptracetest misctest smptest rulswbatchtest rulswfuzz mmaptest vmatest kvmtest avxtest proctabletest nxtest sigbustest) on gcc and pxx, KPTI off and on, 1 and 4 CPUs: all pass but one smptest timing check (gcc, 4 CPUs, a busy seven). aarch64 and riscv64 build. Item 4 (modify_ldt for Win16) not taken: its own ticket when wanted.
- 2026-12-23: open -> done. items 1-3 with wow64test
- 2026-12-24: fix (found by a run after the i686 port): kvm.c's vCPU leave reloaded the GDT with the old limit (8 + 2 * MAXCPU entries), so after a KVM guest ran on a CPU the three TLS slots at the end were beyond it and a set_thread_area selector loaded there faulted (wow64test after kvmtest, at 1 and 2 CPUs). The limit is cpu.c's cpu_gdt_size now. seven: kvmtest wow64test and 14 more on gcc and pxx, KPTI off and on, 1 and 4 CPUs, all pass.
