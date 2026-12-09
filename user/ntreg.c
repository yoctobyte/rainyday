/* NOT's registry (ticket 0084), through ntdll's own calls (advapi32
   needs user32, which waits for M4): a key made under HKLM\SOFTWARE,
   values of each kind set and read back (a short buffer: the size and
   STATUS_BUFFER_OVERFLOW), the key found among SOFTWARE's subkeys, its
   values enumerated, ReactOS's code page table found (the hive NOT
   loaded), a value and the key deleted (the open handle then finds a
   deleted key), a volatile key, and a key kept (NtFlushKey: on disk at
   once, which the harness checks in the file).
     x86_64-w64-mingw32-gcc -O2 -nostdlib -e start -o ntreg.exe ntreg.c -lntdll -lkernel32 */
#include <windows.h>
#include <winternl.h>

/* (not in mingw's headers: ntddk's) */
typedef struct { ULONG TitleIndex, Type, DataLength; UCHAR Data[1]; } KEY_VALUE_PARTIAL_INFORMATION;
typedef struct { ULONG TitleIndex, Type, NameLength; WCHAR Name[1]; } KEY_VALUE_BASIC_INFORMATION;
typedef struct { LARGE_INTEGER LastWriteTime; ULONG TitleIndex, NameLength; WCHAR Name[1]; } KEY_BASIC_INFORMATION;
typedef struct { LARGE_INTEGER LastWriteTime; ULONG TitleIndex, ClassOffset, ClassLength, SubKeys, MaxNameLen,
                 MaxClassLen, Values, MaxValueNameLen, MaxValueDataLen; WCHAR Class[1]; } KEY_FULL_INFORMATION;
enum { KeyBasicInformation = 0, KeyFullInformation = 2 };
enum { KeyValueBasicInformation = 0, KeyValuePartialInformation = 2 };
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xC0000034)
#define STATUS_BUFFER_OVERFLOW_ ((NTSTATUS)0x80000005)
#define STATUS_NO_MORE_ENTRIES_ ((NTSTATUS)0x8000001A)
#define STATUS_KEY_DELETED_ ((NTSTATUS)0xC000017C)

NTSTATUS NTAPI NtCreateKey(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, ULONG, PUNICODE_STRING, ULONG, PULONG);
NTSTATUS NTAPI NtOpenKey(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES);
NTSTATUS NTAPI NtSetValueKey(HANDLE, PUNICODE_STRING, ULONG, ULONG, PVOID, ULONG);
NTSTATUS NTAPI NtQueryValueKey(HANDLE, PUNICODE_STRING, ULONG, PVOID, ULONG, PULONG);
NTSTATUS NTAPI NtEnumerateValueKey(HANDLE, ULONG, ULONG, PVOID, ULONG, PULONG);
NTSTATUS NTAPI NtEnumerateKey(HANDLE, ULONG, ULONG, PVOID, ULONG, PULONG);
NTSTATUS NTAPI NtQueryKey(HANDLE, ULONG, PVOID, ULONG, PULONG);
NTSTATUS NTAPI NtDeleteValueKey(HANDLE, PUNICODE_STRING);
NTSTATUS NTAPI NtDeleteKey(HANDLE);
NTSTATUS NTAPI NtFlushKey(HANDLE);

static HANDLE out;

static void say(const char *s)
{
    DWORD n;
    WriteFile(out, s, (DWORD)lstrlenA(s), &n, 0);
}

static void say_hex(const char *s, unsigned v)
{
    char d[16], *p = d + sizeof d;
    *--p = 0;
    *--p = '\n';
    do
        *--p = "0123456789abcdef"[v & 15];
    while (v >>= 4);
    say(s);
    say(" 0x");
    say(p);
}

static void ustr(UNICODE_STRING *u, const WCHAR *s)
{
    u->Buffer = (WCHAR *)s;
    u->Length = (USHORT)(lstrlenW(s) * 2);
    u->MaximumLength = u->Length + 2;
}

static NTSTATUS key(HANDLE *h, const WCHAR *path, int create, ULONG options, ULONG *disp)
{
    UNICODE_STRING u;
    OBJECT_ATTRIBUTES oa;
    ustr(&u, path);
    InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE, 0, 0);
    return create ? NtCreateKey(h, KEY_ALL_ACCESS, &oa, 0, 0, options, disp) : NtOpenKey(h, KEY_READ, &oa);
}

static int same(const void *a, const void *b, unsigned n)
{
    const unsigned char *x = a, *y = b;
    while (n--)
        if (*x++ != *y++)
            return 0;
    return 1;
}

void start(void)
{
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE k, k2;
    ULONG disp = 0, len;
    NTSTATUS st;
    UNICODE_STRING n;
    union { KEY_VALUE_PARTIAL_INFORMATION p; BYTE b[512]; } v;

    st = key(&k, L"\\Registry\\Machine\\SOFTWARE\\RainydayTest", 1, 0, &disp);
    if (st || disp != REG_CREATED_NEW_KEY) {
        say_hex("ntreg: create failed", (unsigned)st);
        ExitProcess(1);
    }
    say("ntreg: key made\n");
    if (!key(&k2, L"\\REGISTRY\\MACHINE\\software\\rainydaytest", 1, 0, &disp) && disp == REG_OPENED_EXISTING_KEY) {
        say("ntreg: made again: opened, any case\n");
        CloseHandle(k2);
    }

    /* values of each kind */
    static const WCHAR sz[] = L"hello registry";
    static const WCHAR multi[] = L"one\0two\0";
    DWORD dw = 0x12345678;
    BYTE bin[5] = { 1, 2, 3, 0xFE, 0xFF };
    ustr(&n, L"Text");
    NtSetValueKey(k, &n, 0, REG_SZ, (PVOID)sz, sizeof sz);
    ustr(&n, L"Number");
    NtSetValueKey(k, &n, 0, REG_DWORD, &dw, 4);
    ustr(&n, L"Bytes");
    NtSetValueKey(k, &n, 0, REG_BINARY, bin, 5);
    ustr(&n, L"List");
    NtSetValueKey(k, &n, 0, REG_MULTI_SZ, (PVOID)multi, sizeof multi);
    ustr(&n, L"");
    NtSetValueKey(k, &n, 0, REG_SZ, (PVOID)L"default", 16);
    int good = 1;
    ustr(&n, L"text");
    st = NtQueryValueKey(k, &n, KeyValuePartialInformation, &v, sizeof v, &len);
    good &= !st && v.p.Type == REG_SZ && v.p.DataLength == sizeof sz && same(v.p.Data, sz, sizeof sz);
    ustr(&n, L"Number");
    st = NtQueryValueKey(k, &n, KeyValuePartialInformation, &v, sizeof v, &len);
    good &= !st && v.p.Type == REG_DWORD && *(DWORD *)v.p.Data == dw;
    ustr(&n, L"Bytes");
    st = NtQueryValueKey(k, &n, KeyValuePartialInformation, &v, sizeof v, &len);
    good &= !st && v.p.Type == REG_BINARY && v.p.DataLength == 5 && same(v.p.Data, bin, 5);
    ustr(&n, L"List");
    st = NtQueryValueKey(k, &n, KeyValuePartialInformation, &v, sizeof v, &len);
    good &= !st && v.p.Type == REG_MULTI_SZ && v.p.DataLength == sizeof multi && same(v.p.Data, multi, sizeof multi);
    ustr(&n, L"");
    st = NtQueryValueKey(k, &n, KeyValuePartialInformation, &v, sizeof v, &len);
    good &= !st && same(v.p.Data, L"default", 16);
    if (good)
        say("ntreg: values read back (sz, dword, binary, multi, default)\n");
    ustr(&n, L"Text");
    len = 0;
    st = NtQueryValueKey(k, &n, KeyValuePartialInformation, &v, 14, &len);
    if (st == STATUS_BUFFER_OVERFLOW_ && len == 12 + sizeof sz && v.p.DataLength == sizeof sz)
        say("ntreg: short buffer: overflow, size told\n");
    ustr(&n, L"Missing");
    if (NtQueryValueKey(k, &n, KeyValuePartialInformation, &v, sizeof v, &len) == STATUS_OBJECT_NAME_NOT_FOUND)
        say("ntreg: missing value: not found\n");

    /* enumeration: its values; it among SOFTWARE's subkeys */
    ULONG i, nvals = 0;
    union { KEY_VALUE_BASIC_INFORMATION b; BYTE x[512]; } vb;
    for (i = 0; !NtEnumerateValueKey(k, i, KeyValueBasicInformation, &vb, sizeof vb, &len); i++)
        nvals++;
    if (nvals == 5 && NtEnumerateValueKey(k, i, KeyValueBasicInformation, &vb, sizeof vb, &len) == STATUS_NO_MORE_ENTRIES_)
        say("ntreg: five values enumerated\n");
    union { KEY_FULL_INFORMATION f; BYTE x[512]; } kf;
    if (!NtQueryKey(k, KeyFullInformation, &kf, sizeof kf, &len) && kf.f.Values == 5 && kf.f.SubKeys == 0)
        say("ntreg: key information counts\n");
    HANDLE soft;
    union { KEY_BASIC_INFORMATION b; BYTE x[512]; } kb;
    if (!key(&soft, L"\\Registry\\Machine\\SOFTWARE", 0, 0, 0)) {
        int found = 0;
        for (i = 0; !NtEnumerateKey(soft, i, KeyBasicInformation, &kb, sizeof kb, &len); i++)
            if (kb.b.NameLength == 24 && same(kb.b.Name, L"RainydayTest", 24))
                found = 1;
        if (found)
            say("ntreg: found among SOFTWARE's subkeys\n");
        CloseHandle(soft);
    }

    /* SYSTEM\CurrentControlSet: the current control set (ControlSet001) by another name; both listed */
    HANDLE cs1, ccs, sys;
    if (!key(&ccs, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\RainydayLink", 1, REG_OPTION_VOLATILE, 0)) {
        ustr(&n, L"Via");
        dw = 0x4c4e4b;
        NtSetValueKey(ccs, &n, 0, REG_DWORD, &dw, 4);
        int seen = 0, names = 0;
        if (!key(&cs1, L"\\Registry\\Machine\\SYSTEM\\ControlSet001\\Control\\RainydayLink", 0, 0, 0)) {
            seen = !NtQueryValueKey(cs1, &n, KeyValuePartialInformation, &v, sizeof v, &len) &&
                   *(DWORD *)v.p.Data == 0x4c4e4b;
            CloseHandle(cs1);
        }
        if (!key(&sys, L"\\Registry\\Machine\\SYSTEM", 0, 0, 0)) {
            for (i = 0; !NtEnumerateKey(sys, i, KeyBasicInformation, &kb, sizeof kb, &len); i++)
                names |= (kb.b.NameLength == 34 && same(kb.b.Name, L"CurrentControlSet", 34)) |
                         (kb.b.NameLength == 26 && same(kb.b.Name, L"ControlSet001", 26)) << 1;
            CloseHandle(sys);
        }
        NtDeleteKey(ccs);
        CloseHandle(ccs);
        if (seen && names == 3)
            say("ntreg: CurrentControlSet is ControlSet001\n");
    }

    /* ReactOS's hive: the code page table's file */
    HANDLE cp;
    if (!key(&cp, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\Nls\\CodePage", 0, 0, 0)) {
        ustr(&n, L"437");
        if (!NtQueryValueKey(cp, &n, KeyValuePartialInformation, &v, sizeof v, &len) &&
            same(v.p.Data, L"c_437.nls", 20))
            say("ntreg: ReactOS's hive: code page 437 in c_437.nls\n");
        CloseHandle(cp);
    }

    /* HKLM\HARDWARE, NOT's from Linux: the machine's identifier, processor 0's vendor and clock */
    HANDLE hs, hc;
    if (!key(&hs, L"\\Registry\\Machine\\HARDWARE\\DESCRIPTION\\System", 0, 0, 0)) {
        int ok = 0;
        ustr(&n, L"Identifier");
        if (!NtQueryValueKey(hs, &n, KeyValuePartialInformation, &v, sizeof v, &len) && v.p.Type == REG_SZ &&
            same(v.p.Data, L"AT/AT COMPATIBLE", 34) &&
            !key(&hc, L"\\Registry\\Machine\\HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, 0, 0)) {
            ustr(&n, L"VendorIdentifier");
            int vend = !NtQueryValueKey(hc, &n, KeyValuePartialInformation, &v, sizeof v, &len) && v.p.Type == REG_SZ &&
                       v.p.DataLength > 2;
            ustr(&n, L"~MHz");
            ok = vend && !NtQueryValueKey(hc, &n, KeyValuePartialInformation, &v, sizeof v, &len) && v.p.Type == REG_DWORD &&
                 *(ULONG *)v.p.Data > 0;
            CloseHandle(hc);
        }
        if (ok)
            say("ntreg: HARDWARE: the system, processor 0\n");
        CloseHandle(hs);
    }

    /* deleting: a value, the key (the handle then finds it deleted) */
    ustr(&n, L"Bytes");
    if (!NtDeleteValueKey(k, &n) && NtQueryValueKey(k, &n, KeyValuePartialInformation, &v, sizeof v, &len) ==
        STATUS_OBJECT_NAME_NOT_FOUND)
        say("ntreg: value deleted\n");
    HANDLE parent_del;
    if (!key(&k2, L"\\Registry\\Machine\\SOFTWARE\\RainydayTest\\Child", 1, 0, &disp)) {
        if (!key(&parent_del, L"\\Registry\\Machine\\SOFTWARE\\RainydayTest", 0, 0, 0)) {
            HANDLE kk;
            (void)kk;
            /* (a key with a subkey: not deletable) */
            if (NtDeleteKey(k) == (NTSTATUS)0xC0000121)
                say("ntreg: key with a subkey: cannot delete\n");
            CloseHandle(parent_del);
        }
        NtDeleteKey(k2);
        CloseHandle(k2);
    }
    if (!NtDeleteKey(k) && NtQueryValueKey(k, &n, KeyValuePartialInformation, &v, sizeof v, &len) == STATUS_KEY_DELETED_ &&
        key(&k2, L"\\Registry\\Machine\\SOFTWARE\\RainydayTest", 0, 0, 0) == STATUS_OBJECT_NAME_NOT_FOUND)
        say("ntreg: key deleted\n");
    CloseHandle(k);

    /* volatile, and kept */
    if (!key(&k, L"\\Registry\\Machine\\SOFTWARE\\RainydayVolatile", 1, REG_OPTION_VOLATILE, &disp)) {
        ustr(&n, L"Gone");
        NtSetValueKey(k, &n, 0, REG_DWORD, &dw, 4);
        CloseHandle(k);
    }
    if (!key(&k, L"\\Registry\\Machine\\SOFTWARE\\RainydayKept", 1, 0, &disp)) {
        ustr(&n, L"Note");
        NtSetValueKey(k, &n, 0, REG_SZ, (PVOID)L"kept \"quoted\" \x00e9", 32);
        if (!NtFlushKey(k))
            say("ntreg: kept key flushed\n");
        CloseHandle(k);
    }
    say("ntreg: done\n");
    ExitProcess(0);
}
