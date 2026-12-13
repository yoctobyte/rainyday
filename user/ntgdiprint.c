/* ntgdiprint [PRINTER]: a program's printing through GDI (0137), as a Print menu does it: CreateDC on the printer
   ("File Printer"), StartDoc, two pages drawn in inches from the DC's own LOGPIXELS, EndDoc. NOT draws the pages and makes them a
   PDF; gdi32 sends it to the spooler's job, which writes it to the printer's port (File Printer's: C:\print.prn;
   a host printer's: not-print's FIFO, to CUPS).
     page 1: a black square from 1 to 2 inches (x and y), text below it at 3 inches
     page 2: a red square from 2 to 3 inches
   Waits for the queue to empty. Prints "ntgdiprint: ok" or what failed. */
#include <windows.h>
#include <winspool.h>
#include <stdio.h>

static int wait_spooler(void)
{
    SC_HANDLE scm = 0, svc = 0;
    SERVICE_STATUS st = { 0 };
    for (int i = 0; i < 120; i++) {
        if (!scm)
            scm = OpenSCManagerW(0, 0, SC_MANAGER_CONNECT);
        if (scm && !svc)
            svc = OpenServiceW(scm, L"Spooler", SERVICE_QUERY_STATUS);
        if (svc && QueryServiceStatus(svc, &st) && st.dwCurrentState == SERVICE_RUNNING)
            return 1;
        Sleep(1000);
    }
    return 0;
}

int wmain(int argc, wchar_t **argv)
{
    wchar_t def[256];
    DWORD n = 256;
    int bad = 0;
    if (!wait_spooler()) {
        printf("ntgdiprint: Spooler not running\n");
        return 1;
    }
    if (!GetDefaultPrinterW(def, &n))
        swprintf(def, 256, L"(none: %lu)", GetLastError());
    printf("ntgdiprint: default printer %ls\n", def);
    const wchar_t *name = argc > 1 ? argv[1] : def;   /* (the default printer: File Printer, or the host's) */
    HDC dc = CreateDCW(L"WINSPOOL", name, 0, 0);
    if (!dc) {
        printf("ntgdiprint: CreateDC failed: %lu\n", GetLastError());
        return 1;
    }
    int dpi = GetDeviceCaps(dc, LOGPIXELSX), w = GetDeviceCaps(dc, HORZRES), h = GetDeviceCaps(dc, VERTRES);
    printf("ntgdiprint: technology %d, %d dpi, %d x %d, physical %d x %d\n", GetDeviceCaps(dc, TECHNOLOGY), dpi, w, h,
           GetDeviceCaps(dc, PHYSICALWIDTH), GetDeviceCaps(dc, PHYSICALHEIGHT));
    DOCINFOW di = { sizeof di, L"ntgdiprint test", 0, 0, 0 };
    int job = StartDocW(dc, &di);
    printf("ntgdiprint: StartDoc %d\n", job);
    if (job <= 0) {
        printf("ntgdiprint: StartDoc failed: %lu\n", GetLastError());
        DeleteDC(dc);
        return 1;
    }
    if (StartPage(dc) <= 0)
        printf("ntgdiprint: StartPage 1 failed: %lu\n", GetLastError()), bad++;
    RECT r = { dpi, dpi, 2 * dpi, 2 * dpi };
    FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
    HFONT f = CreateFontW(-MulDiv(24, dpi, 72), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, L"Arial");
    HGDIOBJ old = SelectObject(dc, f);
    if (!TextOutW(dc, dpi, 3 * dpi, L"rainyday gdi print ok", 21))
        printf("ntgdiprint: TextOut failed: %lu\n", GetLastError()), bad++;
    SelectObject(dc, old);
    DeleteObject(f);
    if (EndPage(dc) <= 0)
        printf("ntgdiprint: EndPage 1 failed: %lu\n", GetLastError()), bad++;
    if (StartPage(dc) <= 0)
        printf("ntgdiprint: StartPage 2 failed: %lu\n", GetLastError()), bad++;
    HBRUSH red = CreateSolidBrush(RGB(255, 0, 0));
    RECT r2 = { 2 * dpi, 2 * dpi, 3 * dpi, 3 * dpi };
    FillRect(dc, &r2, red);
    DeleteObject(red);
    if (EndPage(dc) <= 0)
        printf("ntgdiprint: EndPage 2 failed: %lu\n", GetLastError()), bad++;
    if (EndDoc(dc) <= 0)
        printf("ntgdiprint: EndDoc failed: %lu\n", GetLastError()), bad++;
    DeleteDC(dc);

    HANDLE pr = 0;
    DWORD need = 0, jobs = 1;
    BYTE buf[4096];
    if (OpenPrinterW((wchar_t *)name, &pr, 0)) {
        for (int i = 0; i < 60 && jobs; i++) {
            if (!EnumJobsW(pr, 0, 16, 1, buf, sizeof buf, &need, &jobs))
                break;
            if (jobs)
                Sleep(500);
        }
        ClosePrinter(pr);
    }
    printf("ntgdiprint: jobs left %lu\n", jobs);
    bad += jobs != 0;
    printf(bad ? "ntgdiprint: %d failed\n" : "ntgdiprint: ok\n", bad);
    return bad != 0;
}
