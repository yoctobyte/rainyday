---
id: 0231
type: bug
area: proc
prio: 3
parent: 0083
blocked-by:
owner:
created: 2026-12-28
summary: Neovim 0.13: LuaJIT faults reading a stray address, then an exception nothing handles
---

# 0231 Neovim's LuaJIT crashes under NOT

What and why.

Done when: 

## Log

- 2026-12-28: opened.
- 2026-12-28: 12-28: apps-check neovim (Neovim 0.13 headless). Imports now resolve (impfix's API sets, not-winrt's dbgcore.dll) and libuv's pipes attach (FILE_SKIP_COMPLETION_PORT_ON_SUCCESS kept). Then lua51.dll+0x619ed reads a stray address (0x1c816c4c8, 0x7f22a1e96240: in no mapping; rdx 0x56107188d19b, hash-like), stack lua51+0x2d7c3, +0x4c322, +0x6030d, +0x60e6a, ucrtbase+0xb5748; next an exception 0xf3ed5b20 raised at kernel32+0x7309 (RaiseException) goes unhandled. LuaJIT on x64 Windows throws its errors as SEH exceptions and unwinds through its own frames' unwind data: suspect ReactOS's x64 unwinder (RtlUnwindEx/RtlVirtualUnwind) on LuaJIT's frames, or a value LuaJIT expects from the first fault's handling. Trace job 20261228-082619-34f8 (NOT_TRACE with the VM calls: nothing odd around it). Next: disassemble lua51.dll at 0x619ed and 0x2d7c3; a LuaJIT test program (pcall(error)) under NOT.
- 2026-12-30: 12-30: on sys-ak (patches through 0089) Neovim 0.13 headless passes (job 8b2b): the LuaJIT fault no longer happens. It deletes a line, writes nv.txt, and a Lua script prints '42 1' (has('win32') = 1). Most likely fixed by 0086's unwinder fixes or 0087/0088. The first run (75ef) missed it only because nvim's last message ends without a newline; apps-check now prints its status on a line of its own. Seen in passing: nvim shows C:/apps/nv.txt as '~:/apps/nv.txt' (its home-directory shortening, HOME presumably C:; cosmetic).
- 2026-12-30: open -> done. Neovim 0.13 headless passes on sys-ak (job 8b2b)
