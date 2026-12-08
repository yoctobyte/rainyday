/* ntdlg: NOT's host device (ticket 0084, M4), as Rainyday's comdlg32 uses it
   for the host desktop's file chooser: \\.\NotHost, IOCTL_NOT_FILE_DIALOG
   (not/nt_host.c has the layout). rulswtest answers each question with
   not-ppm's "choose" lines once this prints "ntdlg: asking N". */
#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <string.h>

#define IOCTL_NOT_FILE_DIALOG CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
typedef struct { DWORD Size, Save, Flags, FilterIndex; ULONGLONG Owner; DWORD Bytes, Reserved; } FD_IN;
typedef struct { DWORD Result, FilterIndex, Bytes, Reserved; } FD_OUT;

static HANDLE dev;

/* one question: strings (title, directory, name, filter pairs) as one block ending in an empty one */
static void ask(int n, DWORD save, DWORD flags, DWORD index, const WCHAR *strings, DWORD chars)
{
    static BYTE in[4096], out[8192];
    FD_IN *i = (FD_IN *)in;
    FD_OUT *o = (FD_OUT *)out;
    DWORD got = 0;
    memset(in, 0, sizeof in);
    i->Size = sizeof *i;
    i->Save = save;
    i->Flags = flags;
    i->FilterIndex = index;
    i->Bytes = chars * sizeof(WCHAR);
    memcpy(i + 1, strings, i->Bytes);
    printf("ntdlg: asking %d\n", n);
    fflush(stdout);
    if (!DeviceIoControl(dev, IOCTL_NOT_FILE_DIALOG, in, sizeof *i + i->Bytes, out, sizeof out, &got, NULL)) {
        printf("ntdlg: %d failed %lu\n", n, GetLastError());
        return;
    }
    printf("ntdlg: %d result %lu bytes %lu", n, o->Result, o->Bytes);
    for (WCHAR *p = (WCHAR *)(o + 1); o->Result == 0 && *p; p += wcslen(p) + 1)
        printf(" %ls", p);
    printf("\n");
    fflush(stdout);
}

int main(void)
{
    static const WCHAR q1[] = L"Pick\0C:\\ReactOS\0\0Text (*.txt)\0*.txt\0All\0*.*\0";
    static const WCHAR q2[] = L"\0C:\\ReactOS\\system32\0notes.txt\0";
    DWORD got;
    BYTE junk[64];
    dev = CreateFileW(L"\\\\.\\NotHost", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (dev == INVALID_HANDLE_VALUE) {
        printf("ntdlg: no device %lu\n", GetLastError());
        return 1;
    }
    printf("ntdlg: device open\n");
    if (!DeviceIoControl(dev, 0x222008, junk, sizeof junk, junk, sizeof junk, &got, NULL))
        printf("ntdlg: other code refused %lu\n", GetLastError());
    ask(1, 0, 0x1000 /* OFN_FILEMUSTEXIST */, 2, q1, sizeof q1 / sizeof(WCHAR));    /* (a Linux path: Z:) */
    ask(2, 1, 0x2 /* OFN_OVERWRITEPROMPT */, 0, q2, sizeof q2 / sizeof(WCHAR));    /* (cancelled) */
    ask(3, 0, 0x200 /* OFN_ALLOWMULTISELECT */, 1, q1, sizeof q1 / sizeof(WCHAR)); /* (two; one of NOT's root: C:) */
    ask(4, 0, 0, 1, q1, sizeof q1 / sizeof(WCHAR));                                 /* (no chooser on the host) */
    CloseHandle(dev);
    printf("ntdlg: done\n");
    return 0;
}
