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
        WSASetLastError(WSAEFAULT);
        return -1;
    }
    if (af == AF_INET)
        return pton4(src, dst);
    if (af == AF_INET6)
        return pton6(src, dst);
    WSASetLastError(WSAEAFNOSUPPORT);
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
PVOID NTAPI notext_RtlFindExportedRoutineByName(PVOID base, PCSTR name)
{
    BYTE *b = base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dd->Size)
        return 0;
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
    return 0;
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

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID r)
{
    (void)r;
    if (why == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(h);
    return TRUE;
}
