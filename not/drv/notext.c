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

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID r)
{
    (void)r;
    if (why == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(h);
    return TRUE;
}
