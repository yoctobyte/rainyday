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

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID r)
{
    (void)r;
    if (why == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(h);
    return TRUE;
}
