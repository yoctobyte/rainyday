/* nthttps: HTTPS through wininet and winhttp (ticket 0102): schannel's TLS (ReactOS's: mbedTLS), the server's
   certificate checked against the roots NOT gives crypt32 (the host's). Against rulswtest's https-srv: on GOOD
   a certificate from the test CA (trusted: NOT_CA_FILE), on ROGUE one from a CA nobody trusts (refused).
     nthttps HOST GOOD ROGUE   (HOST: localhost needs the DNS Client service; 127.0.0.1 does not) */
#include <windows.h>
#include <winhttp.h>
/* (wininet.h and winhttp.h cannot both be included: wininet's four calls here, as wininet.h has them) */
#define INTERNET_OPEN_TYPE_DIRECT 1
#define INTERNET_FLAG_RELOAD 0x80000000
#define INTERNET_FLAG_NO_CACHE_WRITE 0x04000000
HINTERNET WINAPI InternetOpenW(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
HINTERNET WINAPI InternetOpenUrlW(HINTERNET, LPCWSTR, LPCWSTR, DWORD, DWORD, DWORD_PTR);
BOOL WINAPI InternetReadFile(HINTERNET, LPVOID, DWORD, LPDWORD);
BOOL WINAPI InternetCloseHandle(HINTERNET);
#include <stdio.h>
#include <stdlib.h>

static const char *host;

static void wininet_get(int port, const char *what)
{
    WCHAR url[64];
    char buf[256] = "";
    DWORD n = 0, got = 0;
    swprintf(url, 64, L"https://%hs:%d/", host, port);
    HINTERNET i = InternetOpenW(L"nthttps", INTERNET_OPEN_TYPE_DIRECT, 0, 0, 0);
    HINTERNET u = i ? InternetOpenUrlW(i, url, 0, 0, INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE, 0) : 0;
    DWORD err = u ? 0 : GetLastError();
    while (u && InternetReadFile(u, buf + got, sizeof buf - 1 - got, &n) && n)
        got += n;
    buf[got] = 0;
    if (got && buf[got - 1] == '\n')
        buf[got - 1] = 0;
    printf("nthttps: wininet %s: %s%s (%lu)\n", what, u ? "got " : "failed", buf, err);
    if (u)
        InternetCloseHandle(u);
    if (i)
        InternetCloseHandle(i);
}

static void winhttp_get(int port, const char *what)
{
    char buf[256] = "";
    DWORD n = 0, got = 0, status = 0, sl = sizeof status, err = 0;
    HINTERNET s = WinHttpOpen(L"nthttps", WINHTTP_ACCESS_TYPE_NO_PROXY, 0, 0, 0);
    WCHAR h[64];
    swprintf(h, 64, L"%hs", host);
    HINTERNET c = s ? WinHttpConnect(s, h, (INTERNET_PORT)port, 0) : 0;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", L"/", 0, 0, 0, WINHTTP_FLAG_SECURE) : 0;
    BOOL ok = r && WinHttpSendRequest(r, 0, 0, 0, 0, 0, 0) && WinHttpReceiveResponse(r, 0);
    if (!ok)
        err = GetLastError();
    if (ok)
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, 0, &status, &sl, 0);
    while (ok && WinHttpReadData(r, buf + got, sizeof buf - 1 - got, &n) && n)
        got += n;
    buf[got] = 0;
    if (got && buf[got - 1] == '\n')
        buf[got - 1] = 0;
    if (ok)
        printf("nthttps: winhttp %s: got %s, status %lu (0)\n", what, buf, status);
    else
        printf("nthttps: winhttp %s: failed (%lu)\n", what, err);
    if (r)
        WinHttpCloseHandle(r);
    if (c)
        WinHttpCloseHandle(c);
    if (s)
        WinHttpCloseHandle(s);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    if (argc < 4) {
        printf("usage: nthttps HOST GOOD ROGUE\n");
        return 2;
    }
    host = argv[1];
    int good = atoi(argv[2]), rogue = atoi(argv[3]);
    wininet_get(good, "trusted");
    wininet_get(rogue, "untrusted");
    winhttp_get(good, "trusted");
    winhttp_get(rogue, "untrusted");
    printf("nthttps: done\n");
    return 0;
}
