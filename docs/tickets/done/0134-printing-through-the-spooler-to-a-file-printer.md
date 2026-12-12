---
id: 0134
type: feature
area: proc
prio: 50
parent: 0131
blocked-by:
owner:
created: 2026-12-12
summary: a RAW job through ReactOS's spooler (winspool, RPC, spoolsv, localspl, winprint, localmon) to a file printer, NOT's "File Printer" on port C:\print.prn; three localspl bugs fixed (0031)
---

# 0134 Printing through the spooler to a file printer

Printing is the third kind of the second app round (0131). It goes the way Windows prints: the program's
job reaches the spooler service over RPC, is spooled to a file, and a print processor sends it to a port. A
file printer, whose port is a file, needs no printer hardware and its output can be checked.

What can print: a program that writes its own printer language (RAW: PCL, PostScript, a label printer's
commands), as many do. A program's Print menu (GDI: CreateDC on a printer, StartDoc, drawing, EndPage) needs
a printer driver, and ReactOS has none: that is 0137.

Done when: tools/ntprint-check.sh passes. user/ntprint.c waits for the Spooler, sends a 64 KB RAW job to
"File Printer", waits for the queue to empty, and the file C:\print.prn holds the job's bytes exactly.

## Log

- 2026-12-12: opened.
- 2026-12-12: NOT's registry (machine.reg) gains a printer, "File Printer": winprint, RAW, port C:\print.prn (a
  Local Port named by a path; it is listed in ...\CurrentVersion\Ports, which localmon reads at the spooler's start).
  not-start (and not-bundle.sh) makes system32\spool\PRINTERS, the spool files' folder that ReactOS's setup makes.
  Without it StartDocPrinter fails with 3 (CreateFileW of 00001.SPL).
- 2026-12-12: localspl (patch not/reactos/0031, all trees; ros-build builds localspl now), three bugs:
  (1) LocalStartDocPrinter checked the datatype through pPrinterHandle->pJob, which it had just checked
  was NULL: any StartDocPrinter with both a datatype and an output file faulted in spoolsv (the client got
  998). It now uses the printer's print processor. It also keeps the output file the job names, and the
  printing thread passes it to the print processor (it passed NULL). ReactOS's non-spooled path, the one
  winspool takes when an output file is named, still writes nothing (LocalWritePrinter's body is #if 0).
  So a job to FILE: does not print; a port named by a path does.
  (2) Once a job was printed, localmon's EndDocPort freed it through SetJob(JOB_CONTROL_SENT_TO_PRINTER).
  winprint's ClosePrinter of its "File Printer, Job 1" handle then freed it again, and spoolsv died
  (c0000005 in ntdll's heap, then 1722 for every client). A job handle no longer frees its job; only a
  handle that started one does.
  (3) The handle that added the job (AddJob) kept it after ScheduleJob, so its ClosePrinter would free it a
  second time too. ScheduleJob now detaches the job from that handle.
- 2026-12-12: ntprint-check PASSES: job 1, the queue empty, C:\print.prn 65536 bytes, its first line and last
  26 bytes right, and spoolsv still answering.
- 2026-12-12: done. With localspl built by ros-build (and all of 0133's DLLs): the suite PASSES, ntprint-check PASSES. ntcon-stress 0 of 30 on a kernel at 522cdd3 (0127 closed). GDI printing: 0137.
