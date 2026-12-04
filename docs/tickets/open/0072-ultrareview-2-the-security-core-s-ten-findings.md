---
id: 0072
type: bug
area: security
prio: 85
parent: 0015
blocked-by:
owner:
created: 2026-12-04
summary: 
---

# 0072 Ultrareview 2: the security core's ten findings

What and why.

Done when: 

## Log

- 2026-12-04: opened.
- 2026-12-04: Ultrareview 2 (2026-12-04) on review/core (base 6a7868b: the security core's files at 47fdc22 under main's tree; 42 files, 7.3k lines): ten findings, all verified against the code before a fix.
- 2026-12-04: Fixed (1/10): vga_decoder gave the legacy VGA ports to any display-class (0x03xx) gated function on bus 0, so a driver of a second card (virtio-gpu, a bochs-display, a second VGA) could reach the boot console card's ports. Now only a VGA-compatible device (class 0x030000) in the range a bridge forwards VGA to (the innermost), else bus 0, and only when it is the one VGA-compatible device there, gated or not. vgagatetest NONE=1 (a second std VGA and a bochs-display beside it: none of the four gated devices has the ports; fails on the old code), in precommit.
