---
id: 0137
type: feature
area: proc
prio: 40
parent: 0131
blocked-by:
owner:
created: 2026-12-12
summary: a program's Print menu (GDI: CreateDC on a printer, StartDoc, StartPage, drawing, EndPage) through NOT to a printer: ReactOS has no printer driver (no unidrv or pscript code) and its gdi32 printing is partly stubbed, so NOT's own win32k could draw the pages and send them to the spooler
---

# 0137 A program's Print menu: GDI printing needs a printer driver

0134 prints RAW jobs: the program writes the printer's language itself. Most programs print through GDI.
They make a DC for the printer and draw on it, and Windows's printer driver (unidrv, pscript, XPS) turns the
pages into the printer's language. ReactOS ships no printer driver: win32ss/printing/drivers/unidrv holds
only resources. Its gdi32 printing is partly stubbed too (the EMF spool calls are UNIMPLEMENTED, and
StartDocW calls NtGdiStartDoc only when StartDocPrinter failed).

A way that fits NOT, which has its own win32k (nt_gdi.c): a printer DC is a page bitmap in NOT. EndPage
turns it into a page of a format a host can print, and EndDoc sends the pages to the spooler as one RAW job,
to "File Printer" or any port. PDF is the obvious format (CUPS and every viewer take it); PWG raster or
PostScript are the alternatives. The owner chooses the format (morning list); PDF is the default.

Done when: a real program's printing (e.g. notepad++ or SumatraPDF, File > Print to "File Printer") makes a
file a viewer opens, with the document's text in it; checked in apps-check.

## Log

- 2026-12-12: opened, from 0134.
- 2026-12-12: poke: go. NOT draws the pages as PDF and hands them to the host's CUPS when there is one (lp/IPP), so
  the host's printers show as Windows printers; a PDF file is the fallback. The default format stays the owner's
  question, so either answer must be a small switch. Tests must never reach the owner's real printers: they use a
  stand-in lp, or no CUPS.
- 2026-12-12: What ReactOS's gdi32 (56ca095) does for a printer DC:
  - IntCreateDICW returns NULL for every DC that isn't the display ("WIP - GDI Print Commit coming in soon").
    The LDC it should make (LocalAlloc, pdcattr->pvLDC, iType LDC_LDC, hPrinter, pwszPort) is #if 0.
  - StartDocW, StartPage, EndPage (IntEndPage), EndDoc and AbortDoc refuse a direct DC handle (LO_DC_TYPE): a
    printer DC must be an LO_ALTDC_TYPE handle with an LDC.
  - StartDocW calls NtGdiStartDoc only when StartDocPrinter *failed* (PrnJobNo <= 0): inverted.
  - winspool's DocumentEvent is a stub that returns DOCUMENTEVENT_UNSUPPORTED (-1, the same as SP_ERROR), so
    StartDocW stops at its first DocumentEventEx. Windows carries on when the driver doesn't support an event.
  Plan:
  (1) gdi32 patch: printer DCs (OpenPrinter, NtGdiOpenDCW with hspool, an LDC), StartDocW's test the right way
      round, UNSUPPORTED taken as "no driver event".
  (2) NOT's win32k: a printer DC is an ALTDC whose page is a bitmap (A4/Letter at 300 dpi from the DEVMODE),
      with printer device caps (DT_RASPRINTER, PHYSICALWIDTH, LOGPIXELS). EndPage adds the page to a PDF;
      EndDoc finishes it.
  (3) gdi32's EndDoc writes the PDF to the job (WritePrinter), so the spooler takes it to any port (File
      Printer: a PDF file).
  (4) The host's CUPS: printers from lpstat at the start; a port that a helper (not-print) sends on with
      lp -d.
- 2026-12-13: (1)-(4) work.
  - gdi32 patch 0032 (all trees): printer DCs, StartDocW the right way round, UNSUPPORTED taken as success,
    IntEndPage's LDC_INIT_PAGE test the right way round, and EndDoc sending the PDF with WritePrinter.
    ros-build builds gdi32.
  - NOT: not/nt_print.c writes the PDF (one RGB image a page, RunLengthDecode).
    - nt_gdi.c: printer DCs (A4, Letter, Legal, A3 or A5 from the DEVMODE; NOT_PRINT_DPI, default 300).
    - Handlers: NtGdiStartDoc, StartPage, EndPage, EndDoc, AbortDoc and GetDeviceCapsAll.
  - The host's CUPS: nt_reg.c's host_printers makes a printer for each name `lpstat -e` gives.
    - Each printer's port is a FIFO in NOT_PRINT_DIR (default /run/not-print). not/not-print, run by not-start,
      sends what comes out of it on with `lp -d NAME`.
    - NOT_PRINT_CUPS=0 turns this off. The host-run tests set it, so they never reach the owner's printers.
  - rulswtest: APPBIN (stand-in commands in /bin), and not-print staged with APPSTART=1.
  - tools/ntgdiprint-check.sh, run with user/ntgdiprint.c:
    - Two pages: black bar and text, then a red square. EndDoc goes to File Printer.
    - The PDF is rendered with pdftoppm, and its colours and text band are checked: PASS (1112836 bytes, 2 A4
      pages).
    - CUPS=1 uses a stand-in lpstat and lp: `lp -d rainyday-test` gets the same PDF: PASS.
  - The suite, ntprint-check and apps-check (all 10) pass with the new gdi32. One suite run missed
    ntaudio's DirectSound cursor move (cursor moved 0); the rerun passed, so it is noted as timing, not fixed.
  - Left:
    - A real program's Print menu in apps-check (Done when).
    - The default printer from `lpstat -d` (HKCU Windows\Device).
    - Flate instead of RunLength.
    - NOT_PRINT_FORMAT, if the owner picks PWG or PostScript.
- 2026-12-13: A real program's printing works: SumatraPDF prints hello.pdf (`-print-to "File Printer" -silent`).
  - It first failed with "Printer with given name doesn't exist": its NewPrinter needs DocumentPropertiesW and
    DeviceCapabilitiesW (DC_PAPERS, DC_PAPERNAMES and DC_PAPERSIZE agreeing and non-zero).
  - In ReactOS's winspool both go through the driver's UI DLL (DrvDocumentPropertySheets, DrvDeviceCapabilities).
    localspl names printui.dll, which has neither.
    - DeviceCapabilities answered GDI_ERROR.
    - DocumentProperties' "ReactOS backup" gave the DEVMODE's size but never the DEVMODE.
  - Patch 0033 (winspool): without a UI driver, DocumentProperties gives the printer's Default DevMode. Fields it
    leaves unset get defaults: A4, portrait, 300 dpi, colour, one copy. With DM_IN_BUFFER, the caller's fields are
    merged in.
  - DeviceCapabilities answers from a table:
    - Papers: A4, Letter, Legal, A3, A5 (the sizes NOT's printer DCs know).
    - 300 dpi, colour, no bins, no duplex.
  - ros-build gains a drvs list: winspool.drv.
  - apps-check gains sumatrapdf-print. The PDF NOT made has 1 A4 page; Sumatra auto-rotates the landscape
    file, as Windows does. It is rendered and checked for the file's red box and its text: PASS.
  - ros-build applies 0033 in every tree. The suite, ntgdiprint-check, ntprint-check and apps-check (all 11,
    sumatrapdf-print with them) pass with it.
- 2026-12-13: The default printer.
  - ReactOS's default (HKCU ...\Windows, Device) was "Dummy Printer On LPT1", whose port goes nowhere. It is
    File Printer now: user.reg for new installs, and nt_reg.c's default_printer for existing hives.
  - With the host's CUPS, the default is CUPS's own (`lpstat -d`). It falls back to File Printer when that
    printer is gone.
  - ntgdiprint now prints to the default printer. It checks "File Printer", or with CUPS=1 "rainyday-test"
    (the stand-in lpstat's default).
  - Bug found on the way: NtGdiOpenDCW's display argument, a BOOL, arrives with junk in its register's upper
    half. NOT tested all 64 bits, so a printer DC came out a display DC whenever the junk was there; calling
    GetDefaultPrinterW first was enough. NOT now looks at the low 32 bits only.
- 2026-12-13: open -> done. Done when met: SumatraPDF's printing in apps-check (sumatrapdf-print). Follow-ups if wanted: Flate; NOT_PRINT_FORMAT when the owner picks the format (morning list).
