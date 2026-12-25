---
id: 0218
type: feature
area: proc
prio: 80
parent: 0200
blocked-by:
owner:
created: 2026-12-26
summary: 0200's M4, owner 12-23: low prio. Win16 needs a kernel LDT (rainyday's); DOS programs need an emulator (DOSBox as a Linux program is the cheap way).
---

# 0218 16-bit programs: Win16 under a kernel LDT, old installers' 16-bit stubs, DOS through DOSBox

0200's child 9 and M4: its notes there say what each part needs. In short:

- Win16 (16-bit protected mode) runs natively in compat mode with an LDT, as Wine 11's WoW64 does (krnl386.exe16,
  winevdm). That needs a kernel LDT (rainyday's: modify_ldt with 16-bit segments, DPL 3 only, no call gates, an
  espfix64-style fix for 16-bit stacks). Security-sensitive.
- Old installers' 16-bit stubs (InstallShield, ACME): swapped for 32-bit equivalents as 64-bit Windows does, or run
  under Win16.
- DOS (real mode): long mode has no virtual-8086 mode. DOSBox(-X) as a Linux program, no kernel work.

Owner 12-23: "relevant to installers and some old database stuff, low prio".

Done when: a Win16 program and a DOS program each run to a checked output, in the suite or apps-check.

## Log

- 2026-12-26: opened.
