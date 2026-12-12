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
