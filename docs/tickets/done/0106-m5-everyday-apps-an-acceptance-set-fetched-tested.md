---
id: 0106
type: feature
area: proc
prio: 50
parent:
blocked-by:
owner:
created: 2026-12-10
summary: An acceptance set of everyday apps (7-Zip, Notepad++, IrfanView, SumatraPDF, a VS 2015+ app; PuTTY works), fetched on the fly and never shipped, each with a scripted rulswtest APP run and a picture check; the measure for M5
---

# 0106 M5: everyday apps: an acceptance set, fetched, tested

Part of 0083's M5 (Wine's higher DLLs, everyday apps). From the M5 survey of
2026-12-10 (13 ReactOS programs in rulswtest's APP mode; see 0083's log).

M5's measure: a set of everyday programs, fetched on the fly (never shipped; licences recorded), each run by a script in rulswtest's APP mode with input and a picture check, so regressions show.

Done when: the set (7-Zip, Notepad++, IrfanView, SumatraPDF, a VS 2015+ program, PuTTY) is chosen, fetched by a tool, and runs in rulswtest; failures become tickets.

## Log

- 2026-12-10: opened.
- 2026-12-11: From 0100: Wine's msvcp140 is in place (tools/not-winrt.sh) but no real C++ program built with the shared runtime (/MD) has run on it yet: pick one for the acceptance set.
- 2026-12-11: **done: the set chosen, fetched by a tool, run in rulswtest; the failures are tickets.**
  - **The set: tools/apps.list.** Each entry: x64 build, URL, pinned SHA-256, licence.
    - PuTTY 0.83, MIT.
    - 7-Zip 25.01, LGPL.
    - Notepad++ 8.7.5 portable, GPL-3.
    - SumatraPDF 3.5.2, GPL-3.
    - JPEGView 1.3.46, GPL-2. It replaces IrfanView, whose site refuses scripted downloads (and which is
      free for non-commercial use only). Its JPEG XL, HEIF and RAW codec DLLs are VS 2015+ /MD C++
      (msvcp140, vcruntime140): the /MD program 0100 asked for.
    - PuTTY's sha256sums, Notepad++'s checksums and JPEGView's SHA256SUMS all agree with the pins.
  - **Fetching: tools/apps-fetch.sh.** Each program is fetched once, checked against its hash and unpacked
    by 7z into CACHE/x/NAME. Nothing is shipped.
  - **Running: tools/apps-check.sh KERNEL BUSYBOX [NAME...].** One VM per program, in APP mode (1 GiB,
    APPWINRT, APPREG). It stages the program's own imports and opens a file from user/apps/ (hello.txt,
    hello.pdf, redblue.jxl, all made here). It checks for no unhandled exception, a GUI program still
    running at the end, its window by title, and per program:
    - 7-Zip: the archive it made, listed.
    - JPEGView: the image's red and blue in its window.
  - **tools/pe-missing.py** lists what a program imports that NOT's DLLs do not export. Run over the set
    before any VM, it found:
    - comctl32: LoadIconMetric, LoadIconWithScaleDown and TaskDialog(Indirect), at Windows' ordinals
      380, 381, 344 and 345. Built by ReactOS but not exported (0010).
    - kernel32: GetDateFormatEx and GetTimeFormatEx (0011).
    - shell32: SHCreateItemFromParsingName (0012).
    - uxtheme: Vista's buffered paint and animation calls, DrawThemeTextEx and others (0013).
    - dwmapi, which ReactOS builds only for Vista (0014).
    - All built by ReactOS's own tree, since its export version is XP's: tools/ros-build.sh builds them,
      and ROS_PATCHED DLLs the ISO lacks are staged too.
  - **user32 (0015):** LoadImage/LoadIcon from a module's resources now decode PNG icon images, as the
    file path and CreateIconFromResourceEx already did. Notepad++ has 2020 of them; user/ntico.c checks
    590 loads, all good.
  - **The patched shell32** binds the patched kernel32's condition variables (through a static C++
    library), so rulswtest takes it only with that kernel32 (APPWINRT). Otherwise devmgmt failed to
    start, now and then.
  - **NOT:** NtUserLockWindowUpdate and SPI_GETMOUSEVANISH.
  - **Results** (head kernel d3ca247):
    - PuTTY: PASS (its configuration dialog drawn right).
    - 7-Zip: PASS (7z a, then 7z l lists hello.txt).
    - Notepad++: its window appears, then it crashes (0112).
    - SumatraPDF: loads the PDF, shows no window (0113).
    - JPEGView: no window (0114).
  - The plain suite passes, and route.exe now shows the NIC's device name once the kernel links eth0 to
    its PCI function (d3ca247).
- 2026-12-11: open -> done. acceptance set in place; failures: 0112-0114
