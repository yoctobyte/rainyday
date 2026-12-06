---
id: 0083
type: research
area: proc
prio: 10
parent:
blocked-by:
owner:
created: 2026-12-06
summary: Parked wish (owner, not scheduled): RULSW, "Rainyday Unix-Like Subsystem for Windows" (WSL mirrored), an optional NT personality: PE executables run as native NT processes on Rainyday, with the ReactOS userland (ntdll, kernel32, ...) on top; win32k as a userland server, not in the kernel. A build option, not a fifth wheel.
---

# 0083 RULSW: Rainyday Unix-Like Subsystem for Windows (an NT personality with the ReactOS userland)

The name is the owner's (2026-12-06): the WSL pattern mirrored, "[host]
Subsystem for [guest programs]". Unix-like because UNIX and POSIX are
trademarks (and NT's "POSIX subsystem", PSXSS, meant the opposite). Inside
the kernel it stays the NT personality (abi=nt).

RULSW is the working name; the final name is open. Candidates: RULPES,
RULSPE (PE as the file format, which avoids the Windows/NT trademarks),
RUPE, RSPE; word names Awning, Pane, Umbrella, Puddle. Rejected: RULSN and
RULSNT (unpronounceable), PSW/POSIX (a trademark, and NT's PSXSS meant
the opposite).

Owner's idea and direction, 2026-12-06 (drafted by poke-bc from a discussion
with the owner). **Parked: a wish, not scheduled. Don't start it without the
owner's go.**

## Goal

Every Joe's daily Windows app (editors, office-type tools, utilities,
console programs) running on Rainyday as a native NT process. **Not** a goal:
games, FPS, anti-cheat, DirectX performance.

## Decisions already made by the owner

- **Optional.** A build option of the kernel (the NT personality) plus a
  separate userland package (the ReactOS DLLs). A normal or small install
  without it carries zero overhead: no table, no PE loader, no code. Fits
  the profile builds of 0004.
- **No Wine as the base layer.** Wine on Rainyday's Linux ABI works without
  kernel help, and is a fine *test* of the Linux ABI, but Wine plus kernel
  support (ntsync, syscall user dispatch) stacks two translation layers and
  is the most cumbersome. The clean, "native" route is a real NT personality
  with the ReactOS userland. (ReactOS itself imports many of Wine's higher
  DLLs, so Wine's work still comes along, without Wine's Unix layer.)
- **GUI out of the kernel.** NT's win32k-in-kernel is a design flaw (little
  real performance gain). Here win32k becomes a userland server, like
  Rainyday's drivers, with panorama (or any display server) behind it.
- **Licensing is not a concern.** As everywhere in Rainyday (PROVENANCE.md):
  link to sources, people build from source.
- It may also help ReactOS: their userland on a second, independent kernel
  shows bugs their own kernel hides.

## How processes are told apart

- At exec, by file format: `\x7fELF` -> Linux personality; `MZ` + `PE\0\0`
  -> NT personality. The loader sets the process's personality.
- Every syscall dispatches via the current process's table
  (`current->abi->table[nr]`); numbers overlap between Linux and NT, so never
  by number. (FreeBSD sysentvec, illumos brands, WSL1 pico processes.)
- The NT personality also decides what a process gets at creation: handle
  table instead of fds, PEB/TEB, NT address-space layout, no fork
  (CreateProcess semantics).
- Open design question: crossing over (a Linux shell starting a .exe and
  the reverse), and what is inherited across that exec.
- Mixed processes (PE code making NT syscalls inside a Linux process, the
  Wine case) are out of scope for this route.

## Steps, roughly in order

1. NT personality as a build option: a per-process syscall table, an NT
   object manager core (handles, events, sections, files, processes,
   threads), all stubbed outside the build profile.
2. PE loader (PE32+, then the 32-bit question below).
3. Generate the NT syscall table from ReactOS's own syscall list
   (sysfuncs.lst / the generated stubs) so ReactOS's ntdll runs unmodified.
4. ReactOS ntdll + kernel32 + the console subsystem: console programs
   first. Test material: pxx already builds Windows programs (`--os=nt`).
5. **The 32-bit question, to decide early.** ReactOS is mature mainly on
   i386; its amd64 build lags. Either (a) follow or help ReactOS amd64, or
   (b) give Rainyday 32-bit NT processes under the 64-bit kernel (WoW64
   style: compat-mode code segments, a 32-bit syscall entry), which also
   opens the huge body of older 32-bit Windows software.
6. win32k as a userland server (windows, GDI, input) behind a display
   server; then user32/gdi32 from ReactOS against it.
7. Later, maybe: NT drivers in userland, in Rainyday's driver model.

## Prior art

Longene / Linux Unified Kernel (NT personality in Linux, ~2006-2014, dead),
ReactOS, Darling (macOS on Linux), FreeBSD's Linuxulator, illumos LX zones,
WSL1, Linux ntsync (6.14) and Syscall User Dispatch (5.11), NDISwrapper,
loadlibrary.

Done when (if it is ever picked up): a console PE program (pxx `--os=nt`)
runs under the NT personality with ReactOS's unmodified ntdll and kernel32,
on the gcc and pxx kernels; and a kernel built without the option is
byte-for-byte free of it (make check-units).

## Log

- 2026-12-06: opened, parked (the owner's wish, via poke-bc's draft; not scheduled).
- 2026-12-06: named RULSW by the owner (via poke-bc); the kernel side stays "the NT personality" (abi=nt).
- 2026-12-06: RULSW is the working name, the final one open; the candidates noted (owner, via poke-bc).
