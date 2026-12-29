/* A folder listed as Qt 6 lists one (KeePassXC's plugin folder): FindFirstFileExW with FindExInfoBasic and
   FIND_FIRST_EX_LARGE_FETCH, then FindNextFileW to ERROR_NO_MORE_FILES; and FindExInfoStandard, as older programs
   do; and with FindExSearchLimitToDirectories, a hint Windows' file systems ignore (Qt 6 passes it for its plugin
   folders' files: ReactOS patch 0084, ticket 0234). The folder made here holds one file, a.dll: each listing must give ".", ".." and a.dll (a file), each name
   once, and end with ERROR_NO_MORE_FILES.
     x86_64-w64-mingw32-gcc -O2 -nostdlib -e start -o ntfind.exe ntfind.c -lkernel32 */
#include <windows.h>

static HANDLE out;

static void say(const char *s)
{
    DWORD n = 0, l = 0;
    while (s[l])
        l++;
    WriteFile(out, s, l, &n, 0);
}

static void sayw(const WCHAR *w)
{
    char b[600];
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, b, sizeof b, 0, 0);
    if (n <= 0)
        b[0] = 0;
    say(b);
}

static int eqw(const WCHAR *a, const WCHAR *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

/* one listing: 1 if right */
static int list(const char *what, FINDEX_INFO_LEVELS lvl, FINDEX_SEARCH_OPS op, DWORD flags)
{
    WIN32_FIND_DATAW fd;
    int dot = 0, dotdot = 0, file = 0, other = 0, n = 0;
    HANDLE h = FindFirstFileExW(L"C:\\ntfind\\*", lvl, &fd, op, 0, flags);
    if (h == INVALID_HANDLE_VALUE) {
        say("ntfind: ");
        say(what);
        say(": FindFirstFileExW failed\n");
        return 0;
    }
    do {
        n++;
        say("ntfind: ");
        say(what);
        say(" entry \"");
        sayw(fd.cFileName);
        say(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? "\" directory\n" : "\" file\n");
        if (eqw(fd.cFileName, L"."))
            dot++;
        else if (eqw(fd.cFileName, L".."))
            dotdot++;
        else if (eqw(fd.cFileName, L"a.dll") && !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            file++;
        else
            other++;
    } while (n < 50 && FindNextFileW(h, &fd));
    DWORD e = GetLastError();
    FindClose(h);
    int ok = dot == 1 && dotdot == 1 && file == 1 && !other && e == ERROR_NO_MORE_FILES;
    say("ntfind: ");
    say(what);
    say(ok ? ": right\n" : ": WRONG\n");
    return ok;
}

/* a file renamed by its handle, as Qt 6's QSaveFile does (SetFileInformationByHandle, FileRenameInfo with a DOS path:
   ReactOS's a stub, notext.dll's override, 0234): to C:\..., then to \\?\C:\... (Qt's long-path form: NT took it
   for a path not there, and KeePassXC's settings never saved); and GetProcessGroupAffinity's one group */
static int rename1(const WCHAR *from, const WCHAR *to, const WCHAR *check, DWORD *e)
{
    HANDLE f = CreateFileW(from, GENERIC_WRITE | DELETE, 0, 0, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
    union { FILE_RENAME_INFO r; char b[sizeof(FILE_RENAME_INFO) + 128 * sizeof(WCHAR)]; } u;
    memset(&u, 0, sizeof u);
    u.r.ReplaceIfExists = TRUE;
    u.r.FileNameLength = (DWORD)(lstrlenW(to) * sizeof(WCHAR));
    for (int i = 0; to[i]; i++)        /* (no C runtime here: no memcpy) */
        u.r.FileName[i] = to[i];
    BOOL r = f != INVALID_HANDLE_VALUE && SetFileInformationByHandle(f, FileRenameInfo, &u, sizeof u);
    *e = r ? 0 : GetLastError();
    if (f != INVALID_HANDLE_VALUE)
        CloseHandle(f);
    return r && GetFileAttributesW(check) != INVALID_FILE_ATTRIBUTES && GetFileAttributesW(from) == INVALID_FILE_ATTRIBUTES;
}

static int renamed(void)
{
    DeleteFileW(L"C:\\ntfind\\r2.tmp");
    DeleteFileW(L"C:\\ntfind\\r3.tmp");
    DWORD e1, e2;
    int ok = rename1(L"C:\\ntfind\\r1.tmp", L"C:\\ntfind\\r2.tmp", L"C:\\ntfind\\r2.tmp", &e1);
    int lok = rename1(L"C:\\ntfind\\r2.tmp", L"\\\\?\\C:\\ntfind\\r3.tmp", L"C:\\ntfind\\r3.tmp", &e2);
    HANDLE d = CreateFileW(L"C:\\ntfind\\d1.tmp", GENERIC_WRITE | DELETE, 0, 0, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, 0);   /* (Qt 6's QLockFile lets go so) */
    int made = d != INVALID_HANDLE_VALUE && GetFileAttributesW(L"C:\\ntfind\\d1.tmp") != INVALID_FILE_ATTRIBUTES;
    if (d != INVALID_HANDLE_VALUE)
        CloseHandle(d);
    int dok = made && GetFileAttributesW(L"C:\\ntfind\\d1.tmp") == INVALID_FILE_ATTRIBUTES;
    USHORT cnt = 4, g[4] = { 9, 9, 9, 9 };
    int gok = GetProcessGroupAffinity(GetCurrentProcess(), &cnt, g) && cnt == 1 && g[0] == 0;
    char b[160];
    wsprintfA(b, "ntfind: rename by handle: %s (error %lu), long path: %s (error %lu); delete on close: %s; groups: %s\n",
              ok ? "right" : "wrong", e1, lok ? "right" : "wrong", e2, dok ? "right" : "wrong", gok ? "right" : "wrong");
    say(b);
    return ok && lok && dok && gok;
}

void start(void)
{
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    CreateDirectoryW(L"C:\\ntfind", 0);
    HANDLE f = CreateFileW(L"C:\\ntfind\\a.dll", GENERIC_WRITE, 0, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
    if (f == INVALID_HANDLE_VALUE) {
        say("ntfind: no file made\n");
        ExitProcess(1);
    }
    DWORD n = 0;
    WriteFile(f, "MZ", 2, &n, 0);
    CloseHandle(f);
    int ok = list("basic", FindExInfoBasic, FindExSearchNameMatch, FIND_FIRST_EX_LARGE_FETCH);
    ok &= list("standard", FindExInfoStandard, FindExSearchNameMatch, 0);
    ok &= list("dirs hint", FindExInfoBasic, FindExSearchLimitToDirectories, FIND_FIRST_EX_LARGE_FETCH);   /* (a hint
                                           Windows' file systems ignore: the file too; Qt 6 passes it for files) */
    ok &= renamed();
    ExitProcess(ok ? 0 : 2);
}
