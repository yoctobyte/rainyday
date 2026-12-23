/* ntdirwatch: a directory's changes through NtNotifyChangeDirectoryFile (NOT: nt_dirwatch.c, inotify).
   (1) FindFirstChangeNotification: a file made in it signals the handle; (2) ReadDirectoryChangesW on a
   synchronous handle: a file made by another thread comes back as FILE_ACTION_ADDED with its name; (3) overlapped
   with an event: a rename comes back as RENAMED_OLD_NAME then RENAMED_NEW_NAME; (4) CancelIo ends a waiting one
   with ERROR_OPERATION_ABORTED; (5) the subtree: a file made in a directory under it comes back as "sub\\d.txt".
   (6) a completion port the handle is bound to gets the packet (its key, the OVERLAPPED, the bytes).
   Prints "ntdirwatch: ok" when all six are right. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static char dir[200];

static void touch(const char *name)
{
    char p[MAX_PATH];
    snprintf(p, sizeof p, "%s\\%s", dir, name);
    HANDLE f = CreateFileA(p, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD n;
        WriteFile(f, "x", 1, &n, 0);
        CloseHandle(f);
    }
}

static DWORD WINAPI later(void *name)
{
    Sleep(300);
    touch(name);
    return 0;
}

/* the records' actions and names, as "1:b.txt 3:b.txt" */
static void show(const BYTE *b, DWORD n, char *out, size_t max)
{
    size_t o = 0;
    out[0] = 0;
    for (DWORD off = 0; n && off < n;) {
        const FILE_NOTIFY_INFORMATION *r = (const FILE_NOTIFY_INFORMATION *)(b + off);
        char nm[MAX_PATH];
        int k = WideCharToMultiByte(CP_UTF8, 0, r->FileName, (int)(r->FileNameLength / 2), nm, sizeof nm - 1, 0, 0);
        nm[k > 0 ? k : 0] = 0;
        o += (size_t)snprintf(out + o, o < max ? max - o : 0, "%s%lu:%s", o ? " " : "", r->Action, nm);
        if (!r->NextEntryOffset || o >= max)
            break;
        off += r->NextEntryOffset;
    }
}

int main(void)
{
    char tmp[160];
    GetTempPathA(sizeof tmp, tmp);
    snprintf(dir, sizeof dir, "%sntdirwatch-%lu", tmp, GetCurrentProcessId());
    CreateDirectoryA(dir, 0);
    int ok = 1;

    /* (1) */
    HANDLE n = FindFirstChangeNotificationA(dir, FALSE, FILE_NOTIFY_CHANGE_FILE_NAME);
    DWORD r = WAIT_FAILED;
    if (n != INVALID_HANDLE_VALUE) {
        DWORD early = WaitForSingleObject(n, 100);
        touch("a.txt");
        r = WaitForSingleObject(n, 3000);
        printf("ntdirwatch: change notification: before %lu, after %lu\n", early, r);
        ok &= early == WAIT_TIMEOUT && r == WAIT_OBJECT_0;
        FindCloseChangeNotification(n);
    } else {
        printf("ntdirwatch: FindFirstChangeNotification: %lu\n", GetLastError());
        ok = 0;
    }

    /* (2) */
    BYTE buf[4096];
    char s[512];
    DWORD got = 0;
    HANDLE d = CreateFileA(dir, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, 0);
    HANDLE t = CreateThread(0, 0, later, "b.txt", 0, 0);
    BOOL rc = ReadDirectoryChangesW(d, buf, sizeof buf, FALSE, FILE_NOTIFY_CHANGE_FILE_NAME, &got, 0, 0);
    show(buf, rc ? got : 0, s, sizeof s);
    printf("ntdirwatch: synchronous: %d, %lu bytes: %s\n", rc, got, s);
    ok &= rc && !strncmp(s, "1:b.txt", 7);
    WaitForSingleObject(t, 5000);
    CloseHandle(t);
    CloseHandle(d);

    /* (3) */
    d = CreateFileA(dir, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0,
                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, 0);
    OVERLAPPED ov = { 0 };
    ov.hEvent = CreateEventA(0, TRUE, FALSE, 0);
    rc = ReadDirectoryChangesW(d, buf, sizeof buf, FALSE, FILE_NOTIFY_CHANGE_FILE_NAME, 0, &ov, 0);
    char from[MAX_PATH], to[MAX_PATH];
    snprintf(from, sizeof from, "%s\\b.txt", dir);
    snprintf(to, sizeof to, "%s\\c.txt", dir);
    Sleep(100);
    MoveFileA(from, to);
    r = WaitForSingleObject(ov.hEvent, 3000);
    got = 0;
    BOOL res = r == WAIT_OBJECT_0 && GetOverlappedResult(d, &ov, &got, FALSE);
    show(buf, res ? got : 0, s, sizeof s);
    printf("ntdirwatch: overlapped: %d, wait %lu, %lu bytes: %s\n", rc, r, got, s);
    ok &= rc && res && !strcmp(s, "4:b.txt 5:c.txt");

    /* (4) */
    ResetEvent(ov.hEvent);
    rc = ReadDirectoryChangesW(d, buf, sizeof buf, FALSE, FILE_NOTIFY_CHANGE_FILE_NAME, 0, &ov, 0);
    CancelIo(d);
    r = WaitForSingleObject(ov.hEvent, 3000);
    res = GetOverlappedResult(d, &ov, &got, FALSE);
    DWORD err = GetLastError();
    printf("ntdirwatch: cancelled: %d, wait %lu, result %d, error %lu\n", rc, r, res, err);
    ok &= rc && r == WAIT_OBJECT_0 && !res && err == ERROR_OPERATION_ABORTED;
    CloseHandle(d);

    /* (5) */
    char sub[220];
    snprintf(sub, sizeof sub, "%s\\sub", dir);
    CreateDirectoryA(sub, 0);
    d = CreateFileA(dir, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0,
                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, 0);
    ResetEvent(ov.hEvent);
    rc = ReadDirectoryChangesW(d, buf, sizeof buf, TRUE, FILE_NOTIFY_CHANGE_FILE_NAME, 0, &ov, 0);
    Sleep(100);
    touch("sub\\d.txt");
    r = WaitForSingleObject(ov.hEvent, 3000);
    got = 0;
    res = r == WAIT_OBJECT_0 && GetOverlappedResult(d, &ov, &got, FALSE);
    show(buf, res ? got : 0, s, sizeof s);
    printf("ntdirwatch: subtree: %d, wait %lu, %lu bytes: %s\n", rc, r, got, s);
    ok &= rc && res && !strncmp(s, "1:sub\\d.txt", 11);
    CloseHandle(ov.hEvent);
    CloseHandle(d);
    snprintf(from, sizeof from, "%s\\d.txt", sub);
    DeleteFileA(from);
    RemoveDirectoryA(sub);

    /* (6) */
    d = CreateFileA(dir, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0,
                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, 0);
    HANDLE port = CreateIoCompletionPort(d, 0, 77, 0);
    OVERLAPPED ov2 = { 0 };
    rc = port && ReadDirectoryChangesW(d, buf, sizeof buf, FALSE, FILE_NOTIFY_CHANGE_FILE_NAME, 0, &ov2, 0);
    Sleep(100);
    touch("e.txt");
    DWORD n2 = 0;
    ULONG_PTR key = 0;
    OVERLAPPED *pov = 0;
    res = rc && GetQueuedCompletionStatus(port, &n2, &key, &pov, 3000);
    show(buf, res ? n2 : 0, s, sizeof s);
    printf("ntdirwatch: port: %d, %d, key %lu, overlapped %s, %lu bytes: %s\n", rc, res, (unsigned long)key,
           pov == &ov2 ? "its" : "other", n2, s);
    ok &= res && key == 77 && pov == &ov2 && !strncmp(s, "1:e.txt", 7);
    CloseHandle(d);
    if (port)
        CloseHandle(port);
    snprintf(from, sizeof from, "%s\\e.txt", dir);
    DeleteFileA(from);

    DeleteFileA(to);
    snprintf(from, sizeof from, "%s\\a.txt", dir);
    DeleteFileA(from);
    RemoveDirectoryA(dir);
    printf("ntdirwatch: %s\n", ok ? "ok" : "differs");
    return ok ? 0 : 1;
}
