/* notext.dll: Windows functions that ReactOS's DLLs do not have (ticket 0119). A program that imports one of these
   from the DLL Windows has it in (kernel32.dll, ws2_32.dll) gets it from here: NOT's image loading (not/impfix.h)
   points such an import, one the DLL lacks, at its _vista sibling (kernel32_vista.dll: ReactOS's own) or, failing
   that, here. Only functions with these names and meanings on Windows; each as small as ReactOS lets it be.
   An export ovr_DLL_NAME (DLL lower case, no .dll) overrides DLL!NAME, one ReactOS has but gets wrong for NOT:
   every import of it goes here instead.
     x86_64-w64-mingw32-gcc -O2 -shared -nostdlib -o notext.dll notext.c notext.def -lkernel32 -lntdll */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <winternl.h>
#include <string.h>
#include <stddef.h>

/* ---- kernel32 ---- */

/* CancelIoEx: ReactOS has no NtCancelIoFileEx; CancelIo cancels the calling thread's I/O on the handle, which is
   what a program cancelling its own (the usual case) needs */
BOOL WINAPI notext_CancelIoEx(HANDLE h, LPOVERLAPPED ov)
{
    (void)ov;
    return CancelIo(h);
}

/* CancelSynchronousIo: none pending that it could cancel */
BOOL WINAPI notext_CancelSynchronousIo(HANDLE thread)
{
    (void)thread;
    SetLastError(ERROR_NOT_FOUND);
    return FALSE;
}

/* FlushProcessWriteBuffers: a full barrier (x86-64 orders stores; the other threads' are visible after it) */
VOID WINAPI notext_FlushProcessWriteBuffers(void)
{
    MemoryBarrier();
}

ULONG NTAPI RtlGetCurrentProcessorNumber(void);

VOID WINAPI notext_GetCurrentProcessorNumberEx(PPROCESSOR_NUMBER p)
{
    p->Group = 0;
    p->Number = (BYTE)RtlGetCurrentProcessorNumber();
    p->Reserved = 0;
}

/* TryAcquireSRWLockExclusive: ReactOS's SRW lock (sdk/lib/rtl/srw.c) is owned by bit 0; a free lock is 0 */
BOOLEAN WINAPI notext_TryAcquireSRWLockExclusive(PSRWLOCK l)
{
    return InterlockedCompareExchangePointer(&l->Ptr, (PVOID)1, NULL) == NULL;
}

/* HeapCreate with HEAP_CREATE_ENABLE_EXECUTE (an override: ovr_kernel32_HeapCreate): ReactOS's kernel32 drops the flag
   and its heap commits read-write, which ReactOS's own kernel lets run anyway but Linux does not (a JIT's thunks
   there: wine-mono's delegates called back). Such a heap: its region reserved and committed executable, through a
   commit routine of its own (ReactOS's RtlCreateHeap takes one with a caller's region; not growable then: a heap
   asked for growable gets 64 MiB). Any other: kernel32's. */
NTSTATUS NTAPI NtAllocateVirtualMemory(HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);

static NTSTATUS NTAPI exec_commit(PVOID base, PVOID *addr, PSIZE_T size)
{
    (void)base;
    return NtAllocateVirtualMemory((HANDLE)-1, addr, 0, size, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
}

HANDLE WINAPI notext_HeapCreate(DWORD opt, SIZE_T init, SIZE_T max)
{
    if (!(opt & HEAP_CREATE_ENABLE_EXECUTE))
        return HeapCreate(opt, init, max);
    SIZE_T reserve = max ? (max + 0xFFFF) & ~(SIZE_T)0xFFFF : (SIZE_T)64 << 20;
    SIZE_T commit = init ? (init + 0xFFF) & ~(SIZE_T)0xFFF : 0x1000;
    if (commit > reserve)
        commit = reserve;
    void *base = VirtualAlloc(0, reserve, MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!base)
        return 0;
    if (!VirtualAlloc(base, commit, MEM_COMMIT, PAGE_EXECUTE_READWRITE)) {
        VirtualFree(base, 0, MEM_RELEASE);
        return 0;
    }
    RTL_HEAP_PARAMETERS p = { 0 };
    p.Length = sizeof p;
    p.CommitRoutine = exec_commit;
    p.InitialCommit = commit;
    p.InitialReserve = reserve;
    HANDLE h = RtlCreateHeap(opt & (HEAP_GENERATE_EXCEPTIONS | HEAP_NO_SERIALIZE), base, reserve, commit, 0, &p);
    if (!h) {
        VirtualFree(base, 0, MEM_RELEASE);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    }
    return h;
}

/* ---- ws2_32 ---- */

static int hexv(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static int pton4(const char *s, unsigned char *d)
{
    for (int i = 0; i < 4; i++) {
        unsigned v = 0;
        int n = 0;
        while (*s >= '0' && *s <= '9' && n < 4)
            v = v * 10 + (unsigned)(*s++ - '0'), n++;
        if (!n || v > 255 || (n > 1 && s[-n] == '0'))
            return 0;
        d[i] = (unsigned char)v;
        if (i < 3 && *s++ != '.')
            return 0;
    }
    return *s == 0;
}

static int pton6(const char *s, unsigned char *d)
{
    unsigned short w[8];
    int n = 0, gap = -1;
    if (s[0] == ':' && s[1] == ':')
        gap = 0, s += 2;
    while (*s && n < 8) {
        if (gap < 0 || n > gap || *s != ':') {
            const char *dot = s;
            while (*dot && *dot != ':' && *dot != '.')
                dot++;
            if (*dot == '.') {          /* a v4 tail */
                if (n > 6 || !pton4(s, (unsigned char *)&w[n]))
                    return 0;
                n += 2;
                s += strlen(s);
                break;
            }
            unsigned v = 0;
            int k = 0;
            for (int h; k < 4 && (h = hexv(*s)) >= 0; k++, s++)
                v = v << 4 | (unsigned)h;
            if (!k)
                return 0;
            w[n++] = (unsigned short)(v >> 8 | (v & 0xFF) << 8);
            if (!*s)
                break;
            if (*s++ != ':')
                return 0;
            if (*s == ':') {
                if (gap >= 0)
                    return 0;
                gap = n, s++;
            } else if (!*s)
                return 0;
        } else
            return 0;
    }
    if (*s || (gap < 0 && n != 8) || (gap >= 0 && n > 7))
        return 0;
    unsigned char *o = d;
    memset(d, 0, 16);
    if (gap < 0)
        gap = n;
    memcpy(o, w, (size_t)gap * 2);
    memcpy(o + 16 - (size_t)(n - gap) * 2, w + gap, (size_t)(n - gap) * 2);
    return 1;
}

INT WSAAPI notext_inet_pton(INT af, PCSTR src, PVOID dst)
{
    if (!src || !dst) {
        SetLastError(WSAEFAULT);       /* (WSASetLastError is SetLastError: no ws2_32 import, which brings user32 into every process, a WoW64 one's 64-bit side too) */
        return -1;
    }
    if (af == AF_INET)
        return pton4(src, dst);
    if (af == AF_INET6)
        return pton6(src, dst);
    SetLastError(WSAEAFNOSUPPORT);
    return -1;
}

/* ---- kernel32: Windows 8 and 10 calls Wine 11's DLLs import (0145) ---- */

/* SetThreadDescription: a name for debuggers only; NOT keeps none */
HRESULT WINAPI notext_SetThreadDescription(HANDLE thread, PCWSTR desc)
{
    (void)thread; (void)desc;
    return S_OK;
}

/* ResolveDelayLoadedAPI: the step behind a delay-loaded import (d2d1's, mf's): the DLL loaded on first use, the
   one function the thunk is for looked up and written into the thunk; failing that, the program's hooks as on
   Windows (its DLL hook, then the system one), whose answer goes in the thunk instead */
typedef PVOID (WINAPI *notext_dll_hook)(ULONG, void *);
typedef PVOID (WINAPI *notext_sys_hook)(LPCSTR, LPCSTR);
struct notext_dlinfo {   /* (DELAYLOAD_INFO) */
    ULONG Size;
    const IMAGE_DELAYLOAD_DESCRIPTOR *DelayloadDescriptor;
    IMAGE_THUNK_DATA *ThunkAddress;
    LPCSTR TargetDllName;
    ULONG ImportDescribedByName;
    union { LPCSTR Name; ULONG Ordinal; } Description;
    PVOID TargetModuleBase;
    PVOID Unused;
    ULONG LastError;
};
PVOID WINAPI notext_ResolveDelayLoadedAPI(PVOID base, const IMAGE_DELAYLOAD_DESCRIPTOR *d, notext_dll_hook dllhook,
                                          notext_sys_hook syshook, IMAGE_THUNK_DATA *thunk, ULONG flags)
{
    BYTE *b = base;
    HMODULE *mh = (HMODULE *)(b + d->ModuleHandleRVA);
    IMAGE_THUNK_DATA *iat = (IMAGE_THUNK_DATA *)(b + d->ImportAddressTableRVA);
    IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)(b + d->ImportNameTableRVA);
    LPCSTR dll = (LPCSTR)(b + d->DllNameRVA), fn;
    ULONGLONG o = names[thunk - iat].u1.Ordinal;
    FARPROC f = 0;
    (void)flags;
    fn = IMAGE_SNAP_BY_ORDINAL(o) ? (LPCSTR)(ULONG_PTR)IMAGE_ORDINAL(o) : (LPCSTR)((IMAGE_IMPORT_BY_NAME *)(b + (DWORD)o))->Name;
    if (!*mh) {
        HMODULE m = LoadLibraryA(dll);
        if (m && InterlockedCompareExchangePointer((PVOID *)mh, m, 0))
            FreeLibrary(m);   /* (another thread loaded it first: the one count is enough) */
    }
    if (*mh && (f = GetProcAddress(*mh, fn))) {
        thunk->u1.Function = (ULONG_PTR)f;
        return (PVOID)f;
    }
    struct notext_dlinfo in = { sizeof in, d, thunk, dll, !IMAGE_SNAP_BY_ORDINAL(o), { 0 }, *mh, 0, GetLastError() };
    {   /* (said on stderr, as a debugger would show it: which DLL and function, and why) */
        char m[320], num[12];
        int k = 11;
        DWORD w, e = in.LastError;
        num[k] = 0;
        do num[--k] = (char)('0' + e % 10); while ((e /= 10) && k);
        lstrcpynA(m, "notext: delay load of ", sizeof m);
        lstrcatA(m, dll);
        lstrcatA(m, "!");
        lstrcatA(m, IMAGE_SNAP_BY_ORDINAL(o) ? "(ordinal)" : fn);
        lstrcatA(m, *mh ? " failed: no such function, error " : " failed: not loaded, error ");
        lstrcatA(m, num + k);
        lstrcatA(m, "\r\n");
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), m, lstrlenA(m), &w, 0);
    }
    PVOID r = 0;
    if (IMAGE_SNAP_BY_ORDINAL(o)) in.Description.Ordinal = (ULONG)IMAGE_ORDINAL(o); else in.Description.Name = fn;
    if (dllhook)
        r = dllhook(4 /* DELAYLOAD_GPA_FAILURE */, &in);
    if (!r && syshook)
        r = syshook(dll, fn);
    if (r)
        thunk->u1.Function = (ULONG_PTR)r;
    return r;
}

/* ---- gdi32: the D3DKMT calls Wine 11's wined3d asks the display's adapter with (0145) ----
   NOT has no kernel display driver to open. wined3d only goes on when these work, so they describe one adapter
   and one device by fixed handles, and say "not supported" where wined3d has its own way: video memory (it
   then assumes an amount) and a DC over a texture's memory (no GDI drawing on Direct3D surfaces). Layouts as
   Windows' d3dkmthk.h. */
#define NOTEXT_KMT_ADAPTER 0x40000001u
#define NOTEXT_KMT_DEVICE  0x40000002u
static const LUID notext_kmt_luid = { 0x4e4f5401, 0 };   /* ("NOT", 1) */
struct notext_kmt_open_gdi { WCHAR DeviceName[32]; UINT hAdapter; LUID AdapterLuid; UINT VidPnSourceId; };
struct notext_kmt_open_luid { LUID AdapterLuid; UINT hAdapter; };
struct notext_kmt_create_device { union { UINT hAdapter; void *pAdapter; } a; UINT Flags; UINT hDevice; };
#define NOTEXT_STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define NOTEXT_STATUS_NOT_SUPPORTED     ((NTSTATUS)0xC00000BBL)

NTSTATUS WINAPI notext_D3DKMTOpenAdapterFromGdiDisplayName(struct notext_kmt_open_gdi *o)
{
    static const WCHAR pre[] = L"\\\\.\\DISPLAY";
    int i;
    for (i = 0; pre[i]; i++)
        if (o->DeviceName[i] != pre[i])
            return NOTEXT_STATUS_INVALID_PARAMETER;
    o->hAdapter = NOTEXT_KMT_ADAPTER;
    o->AdapterLuid = notext_kmt_luid;
    o->VidPnSourceId = o->DeviceName[i] >= L'1' && o->DeviceName[i] <= L'9' ? o->DeviceName[i] - L'1' : 0;
    return 0;
}

NTSTATUS WINAPI notext_D3DKMTOpenAdapterFromLuid(struct notext_kmt_open_luid *o)
{
    if (o->AdapterLuid.LowPart != notext_kmt_luid.LowPart || o->AdapterLuid.HighPart != notext_kmt_luid.HighPart)
        return NOTEXT_STATUS_INVALID_PARAMETER;
    o->hAdapter = NOTEXT_KMT_ADAPTER;
    return 0;
}

NTSTATUS WINAPI notext_D3DKMTCreateDevice(struct notext_kmt_create_device *c)
{
    if (c->a.hAdapter != NOTEXT_KMT_ADAPTER)
        return NOTEXT_STATUS_INVALID_PARAMETER;
    c->hDevice = NOTEXT_KMT_DEVICE;
    return 0;
}

NTSTATUS WINAPI notext_D3DKMTCloseAdapter(const UINT *h) { return *h == NOTEXT_KMT_ADAPTER ? 0 : NOTEXT_STATUS_INVALID_PARAMETER; }
NTSTATUS WINAPI notext_D3DKMTDestroyDevice(const UINT *h) { return *h == NOTEXT_KMT_DEVICE ? 0 : NOTEXT_STATUS_INVALID_PARAMETER; }
NTSTATUS WINAPI notext_D3DKMTSetVidPnSourceOwner(const void *o) { (void)o; return 0; }   /* (one owner: the program) */
NTSTATUS WINAPI notext_D3DKMTQueryVideoMemoryInfo(void *q) { (void)q; return NOTEXT_STATUS_NOT_SUPPORTED; }
NTSTATUS WINAPI notext_D3DKMTCreateDCFromMemory(void *c) { (void)c; return NOTEXT_STATUS_NOT_SUPPORTED; }
NTSTATUS WINAPI notext_D3DKMTDestroyDCFromMemory(const void *d) { (void)d; return NOTEXT_STATUS_INVALID_PARAMETER; }
/* (Wine 11's wined3d sends its own drivers an escape, a full-screen window's present rectangle; it ignores the answer) */
NTSTATUS WINAPI notext_D3DKMTEscape(const void *e) { (void)e; return NOTEXT_STATUS_NOT_SUPPORTED; }

/* ---- dwrite's (Wine 11's PE half; 0145) ---- */

/* RtlFindExportedRoutineByName: a module's export by name, from its export table (no forwarders followed, as
   on Windows). Wine's DLLs look for their Unix side's entry in ntdll with it: not there, so they go without. */
/* (Wine's wow64 writes the 32-bit ntdll's __wine_syscall_dispatcher and __wine_unix_call_dispatcher, and wow64cpu
   reads the 64-bit one's __wine_unix_call_dispatcher: ReactOS's have none. Variables of ours instead, 0200: the
   system calls go through TEB32's WOW32Reserved, which wow64 sets too (peload's stub at SharedUserData's
   SystemCall); Unix calls fail) */
/* (one Unix side there is, in a PE DLL: dwrite's, FreeType's glyphs, notdwft.dll (0236): its calls known by
   where they come from, dwrite.dll; Wine's handle is 0 for every DLL here) */
static NTSTATUS WINAPI notext_no_unix_call(ULONG64 h, ULONG code, void *args)
{
    static long (*dwft)(unsigned, void *);
    static HMODULE dwrite;
    HMODULE from = 0;
    (void)h;
    if (!dwrite)
        dwrite = GetModuleHandleA("dwrite.dll");
    if (dwrite && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                     (LPCWSTR)__builtin_return_address(0), &from) && from == dwrite) {
        if (!dwft) {
            HMODULE m = LoadLibraryA("notdwft.dll");
            dwft = m ? (void *)GetProcAddress(m, "notdwft_call") : 0;
        }
        if (dwft)
            return dwft(code, args);
    }
    return NOTEXT_STATUS_NOT_SUPPORTED;
}
static ULONG notext_wine_syscall_dispatcher32;
#ifdef _WIN64
static ULONG notext_wine_unix_call_dispatcher32;   /* (wow64's to write, for the 32-bit side) */
#else
/* (the i386 notext.dll, a 32-bit program's: its Wine DLLs' dispatcher (32-bit dwrite's: notdwft.dll's, syswow64);
   it was 0, so their first Unix call called address 0) */
static NTSTATUS WINAPI notext_no_unix_call(ULONG64 h, ULONG code, void *args);
static ULONG notext_wine_unix_call_dispatcher32 = (ULONG)(ULONG_PTR)notext_no_unix_call;
#endif
static void *notext_wine_unix_call_dispatcher64 = (void *)notext_no_unix_call;
static PVOID notext_wine_variable(PVOID base, PCSTR name, int is32)
{
    (void)base;
    if (!strcmp(name, "__wine_syscall_dispatcher"))
        return is32 ? &notext_wine_syscall_dispatcher32 : 0;
    if (!strcmp(name, "__wine_unix_call_dispatcher"))
        return is32 ? (PVOID)&notext_wine_unix_call_dispatcher32 : (PVOID)&notext_wine_unix_call_dispatcher64;
    return 0;
}

PVOID NTAPI notext_RtlFindExportedRoutineByName(PVOID base, PCSTR name)
{
    BYTE *b = base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew);
    int is32 = nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC;   /* (a 32-bit module's: WoW64, 0200) */
    IMAGE_DATA_DIRECTORY *dd = is32 ? &((IMAGE_NT_HEADERS32 *)nt)->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT]
                                    : &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dd->Size)
        return notext_wine_variable(base, name, is32);
    IMAGE_EXPORT_DIRECTORY *ex = (IMAGE_EXPORT_DIRECTORY *)(b + dd->VirtualAddress);
    DWORD *names = (DWORD *)(b + ex->AddressOfNames), *funcs = (DWORD *)(b + ex->AddressOfFunctions);
    WORD *ords = (WORD *)(b + ex->AddressOfNameOrdinals);
    DWORD lo = 0, hi = ex->NumberOfNames;
    while (lo < hi) {   /* (the names are sorted) */
        DWORD mid = (lo + hi) / 2;
        int c = strcmp((const char *)(b + names[mid]), name);
        if (!c) {
            DWORD rva = funcs[ords[mid]];
            if (rva >= dd->VirtualAddress && rva < dd->VirtualAddress + dd->Size)
                return 0;   /* (a forwarder) */
            return b + rva;
        }
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    return notext_wine_variable(base, name, is32);
}

/* gdi32's font-file calls behind DirectWrite's GDI interop (a DirectWrite font from a GDI one): Windows 10's,
   which ReactOS's GDI has not got: they fail, and that one way of making a font face with them */
BOOL WINAPI notext_GetFontRealizationInfo(HDC dc, void *info) { (void)dc; (void)info; return FALSE; }
BOOL WINAPI notext_GetFontFileInfo(DWORD id, DWORD i, void *info, SIZE_T size, SIZE_T *needed)
{
    (void)id; (void)i; (void)info; (void)size;
    if (needed) *needed = 0;
    return FALSE;
}
BOOL WINAPI notext_GetFontFileData(DWORD id, DWORD i, UINT64 off, void *buf, SIZE_T size)
{
    (void)id; (void)i; (void)off; (void)buf; (void)size;
    return FALSE;
}

/* ---- round 3's programs (12-16: mpv, WinMerge, KeePassXC): Windows 7 to 10 calls ReactOS has not got. Those
   of user32, advapi32, shell32 and ole32 looked up when first called (notext.dll imports kernel32, ntdll and ws2_32
   only: it loads before the rest) ---- */
static FARPROC late(const char *dll, const char *fn)
{
    HMODULE m = GetModuleHandleA(dll);
    if (!m)
        m = LoadLibraryA(dll);
    return m ? GetProcAddress(m, fn) : 0;
}

/* CreateFile2 (Windows 8): CreateFileW, its extended parameters taken apart */
typedef struct { DWORD dwSize, dwFileAttributes, dwFileFlags, dwSecurityQosFlags;
                 LPSECURITY_ATTRIBUTES lpSecurityAttributes; HANDLE hTemplateFile; } notext_cf2;
HANDLE WINAPI notext_CreateFile2(LPCWSTR name, DWORD access, DWORD share, DWORD disp, const notext_cf2 *x)
{
    DWORD fl = x ? x->dwFileAttributes | x->dwFileFlags | x->dwSecurityQosFlags : FILE_ATTRIBUTE_NORMAL;
    return CreateFileW(name, access, share, x ? x->lpSecurityAttributes : 0, disp, fl, x ? x->hTemplateFile : 0);
}

/* RegDeleteKeyValueW (Vista): the subkey opened, its value deleted */
LONG WINAPI notext_RegDeleteKeyValueW(HKEY key, LPCWSTR sub, LPCWSTR value)
{
    LONG (WINAPI *open)(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY) = (void *)late("advapi32.dll", "RegOpenKeyExW");
    LONG (WINAPI *del)(HKEY, LPCWSTR) = (void *)late("advapi32.dll", "RegDeleteValueW");
    LONG (WINAPI *close)(HKEY) = (void *)late("advapi32.dll", "RegCloseKey");
    HKEY k = key;
    if (!open || !del || !close)
        return ERROR_CALL_NOT_IMPLEMENTED;
    if (sub && *sub) {
        LONG r = open(key, sub, 0, KEY_SET_VALUE, &k);
        if (r)
            return r;
    }
    LONG r = del(k, value);
    if (k != key)
        close(k);
    return r;
}

/* the network-change notifications (Vista's iphlpapi): accepted, none ever sent (NOT's network does not change
   under a program) */
DWORD WINAPI notext_NotifyIpInterfaceChange(USHORT family, void *cb, void *ctx, BOOLEAN initial, HANDLE *h)
{
    (void)family; (void)cb; (void)ctx; (void)initial;
    if (h)
        *h = (HANDLE)(ULONG_PTR)0x4e4f5403;
    return NO_ERROR;
}
DWORD WINAPI notext_CancelMibChangeNotify2(HANDLE h) { (void)h; return NO_ERROR; }
DWORD WINAPI notext_NotifyRouteChange2(USHORT family, void *cb, void *ctx, BOOLEAN initial, HANDLE *h)
{                                       /* (the routes' the same way: ImageMagick imports it) */
    return notext_NotifyIpInterfaceChange(family, cb, ctx, initial, h);
}

/* ---- Windows 8's, that CPython 3.9+ imports (0161) ---- */

/* AddDllDirectory, RemoveDllDirectory: the process's list of added directories, each one's cookie its entry.
   (ReactOS's LoadLibraryExW passes over LOAD_LIBRARY_SEARCH_* and searches as before: its program's own folder
   first, where a program's DLLs usually are; LOAD_LIBRARY_SEARCH_USER_DIRS taking the list: when one needs it) */
static struct { WCHAR *dir; } dlldirs[64];
static CRITICAL_SECTION dlldirs_cs;
static LONG dlldirs_init;

static void dlldirs_lock(void)
{
    if (InterlockedCompareExchange(&dlldirs_init, 1, 0) == 0) {
        InitializeCriticalSection(&dlldirs_cs);
        InterlockedExchange(&dlldirs_init, 2);
    }
    while (dlldirs_init != 2)
        Sleep(0);
    EnterCriticalSection(&dlldirs_cs);
}

void *WINAPI notext_AddDllDirectory(PCWSTR dir)
{
    if (!dir || !((dir[0] && dir[1] == L':' && (dir[2] == L'\\' || dir[2] == L'/')) || (dir[0] == L'\\' && dir[1] == L'\\'))) {
        SetLastError(ERROR_INVALID_PARAMETER);     /* (a full path only, as Windows) */
        return 0;
    }
    if (GetFileAttributesW(dir) == INVALID_FILE_ATTRIBUTES)
        return 0;                                   /* (its error: the file system's) */
    size_t n = lstrlenW(dir) + 1;
    WCHAR *copy = HeapAlloc(GetProcessHeap(), 0, n * sizeof(WCHAR));
    if (!copy) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    memcpy(copy, dir, n * sizeof(WCHAR));
    dlldirs_lock();
    for (int i = 0; i < 64; i++)
        if (!dlldirs[i].dir) {
            dlldirs[i].dir = copy;
            LeaveCriticalSection(&dlldirs_cs);
            return &dlldirs[i];
        }
    LeaveCriticalSection(&dlldirs_cs);
    HeapFree(GetProcessHeap(), 0, copy);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return 0;
}

BOOL WINAPI notext_RemoveDllDirectory(void *cookie)
{
    BOOL ok = FALSE;
    dlldirs_lock();
    for (int i = 0; i < 64; i++)
        if (cookie == &dlldirs[i] && dlldirs[i].dir) {
            HeapFree(GetProcessHeap(), 0, dlldirs[i].dir);
            dlldirs[i].dir = 0;
            ok = TRUE;
        }
    LeaveCriticalSection(&dlldirs_cs);
    if (!ok)
        SetLastError(ERROR_INVALID_PARAMETER);
    return ok;
}

/* CopyFile2: CopyFileExW with its extended parameters' copy flags, cancel flag and progress routine (a
   COPYFILE2 progress routine takes other arguments: not called, the copy going on as CopyFile2 without one) */
typedef struct { DWORD dwSize, dwCopyFlags; BOOL *pfCancel; void *pProgressRoutine; void *pvCallbackContext; } notext_copyfile2_params;

HRESULT WINAPI notext_CopyFile2(PCWSTR from, PCWSTR to, const notext_copyfile2_params *p)
{
    DWORD flags = p ? p->dwCopyFlags & (COPY_FILE_FAIL_IF_EXISTS | COPY_FILE_RESTARTABLE | COPY_FILE_OPEN_SOURCE_FOR_WRITE |
                                         COPY_FILE_ALLOW_DECRYPTED_DESTINATION | COPY_FILE_COPY_SYMLINK) : 0;
    if (CopyFileExW(from, to, 0, 0, p ? p->pfCancel : 0, flags))
        return S_OK;
    return HRESULT_FROM_WIN32(GetLastError());
}

/* PssCaptureSnapshot, PssQuerySnapshot, PssFreeSnapshot: a snapshot of the process's information only
   (PSS_QUERY_PROCESS_INFORMATION: what CPython's os.getppid asks); the rest of what may be captured, its
   address space, handles and threads, is not (PSS_CAPTURE_NONE and the information flags taken; others refused) */
typedef struct {
    DWORD Version, ExitStatus; void *PebBaseAddress; ULONG_PTR AffinityMask; LONG BasePriority;
    DWORD ProcessId, ParentProcessId, Flags; FILETIME CreateTime, ExitTime, KernelTime, UserTime; DWORD PriorityClass;
    ULONG_PTR PeakVirtualSize, VirtualSize; DWORD PageFaultCount;
    ULONG_PTR PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage,
              QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage, PrivateUsage;
    DWORD ExecuteFlags; WCHAR ImageFileName[MAX_PATH];
} notext_pss_process_information;

#define NOTEXT_PSS_MAGIC 0x53535054u    /* (TPSS) */
struct notext_pss { DWORD magic; notext_pss_process_information pi; };

DWORD WINAPI notext_PssCaptureSnapshot(HANDLE process, DWORD flags, DWORD ctxflags, HANDLE *snapshot)
{
    (void)ctxflags;
    if (!snapshot)
        return ERROR_INVALID_PARAMETER;
    if (flags & 0x000000FFu)            /* (PSS_CAPTURE_VA_CLONE .. PSS_CAPTURE_THREAD_CONTEXT: not captured) */
        return ERROR_NOT_SUPPORTED;
    struct notext_pss *s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *s);
    if (!s)
        return ERROR_NOT_ENOUGH_MEMORY;
    s->magic = NOTEXT_PSS_MAGIC;
    notext_pss_process_information *pi = &s->pi;
    pi->Version = 1;
    PROCESS_BASIC_INFORMATION b;
    ULONG_PTR ext[6];                   /* (its InheritedFromUniqueProcessId: the parent) */
    NTSTATUS st = NtQueryInformationProcess(process, ProcessBasicInformation, &b, sizeof b, 0);
    if (st < 0) {
        HeapFree(GetProcessHeap(), 0, s);
        return RtlNtStatusToDosError(st);
    }
    memcpy(ext, &b, sizeof ext);
    pi->ExitStatus = (DWORD)ext[0];
    pi->PebBaseAddress = b.PebBaseAddress;
    pi->AffinityMask = ext[2];
    pi->BasePriority = (LONG)ext[3];
    pi->ProcessId = (DWORD)ext[4];
    pi->ParentProcessId = (DWORD)ext[5];
    GetProcessTimes(process, &pi->CreateTime, &pi->ExitTime, &pi->KernelTime, &pi->UserTime);
    pi->PriorityClass = GetPriorityClass(process);
    DWORD n = MAX_PATH;
    BOOL (WINAPI *image)(HANDLE, DWORD, LPWSTR, PDWORD) = (void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "QueryFullProcessImageNameW");
    if (image)
        image(process, 0, pi->ImageFileName, &n);
    *snapshot = s;
    return ERROR_SUCCESS;
}

DWORD WINAPI notext_PssQuerySnapshot(HANDLE snapshot, DWORD what, void *buf, DWORD len)
{
    struct notext_pss *s = snapshot;
    if (!s || s->magic != NOTEXT_PSS_MAGIC || !buf)
        return ERROR_INVALID_PARAMETER;
    if (what != 0)                      /* (PSS_QUERY_PROCESS_INFORMATION only: nothing else captured) */
        return ERROR_NOT_FOUND;
    if (len != sizeof s->pi)
        return ERROR_BAD_LENGTH;
    memcpy(buf, &s->pi, sizeof s->pi);
    return ERROR_SUCCESS;
}

DWORD WINAPI notext_PssFreeSnapshot(HANDLE process, HANDLE snapshot)
{
    (void)process;
    struct notext_pss *s = snapshot;
    if (!s || s->magic != NOTEXT_PSS_MAGIC)
        return ERROR_INVALID_PARAMETER;
    s->magic = 0;
    HeapFree(GetProcessHeap(), 0, s);
    return ERROR_SUCCESS;
}

/* QueryUnbiasedInterruptTime (Windows 7), QueryUnbiasedInterruptTimePrecise (Windows 10): the time since boot in
   100 ns units, sleep left out: the performance counter's (NOT's: the host's monotonic clock; Firefox's TimeStamp) */
static ULONGLONG notext_uit(void)
{
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return f.QuadPart ? (ULONGLONG)(c.QuadPart / f.QuadPart) * 10000000ull +
                        (ULONGLONG)(c.QuadPart % f.QuadPart) * 10000000ull / (ULONGLONG)f.QuadPart : 0;
}
BOOL WINAPI notext_QueryUnbiasedInterruptTime(PULONGLONG t)
{
    if (!t) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *t = notext_uit();
    return TRUE;
}
void WINAPI notext_QueryUnbiasedInterruptTimePrecise(PULONGLONG t) { if (t) *t = notext_uit(); }

/* SetWaitableTimerEx: SetWaitableTimer, its tolerable delay a hint only (none: on time) and no wake context
   (resuming from sleep: NOT's machine does not suspend under its programs) */
BOOL WINAPI notext_SetWaitableTimerEx(HANDLE timer, const LARGE_INTEGER *due, LONG period, PTIMERAPCROUTINE fn,
                                      void *arg, void *wake, ULONG delay)
{
    (void)wake; (void)delay;
    return SetWaitableTimer(timer, due, period, fn, arg, FALSE);
}

/* msvcrt's _time32 (Windows' 64-bit msvcrt has it; ReactOS's has time and _time64 only): the seconds since 1970
   in 32 bits, as time() gives them (binutils' as and ld, w64devkit's: 0161) */
int WINAPI notext__time32(int *t)
{
    FILETIME f;
    GetSystemTimeAsFileTime(&f);
    ULONGLONG v = ((ULONGLONG)f.dwHighDateTime << 32 | f.dwLowDateTime) / 10000000ull - 11644473600ull;
    int r = (int)v;
    if (t)
        *t = r;
    return r;
}

/* CreateWaitableTimerExW (an override: ReactOS's kernel32 has it as a stub that raises): CreateWaitableTimerW,
   manual reset as its flags ask; CREATE_WAITABLE_TIMER_HIGH_RESOLUTION's precision is the timer's own already
   (NOT's waits are its clock's), and the access asked is what the handle gets on Windows, here all of it */
HANDLE WINAPI notext_CreateWaitableTimerExW(SECURITY_ATTRIBUTES *sa, PCWSTR name, DWORD flags, DWORD access)
{
    (void)access;
    if (flags & ~3u) {                  /* (CREATE_WAITABLE_TIMER_MANUAL_RESET 1, _HIGH_RESOLUTION 2: none else) */
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    return CreateWaitableTimerW(sa, flags & 1, name);
}

/* InitializeProcThreadAttributeList, UpdateProcThreadAttribute, DeleteProcThreadAttributeList (overrides: our
   kernel32 has them as stubs; its CreateProcess takes EXTENDED_STARTUPINFO_PRESENT as it is)
   (CPython's subprocess: a STARTUPINFOEX with PROC_THREAD_ATTRIBUTE_HANDLE_LIST, 0161). The list as Wine keeps it;
   the attributes are kept, not acted on: a handle list narrows the inheritable handles a child gets, and NOT's
   child gets every inheritable one (more than Windows would give it, never fewer); a parent process, a job list
   and the rest: as if not asked */
struct notext_attr { DWORD_PTR attr; SIZE_T size; void *value; };
struct notext_attr_list { DWORD mask, size, count, pad; DWORD_PTR unk; struct notext_attr attrs[]; };

BOOL WINAPI notext_InitializeProcThreadAttributeList(struct notext_attr_list *list, DWORD count, DWORD flags, SIZE_T *size)
{
    SIZE_T need = sizeof(struct notext_attr_list) + (SIZE_T)count * sizeof(struct notext_attr);
    if (flags || !size) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (!list || *size < need) {
        *size = need;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    list->mask = 0, list->size = count, list->count = 0, list->pad = 0, list->unk = 0;
    *size = need;
    return TRUE;
}

BOOL WINAPI notext_UpdateProcThreadAttribute(struct notext_attr_list *list, DWORD flags, DWORD_PTR attr, void *value,
                                             SIZE_T size, void *prev, SIZE_T *ret)
{
    (void)prev; (void)ret;
    if (!list || flags || (attr & 0xFFFF) >= 32) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (list->mask & (1u << (attr & 0xFFFF))) {
        SetLastError(ERROR_OBJECT_NAME_EXISTS);
        return FALSE;
    }
    if (list->count >= list->size) {
        SetLastError(ERROR_GEN_FAILURE);
        return FALSE;
    }
    list->mask |= 1u << (attr & 0xFFFF);
    list->attrs[list->count].attr = attr, list->attrs[list->count].size = size, list->attrs[list->count].value = value;
    list->count++;
    return TRUE;
}

void WINAPI notext_DeleteProcThreadAttributeList(struct notext_attr_list *list) { (void)list; }

/* GetIfTable2Ex, ConvertInterfaceLuidToNameW (Vista's iphlpapi): ReactOS's iphlpapi has no MIB_IF_ROW2 tables;
   as Windows without an IP stack to list: ERROR_NOT_SUPPORTED, and so no LUID known */
DWORD WINAPI notext_GetIfTable2Ex(int level, void **table)
{
    (void)level;
    if (table)
        *table = 0;
    return ERROR_NOT_SUPPORTED;
}

DWORD WINAPI notext_GetIpForwardTable2(USHORT family, void **table)   /* (the route table: the same, ImageMagick's) */
{
    (void)family;
    if (table)
        *table = 0;
    return ERROR_NOT_SUPPORTED;
}

DWORD WINAPI notext_ConvertInterfaceLuidToNameW(const void *luid, WCHAR *name, SIZE_T len)
{
    (void)luid;
    if (name && len)
        name[0] = 0;
    return ERROR_INVALID_PARAMETER;
}

/* ConvertInterfaceNameToLuidW, ConvertInterfaceLuidToIndex, ConvertInterfaceLuidToGuid (Vista's iphlpapi, Qt 5's
   network module): no LUID known (as above), Windows' answers for a name or LUID it does not have */
DWORD WINAPI notext_ConvertInterfaceNameToLuidW(const WCHAR *name, void *luid)
{
    if (!name || !luid)
        return ERROR_INVALID_PARAMETER;
    memset(luid, 0, 8);
    return ERROR_INVALID_NAME;
}
DWORD WINAPI notext_ConvertInterfaceLuidToIndex(const void *luid, ULONG *index)
{
    if (!luid || !index)
        return ERROR_INVALID_PARAMETER;
    *index = 0;
    return ERROR_FILE_NOT_FOUND;
}
DWORD WINAPI notext_ConvertInterfaceLuidToGuid(const void *luid, GUID *guid)
{
    if (!luid || !guid)
        return ERROR_INVALID_PARAMETER;
    memset(guid, 0, sizeof *guid);
    return ERROR_FILE_NOT_FOUND;
}

/* ConvertInterfaceIndexToLuid (Vista's iphlpapi): no LUID known (as above): Windows' answer for an index it does
   not have (Node's libuv, 0195) */
DWORD WINAPI notext_ConvertInterfaceIndexToLuid(ULONG index, void *luid)
{
    (void)index;
    if (!luid)
        return ERROR_INVALID_PARAMETER;
    memset(luid, 0, 8);
    return ERROR_FILE_NOT_FOUND;
}

/* EventRegister, EventUnregister, EventWriteTransfer (Vista's ETW, advapi32): NOT has no event tracing, as a
   Windows with no trace session listening: a provider registered (a handle of its own, never enabled, its
   callback never called), events written to no one (Node, 0195) */
typedef ULONGLONG notext_reghandle;
ULONG WINAPI notext_EventRegister(const GUID *id, void *cb, void *ctx, notext_reghandle *h)
{
    static LONG n;
    (void)cb, (void)ctx;
    if (!id || !h)
        return ERROR_INVALID_PARAMETER;
    *h = 0x4E4F540000000000ull | (ULONG)InterlockedIncrement(&n);   /* ("NOT", a count) */
    return ERROR_SUCCESS;
}
ULONG WINAPI notext_EventUnregister(notext_reghandle h) { (void)h; return ERROR_SUCCESS; }
ULONG WINAPI notext_EventWriteTransfer(notext_reghandle h, const void *desc, const GUID *act, const GUID *rel,
                                       ULONG n, void *data)
{
    (void)h, (void)desc, (void)act, (void)rel, (void)n, (void)data;
    return ERROR_SUCCESS;
}

/* ResolveLocaleName (Windows 7's kernel32): the closest locale this system has: the name itself when valid, else
   its language's default (the part before the first '-'), the user's own for NULL; 0 when none (Node's ICU,
   0195). Through ReactOS's own LocaleNameToLCID and LCIDToLocaleName */
int WINAPI notext_ResolveLocaleName(const WCHAR *name, WCHAR *out, int len)
{
    WCHAR buf[LOCALE_NAME_MAX_LENGTH];
    LCID id;
    /* (looked up when called: the live CD's kernel32 has neither, and an import of them kept notext.dll from
       loading there, every program that needs it with it) */
    LCID (WINAPI *LocaleNameToLCID)(LPCWSTR, DWORD) = (void *)late("kernel32.dll", "LocaleNameToLCID");
    int (WINAPI *LCIDToLocaleName)(LCID, LPWSTR, int, DWORD) = (void *)late("kernel32.dll", "LCIDToLocaleName");
    if (!LocaleNameToLCID)
        LocaleNameToLCID = (void *)late("kernel32_vista.dll", "LocaleNameToLCID");
    if (!LCIDToLocaleName)
        LCIDToLocaleName = (void *)late("kernel32_vista.dll", "LCIDToLocaleName");
    if (!LocaleNameToLCID || !LCIDToLocaleName) {
        SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
        return 0;
    }
    if (!name)
        id = GetUserDefaultLCID();
    else if (!(id = LocaleNameToLCID(name, 0))) {
        int i = 0;
        for (; name[i] && name[i] != L'-' && name[i] != L'_' && i < LOCALE_NAME_MAX_LENGTH - 1; i++)
            buf[i] = name[i];
        buf[i] = 0;
        id = i ? LocaleNameToLCID(buf, 0) : 0;
    }
    int n = id ? LCIDToLocaleName(id, buf, LOCALE_NAME_MAX_LENGTH, 0) : 0;
    if (!n) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (!out)
        return n;
    if (len < n) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    memcpy(out, buf, (size_t)n * sizeof *out);
    return n;
}

/* SHGetKnownFolderPath (Vista): the known folders that have a CSIDL, through SHGetFolderPathW; the path in
   CoTaskMemAlloc's memory, as Windows gives it */
HRESULT WINAPI notext_SHGetKnownFolderPath(const GUID *id, DWORD flags, HANDLE token, PWSTR *out)
{
    static const struct { DWORD d1; WORD d2, d3; BYTE d4[8]; int csidl; } kf[] = {
        { 0x3EB685DB, 0x65F9, 0x4CF6, { 0xA0, 0x3A, 0xE3, 0xEF, 0x65, 0x72, 0x9F, 0x3D }, 0x1a },  /* RoamingAppData */
        { 0xF1B32785, 0x6FBA, 0x4FCF, { 0x9D, 0x55, 0x7B, 0x8E, 0x7F, 0x15, 0x70, 0x91 }, 0x1c },  /* LocalAppData */
        { 0xFDD39AD0, 0x238F, 0x46AF, { 0xAD, 0xB4, 0x6C, 0x85, 0x48, 0x03, 0x69, 0xC7 }, 0x05 },  /* Documents */
        { 0xB4BFCC3A, 0xDB2C, 0x424C, { 0xB0, 0x29, 0x7F, 0xE9, 0x9A, 0x87, 0xC6, 0x41 }, 0x10 },  /* Desktop */
        { 0x5E6C858F, 0x0E22, 0x4760, { 0x9A, 0xFE, 0xEA, 0x33, 0x17, 0xB6, 0x71, 0x73 }, 0x28 },  /* Profile */
        { 0x62AB5D82, 0xFDC1, 0x4DC3, { 0xA9, 0xDD, 0x07, 0x0D, 0x1D, 0x49, 0x5D, 0x97 }, 0x23 },  /* ProgramData */
        { 0x905E63B6, 0xC1BF, 0x494E, { 0xB2, 0x9C, 0x65, 0xB7, 0x32, 0xD3, 0xD2, 0x1A }, 0x26 },  /* ProgramFiles */
        { 0xFD228CB7, 0xAE11, 0x4AE3, { 0x86, 0x4C, 0x16, 0xF3, 0x91, 0x0A, 0xB8, 0xFE }, 0x14 },  /* Fonts */
        { 0xF38BF404, 0x1D43, 0x42F2, { 0x93, 0x05, 0x67, 0xDE, 0x0B, 0x28, 0xFC, 0x23 }, 0x24 },  /* Windows */
        { 0x1AC14E77, 0x02E7, 0x4E5D, { 0xB7, 0x44, 0x2E, 0xB1, 0xAE, 0x51, 0x98, 0xB7 }, 0x25 },  /* System */
    };
    HRESULT (WINAPI *get)(HWND, int, HANDLE, DWORD, LPWSTR) = (void *)late("shell32.dll", "SHGetFolderPathW");
    void *(WINAPI *alloc)(SIZE_T) = (void *)late("ole32.dll", "CoTaskMemAlloc");
    if (!out)
        return E_INVALIDARG;
    *out = 0;
    for (unsigned i = 0; i < sizeof kf / sizeof kf[0]; i++)
        if (id && id->Data1 == kf[i].d1 && id->Data2 == kf[i].d2 && id->Data3 == kf[i].d3 && !memcmp(id->Data4, kf[i].d4, 8)) {
            WCHAR p[MAX_PATH];
            if (!get || !alloc)
                return E_FAIL;
            HRESULT h = get(0, kf[i].csidl | (flags & 0x8000 /* KF_FLAG_CREATE */ ? 0x8000 /* CSIDL_FLAG_CREATE */ : 0), token, 0, p);
            if (FAILED(h))
                return h;
            SIZE_T n = (lstrlenW(p) + 1) * sizeof(WCHAR);
            if (!(*out = alloc(n)))
                return E_OUTOFMEMORY;
            memcpy(*out, p, n);
            return S_OK;
        }
    return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);   /* (as Windows says for a folder it has not got) */
}

/* shell32's Windows 7 taskbar identity and property stores: no taskbar here, no property system */
HRESULT WINAPI notext_SetCurrentProcessExplicitAppUserModelID(PCWSTR id) { (void)id; return S_OK; }
HRESULT WINAPI notext_SHGetPropertyStoreFromParsingName(PCWSTR path, void *bc, int flags, REFIID iid, void **out)
{
    (void)path; (void)bc; (void)flags; (void)iid;
    if (out)
        *out = 0;
    return E_NOTIMPL;
}

/* user32's per-monitor DPI (Windows 10): one DPI here, the system's: the plain calls */
BOOL WINAPI notext_AdjustWindowRectExForDpi(RECT *r, DWORD style, BOOL menu, DWORD exstyle, UINT dpi)
{
    BOOL (WINAPI *f)(RECT *, DWORD, BOOL, DWORD) = (void *)late("user32.dll", "AdjustWindowRectEx");
    (void)dpi;
    return f ? f(r, style, menu, exstyle) : FALSE;
}
int WINAPI notext_GetSystemMetricsForDpi(int i, UINT dpi)
{
    int (WINAPI *f)(int) = (void *)late("user32.dll", "GetSystemMetrics");
    (void)dpi;
    return f ? f(i) : 0;
}
BOOL WINAPI notext_SystemParametersInfoForDpi(UINT action, UINT param, void *pv, UINT winini, UINT dpi)
{                                       /* (Windows 10's: one DPI, as above; Notepad3's) */
    BOOL (WINAPI *f)(UINT, UINT, void *, UINT) = (void *)late("user32.dll", "SystemParametersInfoW");
    (void)dpi;
    return f ? f(action, param, pv, winini) : FALSE;
}

/* Notepad3's other Vista-to-10 imports ReactOS lacks (as Windows answers where it has nothing to do) */
BOOL WINAPI notext_SetProcessPreferredUILanguages(DWORD flags, PCZZWSTR langs, ULONG *n)
{                                       /* (NOT's resources: one language; the list taken, nothing to change) */
    (void)flags; (void)langs;
    if (n)
        *n = 0;
    return TRUE;
}
HRESULT WINAPI notext_SHGetPropertyStoreForWindow(HWND w, REFIID iid, void **out)
{                                       /* (a window's shell properties, its taskbar AppID: none, as above) */
    (void)w; (void)iid;
    if (out)
        *out = 0;
    return E_NOTIMPL;
}
HRESULT WINAPI notext_StrFormatByteSizeEx(ULONGLONG n, int flags, WCHAR *buf, UINT len)
{                                       /* (Vista's: StrFormatByteSizeW's, rounding as it does) */
    WCHAR *(WINAPI *f)(LONGLONG, WCHAR *, UINT) = (void *)late("shlwapi.dll", "StrFormatByteSizeW");
    (void)flags;
    if (!buf || !len)
        return E_INVALIDARG;
    return f && f((LONGLONG)n, buf, len) ? S_OK : E_FAIL;
}
/* Qt 5's Windows 7 imports ReactOS lacks (DB Browser for SQLite): Windows' answers where it has nothing to do */
BOOL WINAPI notext_ChangeWindowMessageFilterEx(HWND w, UINT msg, DWORD action, void *info)
{                                       /* (no integrity levels between windows here: every message gets through) */
    (void)w; (void)msg; (void)action; (void)info;
    return TRUE;
}
BOOL WINAPI notext_IsTouchWindow(HWND w, ULONG *flags)   /* (no touch input: never registered) */
{
    (void)w;
    if (flags)
        *flags = 0;
    return FALSE;
}
HRESULT WINAPI notext_Shell_NotifyIconGetRect(const void *id, RECT *r)   /* (no notification area icon found) */
{
    (void)id;
    if (r)
        memset(r, 0, sizeof *r);
    return E_FAIL;
}
HRESULT WINAPI notext_SHGetStockIconInfo(int id, UINT flags, void *info)   /* (no stock icons: the caller's own) */
{
    (void)id; (void)flags; (void)info;
    return E_NOTIMPL;
}
HRESULT WINAPI notext_SetWindowThemeAttribute(HWND w, int type, void *attr, DWORD size)
{                                       /* (a window's caption theming: ReactOS's classic frame either way) */
    (void)w; (void)type; (void)attr; (void)size;
    return S_OK;
}
BOOL WINAPI notext_AddClipboardFormatListener(HWND w) { (void)w; return TRUE; }   /* (accepted: no WM_CLIPBOARDUPDATE sent) */
BOOL WINAPI notext_RemoveClipboardFormatListener(HWND w) { (void)w; return TRUE; }
BOOL WINAPI notext_SetWindowCompositionAttribute(HWND w, void *data)
{                                       /* (undocumented, Windows 10's blur and dark frame: no compositor here) */
    (void)w; (void)data;
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

/* touch input (Windows 7): no touch screen; a window registered for it gets none */
BOOL WINAPI notext_RegisterTouchWindow(HWND w, ULONG flags) { (void)w; (void)flags; return TRUE; }
BOOL WINAPI notext_UnregisterTouchWindow(HWND w) { (void)w; return TRUE; }
BOOL WINAPI notext_GetTouchInputInfo(HANDLE h, UINT n, void *in, int size)
{
    (void)h; (void)n; (void)in; (void)size;
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
}
BOOL WINAPI notext_CloseTouchInputHandle(HANDLE h) { (void)h; return TRUE; }

/* the display-configuration calls (Windows 7): not supported, which their callers take for "ask GDI instead" */
LONG WINAPI notext_GetDisplayConfigBufferSizes(UINT32 flags, UINT32 *np, UINT32 *nm)
{
    (void)flags;
    if (np) *np = 0;
    if (nm) *nm = 0;
    return ERROR_NOT_SUPPORTED;
}
LONG WINAPI notext_QueryDisplayConfig(UINT32 flags, UINT32 *np, void *p, UINT32 *nm, void *m, void *topo)
{
    (void)flags; (void)np; (void)p; (void)nm; (void)m; (void)topo;
    return ERROR_NOT_SUPPORTED;
}
LONG WINAPI notext_DisplayConfigGetDeviceInfo(void *req) { (void)req; return ERROR_NOT_SUPPORTED; }

/* a window kept off screen captures (Windows 7): nothing captures here */
BOOL WINAPI notext_SetWindowDisplayAffinity(HWND w, DWORD a) { (void)w; (void)a; return TRUE; }

/* power-setting notifications (Vista): accepted, none sent (NOT has no power events for programs) */
HANDLE WINAPI notext_RegisterPowerSettingNotification(HANDLE to, const GUID *g, DWORD flags)
{
    (void)to; (void)g; (void)flags;
    return (HANDLE)(ULONG_PTR)0x4e4f5404;
}
BOOL WINAPI notext_UnregisterPowerSettingNotification(HANDLE h) { (void)h; return TRUE; }

/* BCryptDeriveKeyPBKDF2 (Windows 7): ReactOS's bcrypt has no PBKDF2; its callers are told so */
LONG WINAPI notext_BCryptDeriveKeyPBKDF2(void *alg, PUCHAR pw, ULONG npw, PUCHAR salt, ULONG nsalt, ULONGLONG iter,
                                          PUCHAR key, ULONG nkey, ULONG flags)
{
    (void)alg; (void)pw; (void)npw; (void)salt; (void)nsalt; (void)iter; (void)key; (void)nkey; (void)flags;
    return (LONG)0xC00000BB;   /* STATUS_NOT_SUPPORTED */
}

#ifdef _WIN64                           /* (from here on the 64-bit DLL's only: WoW64's own parts and the NT calls; the
                                           32-bit one, syswow64's, has the Win32 functions above: impfix's for a 32-bit program) */
/* a WoW64 process's KernelCallbackTable (0203): NOT's callbacks into user32 come to the 64-bit ntdll's
   KiUserCallbackDispatcher, which calls the PEB's table; there is no 64-bit user32 there, so each entry hands its
   callback, as it is (NOT made its arguments i386's), to wow64.dll's Wow64KiUserCallbackDispatcher: the 32-bit
   user32's own entry runs; its NtCallbackReturn comes back here, and goes on to NOT */
typedef LONG (WINAPI *notext_wowcb_fn)(ULONG id, void *args, ULONG len, void **ret, ULONG *ret_len);
NTSYSAPI LONG NTAPI NtCallbackReturn(void *result, ULONG len, LONG status);

static LONG notext_wow_callback(ULONG id, void *args, ULONG len)
{
    static notext_wowcb_fn f;
    if (!f) {
        HMODULE w = GetModuleHandleA("wow64.dll");
        f = w ? (notext_wowcb_fn)(void *)GetProcAddress(w, "Wow64KiUserCallbackDispatcher") : 0;
    }
    void *ret = 0;
    ULONG rl = 0;
    LONG st = f ? f(id, args, len, &ret, &rl) : (LONG)0xC0000002L;
    return NtCallbackReturn(ret, rl, st);
}
#define NOTEXT_CB(n) static LONG WINAPI notext_cb##n(void *a, ULONG l) { return notext_wow_callback(n, a, l); }
#define NOTEXT_CB8(n) NOTEXT_CB(n##0) NOTEXT_CB(n##1) NOTEXT_CB(n##2) NOTEXT_CB(n##3) NOTEXT_CB(n##4) NOTEXT_CB(n##5) \
    NOTEXT_CB(n##6) NOTEXT_CB(n##7)
NOTEXT_CB8(0) NOTEXT_CB8(1) NOTEXT_CB8(2) NOTEXT_CB8(3) NOTEXT_CB8(4) NOTEXT_CB8(5) NOTEXT_CB8(6) NOTEXT_CB8(7)
#define NOTEXT_CBP8(n) notext_cb##n##0, notext_cb##n##1, notext_cb##n##2, notext_cb##n##3, notext_cb##n##4, \
    notext_cb##n##5, notext_cb##n##6, notext_cb##n##7
static void *const notext_wow_cbs[64] = { NOTEXT_CBP8(0), NOTEXT_CBP8(1), NOTEXT_CBP8(2), NOTEXT_CBP8(3), NOTEXT_CBP8(4),
                                          NOTEXT_CBP8(5), NOTEXT_CBP8(6), NOTEXT_CBP8(7) };

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID r)
{
    (void)r;
    if (why == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(h);
        unsigned char *teb = (unsigned char *)NtCurrentTeb();
        if (*(ULONG *)(teb + 0x180C))   /* (WowTebOffset: a WoW64 process) */
            *(void *const **)(*(unsigned char **)(teb + 0x60) + 0x58) = notext_wow_cbs;   /* PEB's KernelCallbackTable */
    }
    return TRUE;
}

/* ---- for Wine 11's wow64.dll and wow64cpu.dll (0200): the ntdll exports they import that ReactOS's lacks ---- */

#define NOTEXT_STATUS_NOT_IMPLEMENTED ((NTSTATUS)0xC0000002L)

/* NT calls ReactOS's ntdll has no stub for. NOT serves four of them, at its own numbers past ReactOS's table
   (not/sysfuncs.lst: 297-300); the others answer STATUS_NOT_IMPLEMENTED until a 32-bit program needs them */
#define NOTEXT_SYSCALL(name, nr) \
    __asm__(".globl notext_" #name "\n\t" "notext_" #name ":\n\t" "movq %rcx, %r10\n\t" "movl $" #nr ", %eax\n\t" \
            "syscall\n\t" "ret\n\t");
NOTEXT_SYSCALL(NtGetNextProcess, 297)
NOTEXT_SYSCALL(NtGetNextThread, 298)
NOTEXT_SYSCALL(NtInitializeNlsFiles, 299)
NOTEXT_SYSCALL(NtGetNlsSectionPtr, 300)
NOTEXT_SYSCALL(NtWow64Call, 301)   /* (NOT's own: a 32-bit program's calls Wine has no thunk for, nt_csr.c; no export) */
NTSTATUS WINAPI notext_NtWow64Call(ULONG kind, UINT *args);

NTSTATUS WINAPI notext_NtNotImplemented(void) { return NOTEXT_STATUS_NOT_IMPLEMENTED; }

BOOLEAN WINAPI notext_RtlIsProcessorFeaturePresent(ULONG feature) { return IsProcessorFeaturePresent(feature) != 0; }

BOOLEAN WINAPI notext_RtlIsCurrentProcess(HANDLE h)
{
    return h == GetCurrentProcess() || GetProcessId(h) == GetCurrentProcessId();
}

void WINAPI notext_RtlExitUserProcess(NTSTATUS st) { ExitProcess((UINT)st); }

/* RtlCreateProcessParametersEx: ReactOS's RtlCreateProcessParameters, then normalized if asked (flags bit 0, as
   Windows' RTL_USER_PROCESS_PARAMETERS_NORMALIZED) */
NTSTATUS NTAPI RtlCreateProcessParameters(PVOID *, PUNICODE_STRING, PUNICODE_STRING, PUNICODE_STRING, PUNICODE_STRING,
                                          PVOID, PUNICODE_STRING, PUNICODE_STRING, PUNICODE_STRING, PUNICODE_STRING);
PVOID NTAPI RtlNormalizeProcessParams(PVOID);
NTSTATUS WINAPI notext_RtlCreateProcessParametersEx(PVOID *pp, PUNICODE_STRING image, PUNICODE_STRING dllpath,
                                                    PUNICODE_STRING curdir, PUNICODE_STRING cmdline, PVOID env,
                                                    PUNICODE_STRING title, PUNICODE_STRING desktop,
                                                    PUNICODE_STRING shell, PUNICODE_STRING runtime, ULONG flags)
{
    NTSTATUS st = RtlCreateProcessParameters(pp, image, dllpath, curdir, cmdline, env, title, desktop, shell, runtime);
    if (!st && (flags & 1))
        RtlNormalizeProcessParams(*pp);
    return st;
}

/* WoW64's own: the machines (current 0 for a 64-bit process, i386 for a WoW64 one; native AMD64), the 32-bit
   context of the calling thread's selectors only so far (Rainyday's GDT, as Windows': CS 0x23, SS 0x2B) */
NTSTATUS WINAPI notext_RtlWow64GetProcessMachines(HANDLE process, USHORT *current, USHORT *native)
{
    ULONG_PTR wow = 0;
    NTSTATUS st = NtQueryInformationProcess(process, ProcessWow64Information, &wow, sizeof wow, 0);
    if (st)
        return st;
    if (current)
        *current = wow ? IMAGE_FILE_MACHINE_I386 : IMAGE_FILE_MACHINE_UNKNOWN;
    if (native)
        *native = IMAGE_FILE_MACHINE_AMD64;
    return 0;
}

/* a WoW64 thread's 32-bit registers: its CPU area (TEB TlsSlots[1]: USHORT Flags, Machine; the I386_CONTEXT at +4,
   as peload and nt_thread.c fill it, Wine's RtlWow64GetCpuAreaInfo's layout); this thread's only for now (0200).
   The parts by WOW64_CONTEXT's flags: control 0xB4..0xCC, integer 0x9C..0xB4, segments 0x8C..0x9C,
   floating point 0x1C..0x8C, debug 0x04..0x1C, extended 0xCC..0x2CC */
static const struct { ULONG flag, at, end; } wow_ctx_parts[] = {
    { 0x01, 0xB4, 0xCC }, { 0x02, 0x9C, 0xB4 }, { 0x04, 0x8C, 0x9C }, { 0x08, 0x1C, 0x8C }, { 0x10, 0x04, 0x1C },
    { 0x20, 0xCC, 0x2CC },
};

static BYTE *wow_cpu_context(HANDLE thread)
{
    if (thread != GetCurrentThread() && GetThreadId(thread) != GetCurrentThreadId())
        return 0;
    BYTE *cpu = ((void **)((BYTE *)NtCurrentTeb() + 0x1480))[1];   /* (TlsSlots[WOW64_TLS_CPURESERVED]) */
    return cpu && *(USHORT *)(cpu + 2) == IMAGE_FILE_MACHINE_I386 ? cpu + 4 : 0;
}

static NTSTATUS wow_ctx_copy(HANDLE thread, BYTE *c, int set)
{
    BYTE *cpu = wow_cpu_context(thread);
    if (!cpu)
        return NOTEXT_STATUS_NOT_IMPLEMENTED;
    ULONG fl = *(ULONG *)c;
    for (unsigned i = 0; i < sizeof wow_ctx_parts / sizeof *wow_ctx_parts; i++)
        if (fl & wow_ctx_parts[i].flag) {
            ULONG at = wow_ctx_parts[i].at, n = wow_ctx_parts[i].end - at;
            memcpy(set ? cpu + at : c + at, set ? c + at : cpu + at, n);
        }
    return 0;
}

NTSTATUS WINAPI notext_RtlWow64GetThreadContext(HANDLE thread, WOW64_CONTEXT *c)
{
    return wow_ctx_copy(thread, (BYTE *)c, 0);
}

NTSTATUS WINAPI notext_RtlWow64SetThreadContext(HANDLE thread, const WOW64_CONTEXT *c)
{
    NTSTATUS st = wow_ctx_copy(thread, (BYTE *)c, 1);
    if (!st)                            /* (WOW64_CPURESERVED_FLAG_RESET_STATE: wow64cpu's way back to 32-bit code
                                           then restores every register, as Wine's ntdll has it; else only some) */
        *(USHORT *)(wow_cpu_context(thread) - 4) |= 1;
    return st;
}

/* the cross-process work lists (an emulator's, ARM64EC): none here */
PVOID WINAPI notext_RtlWow64PopAllCrossProcessWorkFromWorkList(PVOID list, BOOLEAN *flush)
{
    (void)list;
    if (flush)
        *flush = FALSE;
    return 0;
}
PVOID WINAPI notext_RtlWow64PopCrossProcessWorkFromFreeList(PVOID list) { (void)list; return 0; }
BOOLEAN WINAPI notext_RtlWow64PushCrossProcessWorkOntoFreeList(PVOID list, PVOID e) { (void)list, (void)e; return FALSE; }
BOOLEAN WINAPI notext_RtlWow64PushCrossProcessWorkOntoWorkList(PVOID list, PVOID e, PVOID *unused)
{
    (void)list, (void)e, (void)unused;
    return FALSE;
}
void WINAPI notext_RtlOpenCrossProcessEmulatorWorkConnection(HANDLE process, HANDLE *section, PVOID *addr)
{
    (void)process;
    *section = 0;
    *addr = 0;
}

/* the extended context: a CONTEXT (i386's or x64's) and a CONTEXT_EX after it, as Wine's ntdll makes them; XSTATE
   not offered (callers fall back to the plain CONTEXT). Wine's wow64 sizes a 32-bit exception's frame with the
   length and takes it as given: unset, the frame went over the program's own stack (its SEH registration) */
static int ctx_params(ULONG flags, ULONG *size, ULONG *align, ULONG *flags_at)
{
    if ((flags & 0x10000) && !(flags & 0x100000))       /* CONTEXT_i386 */
        *size = 0x2CC, *align = 3, *flags_at = 0;
    else if ((flags & 0x100000) && !(flags & 0x10000))  /* CONTEXT_AMD64 */
        *size = 0x4D0, *align = 15, *flags_at = 0x30;
    else
        return 0;
    return !(flags & 0x40);             /* (CONTEXT_XSTATE: not offered) */
}

NTSTATUS WINAPI notext_RtlGetExtendedContextLength(ULONG flags, ULONG *len)
{
    ULONG size, align, at;
    if (!ctx_params(flags, &size, &align, &at))
        return NOTEXT_STATUS_NOT_SUPPORTED;
    *len = size + 0x18 + align;         /* (CONTEXT_EX: three CONTEXT_CHUNKs) */
    return 0;
}

NTSTATUS WINAPI notext_RtlInitializeExtendedContext(PVOID c, ULONG flags, PVOID *cex)
{
    ULONG size, align, at;
    if (!ctx_params(flags, &size, &align, &at))
        return NOTEXT_STATUS_NOT_SUPPORTED;
    BYTE *ctx = (BYTE *)(((ULONG_PTR)c + align) & ~(ULONG_PTR)align);
    *(ULONG *)(ctx + at) = flags;
    LONG *ex = (LONG *)(ctx + size);    /* All, Legacy, XState: Offset, Length each */
    ex[0] = ex[2] = -(LONG)size;
    ex[1] = (LONG)(size + 0x18), ex[3] = (LONG)size;
    ex[4] = 25, ex[5] = 0;              /* (XState: none, Wine's 25 as Windows') */
    if (cex)
        *cex = ex;
    return 0;
}
ULONG WINAPI notext_RtlCopyExtendedContext(PVOID dst, ULONG flags, PVOID src) { (void)dst, (void)flags, (void)src; return NOTEXT_STATUS_NOT_SUPPORTED; }

/* Wine's debug channel output (its PE DLLs import it from Wine's ntdll): no header, so the macros print nothing */
int __cdecl notext___wine_dbg_header(int cls, void *channel, const char *function)
{
    (void)cls, (void)channel, (void)function;
    return -1;
}
int __cdecl notext___wine_dbg_output(const char *s) { return s ? (int)strlen(s) : 0; }

/* Wow64SystemServiceEx(num, args), every import of it (wow64cpu.dll's: a 32-bit program's NT call) sent here
   (0200): ReactOS's i386 ntdll numbers its calls in ReactOS's order; Wine's wow64.dll indexes its own table.
   The number is mapped by name (not/drv/wow64map.h, tools/mkwow64map.py), then Wine's runs. win32k's (table 1):
   ours, not written yet */
#include "wow64map.h"
#define NOTEXT_STATUS_INVALID_SYSTEM_SERVICE ((NTSTATUS)0xC000001CL)
typedef NTSTATUS (WINAPI *notext_svc_fn)(UINT, UINT *);
/* (WoW64's file redirection, 0200: Wine's wow64 sends \??\C:\windows\system32\... to syswow64, the path
   spelled so. NOT's system root is C:\ReactOS, which a 32-bit ntdll and kernel32 name their system32 by: such a
   path is spelled as Wine's first, and Wine's rules (its exceptions: drivers\etc, spool, ...) then hold. The
   new name: on the 32-bit stack, below the caller's arguments (nothing of the caller's lives there during the
   call; an APC comes after it); the OBJECT_ATTRIBUTES32 copied there too, the arguments copied with it pointing
   at the copy. A name with a root directory: as it is) */
static NTSTATUS notext_wow64_redirect(notext_svc_fn real, UINT svc, UINT *args, int oa_arg, int nargs)
{
    static const WCHAR ros[] = L"\\??\\C:\\ReactOS\\system32", win[] = L"\\??\\C:\\windows\\system32";
    const ULONG pl = sizeof ros / sizeof *ros - 1;
    ULONG *oa = (ULONG *)(ULONG_PTR)args[oa_arg];       /* OBJECT_ATTRIBUTES32: Length, RootDirectory, ObjectName, ... */
    USHORT *us = oa && !oa[1] ? (USHORT *)(ULONG_PTR)oa[2] : 0;
    WCHAR *name = us ? (WCHAR *)(ULONG_PTR)*(ULONG *)(us + 2) : 0;
    ULONG len = us ? us[0] / 2u : 0;
    if (!name || len < pl || _wcsnicmp(name, ros, pl) || (len > pl && name[pl] != '\\') || len > 0x200)
        return real(svc, args);
    BYTE *at = (BYTE *)(((ULONG_PTR)args - 0x800) & ~(ULONG_PTR)7);
    ULONG *oa2 = (ULONG *)at;
    USHORT *us2 = (USHORT *)(at + 0x20);
    WCHAR *n2 = (WCHAR *)(at + 0x30);
    memcpy(oa2, oa, 0x18);
    memcpy(n2, win, sizeof win - sizeof *win);
    memcpy(n2 + pl, name + pl, (len - pl) * sizeof *name);
    us2[0] = (USHORT)(len * 2), us2[1] = (USHORT)(len * 2);
    *(ULONG *)(us2 + 2) = (ULONG)(ULONG_PTR)n2;
    oa2[2] = (ULONG)(ULONG_PTR)us2;
    UINT a[12];
    memcpy(a, args, nargs * sizeof *a);
    a[oa_arg] = (UINT)(ULONG_PTR)oa2;
    return real(svc, a);
}

NTSTATUS WINAPI notext_Wow64SystemServiceEx(UINT num, UINT *args)
{
    static notext_svc_fn real;
    if (!real) {
        HMODULE w = GetModuleHandleA("wow64.dll");
        real = w ? (notext_svc_fn)(void *)GetProcAddress(w, "Wow64SystemServiceEx") : 0;
        if (!real)
            return NOTEXT_STATUS_NOT_IMPLEMENTED;
    }
    UINT table = num >> 12 & 3, id = num & 0xFFF;
    if (table == 0)                     /* (LPC, which Wine's thunks leave out: NOT's CSR calls, in i386's layouts) */
        switch (id) {
        case 33: return notext_NtWow64Call(1, args);     /* NtConnectPort */
        case 218: return notext_NtWow64Call(2, args);    /* NtSecureConnectPort */
        case 208: return notext_NtWow64Call(3, args);    /* NtRequestWaitReplyPort */
        case 195: return notext_NtWow64Call(4, args);    /* NtRegisterThreadTerminatePort */
        case 55: return notext_NtWow64Call(5, args);     /* NtCreateThread (Wine's: a stub) */
        case 50: return notext_NtWow64Call(7, args);     /* NtCreateProcessEx (Wine 11's: a SYSCALL_STUB) */
        case 48: return notext_NtWow64Call(8, args);     /* NtCreatePort: an LPC server's calls (Wine's: stubs; 0219) */
        case 58: return notext_NtWow64Call(9, args);     /* NtCreateWaitablePort */
        case 100: return notext_NtWow64Call(10, args);   /* NtListenPort */
        case 0: return notext_NtWow64Call(11, args);     /* NtAcceptConnectPort */
        case 31: return notext_NtWow64Call(12, args);    /* NtCompleteConnectPort */
        case 202: return notext_NtWow64Call(13, args);   /* NtReplyPort */
        case 203: return notext_NtWow64Call(14, args);   /* NtReplyWaitReceivePort */
        case 204: return notext_NtWow64Call(15, args);   /* NtReplyWaitReceivePortEx */
        case 207: return notext_NtWow64Call(16, args);   /* NtRequestPort */
        }
    if (table == 1)                     /* (win32k's: NOT's, ReactOS's i386 numbers: not/w32ksvc32.lst) */
        return notext_NtWow64Call(6 | id << 8, args);
    if (table != 0 || id >= WOW64MAP_N || wow64map[id] == 0xFFFF)
        return NOTEXT_STATUS_INVALID_SYSTEM_SERVICE;
    if (id == 161 && args[1] == 0x17) { /* NtQueryInformationProcess(ProcessDeviceMap): Wine's wow64 has no case for it
                                           (its kernelbase asks mountmgr), ReactOS's kernel32 asks it for GetLogicalDrives:
                                           the Query part (DriveMap, DriveType[32]) the same 36 bytes in both (0226) */
        BYTE b[36];
        ULONG got = 0;
        if (args[3] != 36)
            return 0xC0000004;          /* STATUS_INFO_LENGTH_MISMATCH */
        NTSTATUS st = NtQueryInformationProcess((HANDLE)(LONG_PTR)(LONG)args[0], 0x17, b, 36, &got);
        if (st >= 0) {
            memcpy((void *)(ULONG_PTR)args[2], b, 36);
            if (args[4])
                *(ULONG *)(ULONG_PTR)args[4] = got;
        }
        return st;
    }
    switch (id) {                       /* (the file calls that name a path: system32's redirected, above) */
    case 39: return notext_wow64_redirect(real, wow64map[id], args, 2, 11);    /* NtCreateFile */
    case 122: return notext_wow64_redirect(real, wow64map[id], args, 2, 6);    /* NtOpenFile */
    case 145: case 156: return notext_wow64_redirect(real, wow64map[id], args, 0, 2);  /* NtQuery(Full)AttributesFile */
    case 65: return notext_wow64_redirect(real, wow64map[id], args, 0, 1);     /* NtDeleteFile */
    }
    return real(wow64map[id], args);
}
#endif

/* ---- Firefox's (153 ESR) Windows 8 to 10 calls ReactOS has not got ---- */
/* the process mitigation policies: none in force (Get: all off), none to set (taken) */
BOOL WINAPI notext_GetProcessMitigationPolicy(HANDLE p, int policy, PVOID buf, SIZE_T len)
{
    (void)p; (void)policy;
    if (!buf) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    memset(buf, 0, len);
    return TRUE;
}
BOOL WINAPI notext_SetProcessMitigationPolicy(int policy, PVOID buf, SIZE_T len) { (void)policy; (void)buf; (void)len; return TRUE; }
/* SetDefaultDllDirectories: the loader's search order as it is (a program's own folder, then system32) */
BOOL WINAPI notext_SetDefaultDllDirectories(DWORD fl) { (void)fl; return TRUE; }
/* SetThreadInformation (a thread's memory priority, power throttling): hints, taken */
BOOL WINAPI notext_SetThreadInformation(HANDLE t, int cls, PVOID info, DWORD size) { (void)t; (void)cls; (void)info; (void)size; return TRUE; }
/* Windows Error Reporting's runtime exception modules: no WER, registered as if */
HRESULT WINAPI notext_WerRegisterRuntimeExceptionModule(PCWSTR dll, PVOID ctx) { (void)dll; (void)ctx; return S_OK; }
HRESULT WINAPI notext_WerUnregisterRuntimeExceptionModule(PCWSTR dll, PVOID ctx) { (void)dll; (void)ctx; return S_OK; }
/* no packaged (Store) application: Windows' answers for a desktop program */
LONG WINAPI notext_GetCurrentPackageFullName(UINT32 *len, PWSTR name) { (void)name; if (len) *len = 0; return 15700; }   /* APPMODEL_ERROR_NO_PACKAGE */
LONG WINAPI notext_GetCurrentApplicationUserModelId(UINT32 *len, PWSTR id) { (void)id; if (len) *len = 0; return 15703; } /* APPMODEL_ERROR_NO_APPLICATION */
/* GetOverlappedResultEx: GetOverlappedResult with a timeout (and alertable): the event (else the handle) waited on */
BOOL WINAPI notext_GetOverlappedResultEx(HANDLE h, LPOVERLAPPED ov, LPDWORD n, DWORD ms, BOOL alertable)
{
    if (ov && ov->Internal == STATUS_PENDING) {
        if (!ms) {
            SetLastError(ERROR_IO_INCOMPLETE);
            return FALSE;
        }
        DWORD r = WaitForSingleObjectEx(ov->hEvent ? ov->hEvent : h, ms, alertable);
        if (r == WAIT_TIMEOUT || r == WAIT_IO_COMPLETION) {
            SetLastError(r);
            return FALSE;
        }
        if (r == WAIT_FAILED)
            return FALSE;
    }
    return GetOverlappedResult(h, ov, n, FALSE);
}
/* GetSystemCpuSetInformation (Windows 10's CPU sets): not supported (callers use the processor count) */
BOOL WINAPI notext_GetSystemCpuSetInformation(PVOID info, ULONG len, PULONG ret, HANDLE p, ULONG fl)
{
    (void)info; (void)len; (void)p; (void)fl;
    if (ret) *ret = 0;
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}
/* power requests (keep the display or system awake): a handle of its own (an event: CloseHandle's), set and cleared
   as if (NOT does not sleep the host) */
HANDLE WINAPI notext_PowerCreateRequest(PVOID ctx) { (void)ctx; return CreateEventW(0, TRUE, FALSE, 0); }
BOOL WINAPI notext_PowerSetRequest(HANDLE h, int type) { (void)type; return h != 0 && h != INVALID_HANDLE_VALUE; }
BOOL WINAPI notext_PowerClearRequest(HANDLE h, int type) { (void)type; return h != 0 && h != INVALID_HANDLE_VALUE; }
/* RtlQueryPerformanceCounter: QueryPerformanceCounter's */
BOOLEAN WINAPI notext_RtlQueryPerformanceCounter(LARGE_INTEGER *c) { return (BOOLEAN)QueryPerformanceCounter(c); }
/* RtlAddGrowableFunctionTable, RtlGrowFunctionTable, RtlDeleteGrowableFunctionTable (Windows 8: a JIT's unwind
   data, SpiderMonkey's): over ReactOS's RtlInstallFunctionTableCallback, a callback that looks the program's entries
   up (their addresses relative to the range's start). Refused, Firefox's InitializeJit failed and it stopped (0232) */
#ifdef _WIN64
struct notext_growtab { RUNTIME_FUNCTION *f; volatile DWORD n; DWORD max; ULONG_PTR lo; };
static PRUNTIME_FUNCTION CALLBACK notext_grow_lookup(DWORD64 pc, PVOID ctx)
{
    struct notext_growtab *g = ctx;
    DWORD64 off = pc - g->lo;
    for (DWORD i = 0, n = g->n; i < n; i++)
        if (off >= g->f[i].BeginAddress && off < g->f[i].EndAddress)
            return &g->f[i];
    return 0;
}
LONG WINAPI notext_RtlAddGrowableFunctionTable(PVOID *t, PVOID f, DWORD n, DWORD max, ULONG_PTR lo, ULONG_PTR hi)
{
    BOOLEAN (WINAPI *install)(DWORD64, DWORD64, DWORD, PGET_RUNTIME_FUNCTION_CALLBACK, PVOID, PCWSTR) =
        (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlInstallFunctionTableCallback");
    struct notext_growtab *g;
    if (t) *t = 0;
    if (!t || !f || n > max || hi <= lo || hi - lo > 0xFFFFFFFFu || !install)
        return (LONG)0xC000000Du;       /* STATUS_INVALID_PARAMETER */
    if (!(g = HeapAlloc(GetProcessHeap(), 0, sizeof *g)))
        return (LONG)0xC0000017u;       /* STATUS_NO_MEMORY */
    g->f = f; g->n = n; g->max = max; g->lo = lo;
    if (!install((DWORD64)(ULONG_PTR)g | 3, lo, (DWORD)(hi - lo), notext_grow_lookup, g, 0)) {
        HeapFree(GetProcessHeap(), 0, g);
        return (LONG)0xC0000017u;
    }
    *t = g;
    return 0;
}
void WINAPI notext_RtlGrowFunctionTable(PVOID t, DWORD n)
{
    struct notext_growtab *g = t;
    if (g && n >= g->n && n <= g->max)
        g->n = n;
}
void WINAPI notext_RtlDeleteGrowableFunctionTable(PVOID t)
{
    BOOLEAN (WINAPI *del)(PRUNTIME_FUNCTION) = (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlDeleteFunctionTable");
    if (!t)
        return;
    if (del)
        del((PRUNTIME_FUNCTION)((ULONG_PTR)t | 3));
    HeapFree(GetProcessHeap(), 0, t);
}
#else
LONG WINAPI notext_RtlAddGrowableFunctionTable(PVOID *t, PVOID f, DWORD n, DWORD max, ULONG_PTR lo, ULONG_PTR hi)
{
    (void)f; (void)n; (void)max; (void)lo; (void)hi;
    if (t) *t = 0;
    return (LONG)0xC00000BBu;           /* (x64's only) */
}
#endif
/* kernel32's that ReactOS exports as stubs (they raise when called: Firefox's xul.dll calls
   GetApplicationRestartSettings at its start, 0232): no restart registered, nothing to unregister; cycle times
   from the CPU times (as a 3 GHz clock's); a pipe's server process not known (CancelSynchronousIo: above) */
HRESULT WINAPI notext_GetApplicationRestartSettings(HANDLE p, PWSTR cmd, PDWORD size, PDWORD flags)
{
    (void)p; (void)cmd; (void)size; (void)flags;
    return (HRESULT)0x80070490u;        /* HRESULT_FROM_WIN32(ERROR_NOT_FOUND) */
}
HRESULT WINAPI notext_UnregisterApplicationRestart(void) { return S_OK; }
static ULONG64 notext_cycles(const FILETIME *k, const FILETIME *u)
{
    return ((((ULONG64)k->dwHighDateTime << 32) | k->dwLowDateTime) + (((ULONG64)u->dwHighDateTime << 32) | u->dwLowDateTime)) * 300;
}
BOOL WINAPI notext_QueryProcessCycleTime(HANDLE p, PULONG64 n)
{
    FILETIME c, e, k, u;
    if (!n || !GetProcessTimes(p, &c, &e, &k, &u))
        return FALSE;
    *n = notext_cycles(&k, &u);
    return TRUE;
}
BOOL WINAPI notext_QueryThreadCycleTime(HANDLE t, PULONG64 n)
{
    FILETIME c, e, k, u;
    if (!n || !GetThreadTimes(t, &c, &e, &k, &u))
        return FALSE;
    *n = notext_cycles(&k, &u);
    return TRUE;
}
BOOL WINAPI notext_GetNamedPipeServerProcessId(HANDLE h, PULONG id)
{
    (void)h; (void)id;
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}
/* event tracing (ETW): no consumer, so writing is done at once; its provider traits not supported */
ULONG WINAPI notext_EventWrite(ULONGLONG reg, const void *desc, ULONG n, PVOID data) { (void)reg; (void)desc; (void)n; (void)data; return 0; }
ULONG WINAPI notext_EventSetInformation(ULONGLONG reg, int cls, PVOID info, ULONG size) { (void)reg; (void)cls; (void)info; (void)size; return ERROR_NOT_SUPPORTED; }
/* RegCreateKeyTransactedW: RegCreateKeyExW, no transaction (ktmw32's are refused); RegRenameKey: not supported */
LONG WINAPI notext_RegCreateKeyTransactedW(HKEY k, LPCWSTR sub, DWORD res, LPWSTR cls, DWORD opt, REGSAM sam,
                                           const LPSECURITY_ATTRIBUTES sa, PHKEY out, LPDWORD disp, HANDLE tr, PVOID ext)
{
    (void)tr; (void)ext;
    LONG (WINAPI *f)(HKEY, LPCWSTR, DWORD, LPWSTR, DWORD, REGSAM, const LPSECURITY_ATTRIBUTES, PHKEY, LPDWORD) =
        (void *)late("advapi32.dll", "RegCreateKeyExW");
    return f ? f(k, sub, res, cls, opt, sam, sa, out, disp) : ERROR_CALL_NOT_IMPLEMENTED;
}
LONG WINAPI notext_RegRenameKey(HKEY k, LPCWSTR sub, LPCWSTR to) { (void)k; (void)sub; (void)to; return ERROR_CALL_NOT_IMPLEMENTED; }
/* WSASendMsg: WSASendTo of its buffers to its address (its control data, IP_PKTINFO's and the like, left out) */
int WSAAPI notext_WSASendMsg(SOCKET s, LPWSAMSG m, DWORD fl, LPDWORD sent, LPWSAOVERLAPPED ov,
                             LPWSAOVERLAPPED_COMPLETION_ROUTINE cr)
{
    int (WSAAPI *to)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, const struct sockaddr *, int, LPWSAOVERLAPPED,
                     LPWSAOVERLAPPED_COMPLETION_ROUTINE) = (void *)late("ws2_32.dll", "WSASendTo");
    void (WSAAPI *err)(int) = (void *)late("ws2_32.dll", "WSASetLastError");
    if (!m || !to) {
        if (err)
            err(WSAEFAULT);
        return SOCKET_ERROR;
    }
    return to(s, m->lpBuffers, m->dwBufferCount, sent, fl, m->name, m->namelen, ov, cr);
}
/* WSCGetProviderInfo (a provider's LSP category): none */
int WSAAPI notext_WSCGetProviderInfo(LPGUID id, int type, PBYTE info, size_t *size, DWORD fl, LPINT err)
{
    (void)id; (void)type; (void)info; (void)size; (void)fl;
    if (err) *err = WSAEINVAL;
    return SOCKET_ERROR;
}
/* CM_Register_Notification (Windows 8's device arrival and removal callbacks, Firefox's audio and gamepad
   devices): not supported (CR_CALL_NOT_IMPLEMENTED: callers then poll or go without); unregistering: done */
DWORD WINAPI notext_CM_Register_Notification(PVOID filter, PVOID ctx, PVOID cb, PVOID *out)
{
    (void)filter; (void)ctx; (void)cb;
    if (out) *out = 0;
    return 0x34;                        /* CR_CALL_NOT_IMPLEMENTED */
}
DWORD WINAPI notext_CM_Unregister_Notification(PVOID n) { (void)n; return 0; }

/* ---- the apps' import gaps (tools/import-gaps.py, 12-28): Windows 10's calls the most programs need ---- */
/* DPI awareness contexts (Windows 10 1607; Qt 6's, Firefox's): every thread and window DPI-unaware ((HANDLE)-1),
   as NOT's 96 dpi desktop is; set calls taken; the contexts compared and told apart as Windows' */
#define NX_DPI_UNAWARE ((HANDLE)(LONG_PTR)-1)
HANDLE WINAPI notext_GetThreadDpiAwarenessContext(void) { return NX_DPI_UNAWARE; }
HANDLE WINAPI notext_GetWindowDpiAwarenessContext(HWND w) { (void)w; return NX_DPI_UNAWARE; }
HANDLE WINAPI notext_SetThreadDpiAwarenessContext(HANDLE c) { (void)c; return NX_DPI_UNAWARE; }
BOOL WINAPI notext_SetProcessDpiAwarenessContext(HANDLE c) { (void)c; return TRUE; }
BOOL WINAPI notext_IsValidDpiAwarenessContext(HANDLE c) { LONG_PTR v = (LONG_PTR)c; return v <= -1 && v >= -5; }
BOOL WINAPI notext_AreDpiAwarenessContextsEqual(HANDLE a, HANDLE b) { return a == b; }
int WINAPI notext_GetAwarenessFromDpiAwarenessContext(HANDLE c)
{
    switch ((LONG_PTR)c) {
    case -1: case -5: return 0;         /* DPI_AWARENESS_UNAWARE (gdi-scaled too) */
    case -2: return 1;                  /* SYSTEM_AWARE */
    case -3: case -4: return 2;         /* PER_MONITOR_AWARE (v2 too) */
    }
    return -1;                          /* DPI_AWARENESS_INVALID */
}
BOOL WINAPI notext_EnableNonClientDpiScaling(HWND w) { (void)w; return TRUE; }
/* ChangeWindowMessageFilter (Vista's, the process-wide one): no UIPI, taken */
BOOL WINAPI notext_ChangeWindowMessageFilter(UINT msg, DWORD fl) { (void)msg; (void)fl; return TRUE; }
/* SetCoalescableTimer (Windows 8): SetTimer, its tolerance a hint */
UINT_PTR WINAPI notext_SetCoalescableTimer(HWND w, UINT_PTR id, UINT ms, TIMERPROC fn, ULONG tol)
{
    (void)tol;
    UINT_PTR (WINAPI *f)(HWND, UINT_PTR, UINT, TIMERPROC) = (void *)late("user32.dll", "SetTimer");
    return f ? f(w, id, ms, fn) : 0;
}
BOOL WINAPI notext_SetDisplayAutoRotationPreferences(int o) { (void)o; return TRUE; }
/* pointer input (Windows 8's WM_POINTER): no pointer devices, so no pointer is ever asked of a known id */
BOOL WINAPI notext_GetPointerFail(UINT32 id, PVOID a, PVOID b) { (void)id; (void)a; (void)b; SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
BOOL WINAPI notext_GetPointerHistoryFail(UINT32 id, UINT32 *n, UINT32 *m, PVOID a)
{
    (void)id; (void)a;
    if (n) *n = 0;
    if (m) *m = 0;
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}
BOOL WINAPI notext_SkipPointerFrameMessages(UINT32 id) { (void)id; return TRUE; }
BOOL WINAPI notext_EvaluateProximity(PVOID a, PVOID b, PVOID c) { (void)a; (void)b; (void)c; return FALSE; }
/* GetCurrentConsoleFontEx (Vista): the terminal's font told as Windows' default console font, 8x16 Consolas */
typedef struct { ULONG cbSize; DWORD nFont; COORD dwFontSize; UINT FontFamily, FontWeight; WCHAR FaceName[32]; } nx_cfi;
BOOL WINAPI notext_GetCurrentConsoleFontEx(HANDLE h, BOOL max, nx_cfi *f)
{
    (void)h; (void)max;
    if (!f || f->cbSize != sizeof *f) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    static const WCHAR face[] = L"Consolas";
    f->nFont = 0, f->dwFontSize.X = 8, f->dwFontSize.Y = 16, f->FontFamily = 0x36, f->FontWeight = 400;
    memcpy(f->FaceName, face, sizeof face);
    return TRUE;
}
/* IsWow64Process2 (Windows 10): the process's machine (none: native, x86 under WoW64) and the host's, x64 */
BOOL WINAPI notext_IsWow64Process2(HANDLE p, USHORT *pm, USHORT *nm)
{
    BOOL wow = FALSE;
    if (!IsWow64Process(p, &wow))
        return FALSE;
    if (pm) *pm = wow ? 0x14c : 0;
    if (nm) *nm = 0x8664;
    return TRUE;
}
BOOL WINAPI notext_PrefetchVirtualMemory(HANDLE p, ULONG_PTR n, PVOID a, ULONG fl) { (void)p; (void)n; (void)a; (void)fl; return TRUE; }
/* SetThreadpoolWaitEx (Windows 8): SetThreadpoolWait, its reserved argument none; TRUE: set */
BOOL WINAPI notext_SetThreadpoolWaitEx(PVOID w, HANDLE h, PFILETIME t, PVOID r)
{
    (void)r;
    void (WINAPI *f)(PVOID, HANDLE, PFILETIME) = (void *)late("kernel32.dll", "SetThreadpoolWait");
    if (!f)
        f = (void *)late("kernel32_vista.dll", "SetThreadpoolWait");
    if (!f) {
        SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
        return FALSE;
    }
    f(w, h, t);
    return TRUE;
}
/* packages (the Store's): this program is none, and none is installed */
LONG WINAPI notext_NoPackage2(PVOID a, PVOID b) { (void)a; (void)b; return 15700; }                    /* APPMODEL_ERROR_NO_PACKAGE */
LONG WINAPI notext_NoPackage3(PVOID a, PVOID b, PVOID c) { (void)a; (void)b; (void)c; return 15700; }
LONG WINAPI notext_NoPackage4(PVOID a, PVOID b, PVOID c, PVOID d) { (void)a; (void)b; (void)c; (void)d; return 15700; }
LONG WINAPI notext_PackageNotFound3(PVOID a, PVOID b, PVOID c) { (void)a; (void)b; (void)c; return ERROR_NOT_FOUND; }
LONG WINAPI notext_PackageNotFound4(PVOID a, PVOID b, PVOID c, PVOID d) { (void)a; (void)b; (void)c; (void)d; return ERROR_NOT_FOUND; }
LONG WINAPI notext_PackageNotFound5(PVOID a, PVOID b, PVOID c, PVOID d, PVOID e) { (void)a; (void)b; (void)c; (void)d; (void)e; return ERROR_NOT_FOUND; }
LONG WINAPI notext_ClosePackageInfo(PVOID r) { (void)r; return ERROR_SUCCESS; }
LONG WINAPI notext_FindPackagesByPackageFamily(PCWSTR fam, UINT32 fl, UINT32 *n, PWSTR *names, UINT32 *len, PWSTR buf, UINT32 *props)
{
    (void)fam; (void)fl; (void)names; (void)buf; (void)props;
    if (n) *n = 0;
    if (len) *len = 0;
    return ERROR_SUCCESS;
}
LONG WINAPI notext_AppPolicyGetWindowingModel(HANDLE t, int *pol) { (void)t; if (pol) *pol = 1; return ERROR_SUCCESS; }   /* ClassicDesktop */
/* the current transaction (TxF): none, and setting one taken */
HANDLE WINAPI notext_RtlGetCurrentTransaction(void) { return 0; }
ULONG WINAPI notext_RtlSetCurrentTransaction(HANDLE t) { (void)t; return TRUE; }
BOOLEAN WINAPI notext_RtlIsMultiSessionSku(void) { return FALSE; }
/* RtlGetDeviceFamilyInfoEnum: a desktop (DEVICEFAMILYINFOENUM_DESKTOP 3, form factor unknown), its version from the PEB */
void WINAPI notext_RtlGetDeviceFamilyInfoEnum(ULONGLONG *ver, ULONG *fam, ULONG *form)
{
    OSVERSIONINFOW v = { sizeof v };
    if (ver) *ver = GetVersionExW(&v) ? (ULONGLONG)v.dwMajorVersion << 48 | (ULONGLONG)v.dwMinorVersion << 32 |
                                         (ULONGLONG)v.dwBuildNumber << 16 : 0;
    if (fam) *fam = 3;
    if (form) *form = 0;
}
/* WNF (Windows Notification Facility) and ALPC: not there; their callers (Firefox's) go without */
LONG WINAPI notext_RtlSubscribeWnf(PVOID a, PVOID b, PVOID c, PVOID d, PVOID e, PVOID f)
{ (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; return (LONG)0xC0000002u; }
LONG WINAPI notext_RtlUnsubscribeWnf(PVOID a) { (void)a; return (LONG)0xC0000002u; }
PVOID WINAPI notext_AlpcGetMessageAttribute(PVOID a, ULONG k) { (void)a; (void)k; return 0; }
LONG WINAPI notext_AlpcInitializeMessageAttribute(ULONG k, PVOID buf, SIZE_T len, PSIZE_T need)
{ (void)k; (void)buf; (void)len; if (need) *need = 0; return (LONG)0xC0000002u; }
/* strcpy_s (ntdll's own): the C11 one */
int __cdecl notext_strcpy_s(char *d, size_t n, const char *s)
{
    if (!d || !n)
        return 22;                      /* EINVAL */
    if (!s) {
        *d = 0;
        return 22;
    }
    size_t l = strlen(s);
    if (l >= n) {
        *d = 0;
        return 34;                      /* ERANGE */
    }
    memcpy(d, s, l + 1);
    return 0;
}
/* SetupDiGetDevicePropertyW (Vista): no such property (no device information sets NOT fills) */
BOOL WINAPI notext_SetupDiGetDevicePropertyW(HANDLE s, PVOID d, PVOID key, PULONG t, PBYTE b, DWORD n, PDWORD need, DWORD fl)
{ (void)s; (void)d; (void)key; (void)t; (void)b; (void)n; (void)fl; if (need) *need = 0; SetLastError(ERROR_NOT_FOUND); return FALSE; }
/* AddMandatoryAce (an integrity label): no integrity levels in NOT, taken (the ACL as it was) */
BOOL WINAPI notext_AddMandatoryAce(PACL acl, DWORD rev, DWORD fl, DWORD pol, PSID sid)
{ (void)rev; (void)fl; (void)pol; (void)sid; return acl != 0; }
/* EventActivityIdControl: no ETW activity ids: GET and the rest give the null id */
ULONG WINAPI notext_EventActivityIdControl(ULONG code, GUID *id) { (void)code; if (id) memset(id, 0, sizeof *id); return ERROR_SUCCESS; }
/* msvcrt's secure wide-string functions (VS 2005's, which ReactOS's msvcrt.dll has not got: MinGit's) */
#include <stdarg.h>
#define NX_TRUNCATE ((size_t)-1)
int __cdecl notext_wcscpy_s(WCHAR *d, size_t n, const WCHAR *s)
{
    if (!d || !n)
        return 22;
    if (!s) {
        *d = 0;
        return 22;
    }
    size_t l = 0;
    while (s[l]) l++;
    if (l >= n) {
        *d = 0;
        return 34;
    }
    memcpy(d, s, (l + 1) * sizeof *d);
    return 0;
}
int __cdecl notext_wcsncpy_s(WCHAR *d, size_t n, const WCHAR *s, size_t count)
{
    if (!d || !n)
        return 22;
    if (!s) {
        *d = 0;
        return count ? 22 : 0;
    }
    size_t l = 0;
    while (l < count && s[l]) l++;
    if (l >= n) {
        if (count == NX_TRUNCATE) {
            memcpy(d, s, (n - 1) * sizeof *d);
            d[n - 1] = 0;
            return 80;                  /* STRUNCATE */
        }
        *d = 0;
        return 34;
    }
    memcpy(d, s, l * sizeof *d);
    d[l] = 0;
    return 0;
}
WCHAR *__cdecl notext_wcstok_s(WCHAR *str, const WCHAR *delim, WCHAR **ctx)
{
    if (!delim || !ctx || (!str && !*ctx))
        return 0;
    WCHAR *p = str ? str : *ctx;
    for (;; p++) {                      /* (the delimiters before the token skipped) */
        const WCHAR *q = delim;
        while (*q && *q != *p) q++;
        if (!*p || !*q) break;
    }
    if (!*p) {
        *ctx = p;
        return 0;
    }
    WCHAR *t = p;
    for (; *p; p++) {
        const WCHAR *q = delim;
        while (*q && *q != *p) q++;
        if (*q) {
            *p++ = 0;
            break;
        }
    }
    *ctx = p;
    return t;
}
static int nx_vsnw(WCHAR *b, size_t n, const WCHAR *f, va_list ap)
{
    int (__cdecl *v)(WCHAR *, size_t, const WCHAR *, va_list) = (void *)late("msvcrt.dll", "_vsnwprintf");
    return v ? v(b, n, f, ap) : -1;
}
int __cdecl notext_swprintf_s(WCHAR *b, size_t n, const WCHAR *f, ...)
{
    if (!b || !n || !f)
        return -1;
    va_list ap;
    va_start(ap, f);
    int r = nx_vsnw(b, n, f, ap);
    va_end(ap);
    if (r < 0 || (size_t)r >= n) {      /* (too long: an empty string, -1, as the _s ones) */
        b[0] = 0;
        return -1;
    }
    return r;
}
int __cdecl notext__snwprintf_s(WCHAR *b, size_t n, size_t count, const WCHAR *f, ...)
{
    if (!b || !n || !f)
        return -1;
    size_t lim = count == NX_TRUNCATE || count >= n ? n : count + 1;
    va_list ap;
    va_start(ap, f);
    int r = nx_vsnw(b, lim, f, ap);
    va_end(ap);
    if (r < 0 || (size_t)r >= lim) {
        if (count == NX_TRUNCATE || count < n) {
            b[lim - 1] = 0;             /* (truncated: what fitted) */
            return count == NX_TRUNCATE ? -1 : (int)(lim - 1);
        }
        b[0] = 0;
        return -1;
    }
    return r;
}

/* SetFileInformationByHandle (an override: ovr_kernel32_SetFileInformationByHandle): ReactOS's kernel32 has it as a
   stub, which raises 0x80000100 (Qt 6's QSaveFile and QTemporaryFile rename with it: KeePassXC, 0234). The classes
   NtSetInformationFile has, the layouts the same; a rename's name a DOS path made an NT one, as Windows does. */

BOOL WINAPI notext_SetFileInformationByHandle(HANDLE h, FILE_INFO_BY_HANDLE_CLASS cls, LPVOID info, DWORD size)
{
    static const struct { int win, nt; DWORD min; } map[] = {
        { 0 /* FileBasicInfo */, 4, 40 }, { 4 /* FileDispositionInfo */, 13, 1 }, { 5 /* FileAllocationInfo */, 19, 8 },
        { 6 /* FileEndOfFileInfo */, 20, 8 }, { 12 /* FileIoPriorityHintInfo */, 43, 4 },
        { 21 /* FileDispositionInfoEx */, 64, 4 }, { 3 /* FileRenameInfo */, 10, sizeof(FILE_RENAME_INFO) }, { 22 /* FileRenameInfoEx */, 65, sizeof(FILE_RENAME_INFO) },
    };
    int nt = -1;
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
        if (map[i].win == (int)cls && size >= map[i].min)
            nt = map[i].nt;
    if (nt < 0 || !info) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    IO_STATUS_BLOCK io;
    NTSTATUS st;
    if (nt == 10 || nt == 65) {         /* (a rename: FILE_RENAME_INFO is FILE_RENAME_INFORMATION; its name made NT's) */
        FILE_RENAME_INFO *r = info;
        UNICODE_STRING u = { 0, 0, 0 };
        DWORD n = r->FileNameLength;
        WCHAR *name = HeapAlloc(GetProcessHeap(), 0, n + sizeof(WCHAR));
        if (!name || n > size - offsetof(FILE_RENAME_INFO, FileName)) {
            HeapFree(GetProcessHeap(), 0, name);
            SetLastError(name ? ERROR_INVALID_PARAMETER : ERROR_NOT_ENOUGH_MEMORY);
            return FALSE;
        }
        memcpy(name, r->FileName, n);
        name[n / sizeof(WCHAR)] = 0;
        int dos = !r->RootDirectory && n >= 4 && (name[1] == L':' || (name[0] == L'\\' && name[1] == L'\\'));   /* (C:\..., and
                                           \\?\C:\... (Qt 6's QSaveFile: its long-path form, which NT took for a path
                                           that is not there: KeePassXC's settings never saved, its lock never let go),
                                           \\server\...; a bare name stays NT's, the same folder's) */
        if (dos && !RtlDosPathNameToNtPathName_U(name, &u, 0, 0)) {
            HeapFree(GetProcessHeap(), 0, name);
            SetLastError(ERROR_PATH_NOT_FOUND);
            return FALSE;
        }
        const WCHAR *nn = dos ? u.Buffer : name;
        DWORD nl = dos ? u.Length : n, tot = (DWORD)offsetof(FILE_RENAME_INFO, FileName) + nl + sizeof(WCHAR);
        FILE_RENAME_INFO *t = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, tot);
        if (t) {
            memcpy(t, r, offsetof(FILE_RENAME_INFO, FileNameLength));   /* (the flags and the root) */
            t->FileNameLength = nl;
            memcpy(t->FileName, nn, nl);
            st = NtSetInformationFile(h, &io, t, tot, (FILE_INFORMATION_CLASS)nt);
            HeapFree(GetProcessHeap(), 0, t);
        } else
            st = STATUS_NO_MEMORY;
        if (dos)
            RtlFreeHeap(GetProcessHeap(), 0, u.Buffer);
        HeapFree(GetProcessHeap(), 0, name);
    } else
        st = NtSetInformationFile(h, &io, info, size, (FILE_INFORMATION_CLASS)nt);
    if (st < 0) {
        SetLastError(RtlNtStatusToDosError(st));
        return FALSE;
    }
    return TRUE;
}

/* GetProcessGroupAffinity (an override: ReactOS's a stub, 0x80000100; Qt 6's QThread::idealThreadCount): one group, 0 */
BOOL WINAPI notext_GetProcessGroupAffinity(HANDLE p, PUSHORT count, PUSHORT groups)
{
    (void)p;
    if (!count) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (*count < 1 || !groups) {
        *count = 1;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    *count = 1;
    groups[0] = 0;
    return TRUE;
}

/* ---- Windows.UI.ViewManagement.UISettings, the one WinRT class here (Windows has it in Windows.UI.dll): Qt 6's
   qwindows reads the theme's colours from it (IUISettings3::GetColorValue; IUISettings::UIElementColor), and
   Qt 6.10 does not catch the C++/WinRT exception when the class is not registered (Audacity 4: 0xe06d7363,
   the process ends; 0234). Registered by NOT (nt_reg.c: ActivatableClassId, DllPath notext.dll), so
   DllGetActivationFactory is only asked for it. Windows 10's light theme, its default blue accent; no
   changes ever, so ColorValuesChanged is never raised. Free-threaded, static objects: no counts. ---- */

typedef struct { BYTE a, r, g, b; } ui_color;
typedef struct { float w, h; } ui_size;
typedef struct ui_obj { const void *vt; } ui_obj;

static const GUID iid_unknown = { 0x00000000, 0, 0, { 0xc0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID iid_inspectable = { 0xaf86e2e0, 0xb12d, 0x4c6a, { 0x9c, 0x5a, 0xd7, 0xaa, 0x65, 0x10, 0x1e, 0x90 } };
static const GUID iid_agile = { 0x94ea2b94, 0xe9cc, 0x49e0, { 0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90 } };
static const GUID iid_factory = { 0x00000035, 0, 0, { 0xc0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID iid_uisettings = { 0x85361600, 0x1c63, 0x4627, { 0xbc, 0xb1, 0x3a, 0x89, 0xe0, 0xbc, 0x9c, 0x55 } };
static const GUID iid_uisettings3 = { 0x03021be4, 0x5254, 0x4781, { 0x81, 0x94, 0x51, 0x68, 0xf7, 0xd0, 0x6d, 0x7b } };

static ui_obj ui_factory, ui_settings, ui_settings3;

static HRESULT WINAPI ui_qi(ui_obj *o, REFIID iid, void **out)
{
    int fac = o == &ui_factory;
    if (!out)
        return E_POINTER;
    if (IsEqualGUID(iid, &iid_unknown) || IsEqualGUID(iid, &iid_inspectable) || IsEqualGUID(iid, &iid_agile))
        *out = o;
    else if (fac && IsEqualGUID(iid, &iid_factory))
        *out = &ui_factory;
    else if (!fac && IsEqualGUID(iid, &iid_uisettings))
        *out = &ui_settings;
    else if (!fac && IsEqualGUID(iid, &iid_uisettings3))
        *out = &ui_settings3;
    else {
        *out = NULL;
        return E_NOINTERFACE;
    }
    return S_OK;
}
static ULONG WINAPI ui_addref(ui_obj *o) { (void)o; return 2; }
static ULONG WINAPI ui_release(ui_obj *o) { (void)o; return 1; }
static HRESULT WINAPI ui_iids(ui_obj *o, ULONG *n, GUID **iids)
{
    (void)o;
    if (!n || !iids)
        return E_POINTER;
    *n = 0;
    *iids = NULL;
    return S_OK;
}
static HRESULT WINAPI ui_classname(ui_obj *o, void **name) { (void)o; if (!name) return E_POINTER; *name = NULL; return S_OK; }   /* (the empty HSTRING) */
static HRESULT WINAPI ui_trust(ui_obj *o, int *level) { (void)o; if (!level) return E_POINTER; *level = 0; return S_OK; }   /* (BaseTrust) */

static HRESULT WINAPI ui_activate(ui_obj *o, ui_obj **out)
{
    (void)o;
    if (!out)
        return E_POINTER;
    *out = &ui_settings;
    return S_OK;
}

static HRESULT WINAPI ui_hand(ui_obj *o, int *v) { (void)o; if (!v) return E_POINTER; *v = 1; return S_OK; }   /* (RightHanded) */
#define UI_SIZE(name, sz) static HRESULT WINAPI name(ui_obj *o, ui_size *v) { (void)o; if (!v) return E_POINTER; v->w = v->h = sz; return S_OK; }
#define UI_U32(name, x) static HRESULT WINAPI name(ui_obj *o, UINT32 *v) { (void)o; if (!v) return E_POINTER; *v = x; return S_OK; }
#define UI_BOOL(name, x) static HRESULT WINAPI name(ui_obj *o, BYTE *v) { (void)o; if (!v) return E_POINTER; *v = x; return S_OK; }
UI_SIZE(ui_cursor, 32)
UI_SIZE(ui_scrollbar, 17)
UI_SIZE(ui_arrow, 17)
UI_SIZE(ui_thumb, 17)
UI_U32(ui_message, 5)
UI_BOOL(ui_animations, 1)
UI_BOOL(ui_caretbrowsing, 0)
UI_U32(ui_blink, 530)
UI_U32(ui_caretwidth, 1)
UI_U32(ui_dblclick, 500)
UI_U32(ui_hover, 400)

static ui_color ui_rgb(UINT32 rgb)
{
    ui_color c = { 0xff, (BYTE)(rgb >> 16), (BYTE)(rgb >> 8), (BYTE)rgb };
    return c;
}

/* UIElementType: ActiveCaption .. WindowText (0-12) as Windows 10's system colours; AccentColor (1000) and the
   later ones: the accent, or white (the backgrounds) */
static HRESULT WINAPI ui_element(ui_obj *o, int type, ui_color *v)
{
    static const UINT32 sys[13] = { 0x99b4d1, 0x000000, 0xf0f0f0, 0x000000, 0x000000, 0x6d6d6d, 0x0078d7,
                                    0xffffff, 0x0066cc, 0xbfcddb, 0x000000, 0xffffff, 0x000000 };
    (void)o;
    if (!v)
        return E_POINTER;
    *v = ui_rgb(type >= 0 && type < 13 ? sys[type] : type == 1000 ? 0x0078d7 : 0xffffff);
    return S_OK;
}

/* UIColorType: Background, Foreground, AccentDark3 .. AccentLight3, Complement (0-9) */
static HRESULT WINAPI ui_colorvalue(ui_obj *o, int type, ui_color *v)
{
    static const UINT32 col[10] = { 0xffffff, 0x000000, 0x002642, 0x004275, 0x005a9e, 0x0078d7,
                                    0x429ce3, 0x76b9ed, 0xa6d8ff, 0x000000 };
    (void)o;
    if (!v)
        return E_POINTER;
    if (type < 0 || type > 9)
        return E_INVALIDARG;
    *v = ui_rgb(col[type]);
    return S_OK;
}
static HRESULT WINAPI ui_add_changed(ui_obj *o, void *handler, INT64 *token) { (void)o; (void)handler; if (!token) return E_POINTER; *token = 1; return S_OK; }
static HRESULT WINAPI ui_remove_changed(ui_obj *o, INT64 token) { (void)o; (void)token; return S_OK; }

#define UI_INSPECTABLE (void *)ui_qi, (void *)ui_addref, (void *)ui_release, (void *)ui_iids, (void *)ui_classname, (void *)ui_trust
static const void *const ui_factory_vt[] = { UI_INSPECTABLE, (void *)ui_activate };
static const void *const ui_settings_vt[] = { UI_INSPECTABLE, (void *)ui_hand, (void *)ui_cursor, (void *)ui_scrollbar,
    (void *)ui_arrow, (void *)ui_thumb, (void *)ui_message, (void *)ui_animations, (void *)ui_caretbrowsing,
    (void *)ui_blink, (void *)ui_caretwidth, (void *)ui_dblclick, (void *)ui_hover, (void *)ui_element };
static const void *const ui_settings3_vt[] = { UI_INSPECTABLE, (void *)ui_colorvalue, (void *)ui_add_changed, (void *)ui_remove_changed };
static ui_obj ui_factory = { ui_factory_vt }, ui_settings = { ui_settings_vt }, ui_settings3 = { ui_settings3_vt };

HRESULT WINAPI notext_DllGetActivationFactory(void *classid, ui_obj **factory)
{
    (void)classid;
    if (!factory)
        return E_POINTER;
    *factory = &ui_factory;
    return S_OK;
}
