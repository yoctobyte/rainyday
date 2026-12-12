/* ntprint: printing through the spooler (0134). Waits for the Spooler service, then sends a RAW job to
   "File Printer" (NOT's registry: its port is the file C:\print.prn): winspool spools it (AddJob, the spool file,
   ScheduleJob, over RPC to spoolsv.exe), localspl's printing thread hands it to winprint, and localmon writes it
   to the port's file. Then waits for the job to leave the queue.
     ntprint [PRINTER]
   Prints "ntprint: ok" or what failed; the file's contents are the check's to look at. */
#include <windows.h>
#include <winspool.h>
#include <stdio.h>

int wmain(int argc, wchar_t **argv)
{
    const wchar_t *name = argc > 1 ? argv[1] : L"File Printer";
    SC_HANDLE scm = 0, svc = 0;
    SERVICE_STATUS st = { 0 };
    int up = 0;
    for (int i = 0; i < 120 && !up; i++) {          /* (the services start with NOT: up to 2 minutes) */
        if (!scm)
            scm = OpenSCManagerW(0, 0, SC_MANAGER_CONNECT);
        if (scm && !svc)
            svc = OpenServiceW(scm, L"Spooler", SERVICE_QUERY_STATUS);
        if (svc && QueryServiceStatus(svc, &st) && st.dwCurrentState == SERVICE_RUNNING)
            up = 1;
        else
            Sleep(1000);
    }
    printf("ntprint: Spooler %s\n", up ? "running" : "not running");
    if (!up)
        return 1;

    HANDLE pr = 0;
    PRINTER_DEFAULTSW def = { L"RAW", 0, PRINTER_ACCESS_USE };
    if (!OpenPrinterW((wchar_t *)name, &pr, &def)) {
        printf("ntprint: OpenPrinter failed: %lu\n", GetLastError());
        return 1;
    }
    DOC_INFO_1W di = { L"ntprint test page", 0, L"RAW" };   /* (no output file: the port's) */
    DWORD job = StartDocPrinterW(pr, 1, (BYTE *)&di);
    if (!job) {
        printf("ntprint: StartDocPrinter failed: %lu\n", GetLastError());
        return 1;
    }
    printf("ntprint: job %lu\n", job);
    static char page[65536];                        /* (a line, then 64 KB of a pattern the check can count) */
    int n = snprintf(page, sizeof page, "rainyday print ok\r\n");
    for (int i = n; i < (int)sizeof page; i++)
        page[i] = 'a' + (i - n) % 26;
    int bad = 0;
    DWORD w = 0;
    if (!StartPagePrinter(pr))
        printf("ntprint: StartPagePrinter failed: %lu\n", GetLastError()), bad++;
    for (DWORD off = 0; off < sizeof page && !bad; off += w)
        if (!WritePrinter(pr, page + off, sizeof page - off, &w) || !w)
            printf("ntprint: WritePrinter failed at %lu: %lu\n", off, GetLastError()), bad++;
    if (!EndPagePrinter(pr))
        printf("ntprint: EndPagePrinter failed: %lu\n", GetLastError()), bad++;
    if (!EndDocPrinter(pr))
        printf("ntprint: EndDocPrinter failed: %lu\n", GetLastError()), bad++;

    DWORD need = 0, jobs = 1;                       /* (the job is printed after EndDocPrinter: wait for it to go) */
    BYTE buf[4096];
    for (int i = 0; i < 60 && jobs; i++) {
        if (!EnumJobsW(pr, 0, 16, 1, buf, sizeof buf, &need, &jobs)) {
            printf("ntprint: EnumJobs failed: %lu\n", GetLastError());
            bad++;
            break;
        }
        if (jobs)
            Sleep(500);
    }
    printf("ntprint: jobs left %lu\n", jobs);
    bad += jobs != 0;
    ClosePrinter(pr);
    printf(bad ? "ntprint: %d failed\n" : "ntprint: ok\n", bad);
    return bad != 0;
}
