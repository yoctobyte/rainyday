# NOT: the owner's decisions so far

Collected from the kernel session's notes when NOT got its own session
(2026-12-10). Each line is the owner's own choice; don't reopen them.

## Name
- 2026-12-08: "NT" → "OT" (old technology) in our names, so NNT is NOT
  (not/, /bin/not, NOT_DISPLAY, log prefixes, WM_CLASS "not"). The ABI's
  own names stay (NtXxx, ntdll, ReactOS identifiers). In renames, watch
  for C escapes like "\nnt_stub" and ps tricks like '[n]nt'.

## Shape (M4, 2026-12-07)
- NOT has its own win32k: a plain rewrite against ReactOS's interface
  (its x64 NtUser*/NtGdi* numbering, the shared structures its user32
  reads), so ReactOS's user32/gdi32 run unmodified. Wine's win32u route
  is out. Leaf parts (fonts, a 2D rasterizer) may be borrowed.
- Display backends are separate helper processes (not-x11, not-wl),
  dynamically linked against libxcb/libwayland-client, talking to a
  static NOT over a socket (pixels as memfds). Both X11 and Wayland are
  wanted; driving DRM/fb directly is optional; "the whole desktop in one
  window" is not now.
- Implement the open list straight through, with tests. Don't steer by
  trying real apps.
- Menus belong to win32k, with the model kept apart from how it is shown
  (so a global menu bar or the host desktop's can come later).
- Dialogs and common dialogs: the host desktop's where possible (portal,
  zenity, kdialog: "fill in the void"); comctl32 and the rest as needed.
- Windows float where they ask. Fitting them in is the window manager's
  job. NOT works with any WM, with a graceful fallback (ICCCM/EWMH);
  Panorama extras only when $PANORAMA_STATE answers.

## Look
- 2026-12-08: NOT's own text and the system faces it substitutes
  (Tahoma, MS Sans Serif, MS Shell Dlg, System) default to OpenDyslexic.
  Faces an app names stay as asked. Configurable (NOT_UI_FONT=none).
- 2026-12-10, tab overlap: "scale dialogs". Dialog units follow the real
  face; apps with fixed-pixel layouts get marked patches (taskmgr,
  msconfig: not/reactos/0006, 0007).
- 2026-12-10 (passed on by poke on 12-12): NOT follows the host's own
  settings: keyboard layout and layout switching, locale, time zone,
  fonts/DPI and colours come from the host desktop, live where the host
  changes them, with no ReactOS tool (input.dll, intl.cpl, timedate.cpl)
  running in the background. (How this fits the OpenDyslexic default
  above is on the open-questions list.)

## Patching
- ReactOS/Wine userland may be forked and patched, but only as marked
  patch files (not/reactos/NNNN-*.patch, applied by tools/ros-build.sh,
  each with a "Rainyday:" comment saying why). Unpatched ReactOS must keep
  working: each patch falls back to ReactOS's own way.
- Third-party *drivers* are never patched unless unavoidable (kernel side).

## Scope (2026-12-10)
- NT processes all being Administrator is fine (NT's idea only, no Linux
  root). No per-user SAM accounts.
- Console graphics buffers (NTVDM's) are not to be done.
- Kernel bugs found through NOT get their own kernel tickets (e.g. 0092,
  0093); NOT gaps stay in NOT tickets.
- There is no M6. 0083's plan is M0–M5; M5 (Wine's higher DLLs,
  everyday apps) is not broken down yet.
- Throughput counts, CPU overhead barely does.

## Executable heap (2026-12-12, morning-list question 6)
- Approved as is: only heaps created with HEAP_CREATE_ENABLE_EXECUTE are
  executable (notext.dll's HeapCreate override: an executable,
  non-growable 64 MiB heap, for wine-mono's delegate thunks and the like).
  NX stays everywhere else. No DEP-off fallback: a fault on a heap page is
  never answered by making it executable.

## Morning-list round (2026-12-22, via poke: "1..9 are all fine choices; if I want it different I'll tell when testing")
- Fonts: OpenDyslexic stays the default UI and system face; the host's
  sizes and DPI are followed (0117).
- DPI: NOT's own metrics (captions, menus, borders) scale with the host's
  DPI too, not only LOGPIXELS ("or they'll look too small on a sharp
  screen"); at 96 dpi nothing changes.
- ANSI code page: en-US/1252 for now.
- Locale and time zone read once at startup, not live: fine.
- SetSysColors is session-wide until the host's next change: fine.
- notext.dll and impfix stay, next to not/reactos/*.patch.
- Host GPU (0120): the virgl design through not-gpu approved, with
  tools/mesa-notgpu.patch and an LLVM-free Mesa in the image for VM tests.
  A real-GPU run on plexus needs a homeai GPU lease first. Venus/DXVK
  later, as its own ticket.
- Printing (0137): jobs stay PDF; "File Printer" (C:\print.prn) stays in
  the default registry.
- 0149: start option A as its own project: all of system32 built with
  clang-cl from one ReactOS commit, next to the two pinned trees. The
  pinned trees stay the default until the full suite and the app checks
  pass on the new build.
