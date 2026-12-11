/* ntspool: the print spooler under NOT (0111), through winspool's RPC to spoolsv.exe (APPSTART=1): it waits for the
   service, then EnumPrintProcessors for "Windows x64" (winprint there) and EnumPrinters (local; none yet).
   Prints "ntspool: ok" or what failed. */
#include <windows.h>
#include <winspool.h>
#include <stdio.h>
#include <wchar.h>

int main(void)
{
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
    printf("ntspool: Spooler %s (state %lu)\n", up ? "running" : "not running", st.dwCurrentState);
    if (!up)
        return 1;

    BYTE buf[4096];
    DWORD need = 0, n = 0;
    int bad = 0;
    if (!EnumPrintProcessorsW(0, L"Windows x64", 1, buf, sizeof buf, &need, &n)) {
        printf("ntspool: EnumPrintProcessors failed: %lu\n", GetLastError());
        bad++;
    } else {
        PRINTPROCESSOR_INFO_1W *pp = (PRINTPROCESSOR_INFO_1W *)buf;
        int winprint = 0;
        for (DWORD i = 0; i < n; i++) {
            printf("ntspool: print processor %ls\n", pp[i].pName);
            winprint |= !_wcsicmp(pp[i].pName, L"winprint");
        }
        if (!winprint) {
            printf("ntspool: no winprint\n");
            bad++;
        }
    }
    need = n = 0;
    if (!EnumPrintersW(PRINTER_ENUM_LOCAL, 0, 2, buf, sizeof buf, &need, &n)) {
        printf("ntspool: EnumPrinters failed: %lu\n", GetLastError());
        bad++;
    } else
        printf("ntspool: %lu printers\n", n);
    printf(bad ? "ntspool: %d failed\n" : "ntspool: ok\n", bad);
    return bad != 0;
}
