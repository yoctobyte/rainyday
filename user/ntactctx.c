/* ntactctx: an activation context from a PE file's manifest (CreateActCtxW with lpSource and a resource name: ntdll
   maps the file itself, as it does for a private assembly's DLL while a new process starts, 0232). The view it
   maps, seen by an NtMapViewOfSection hook as a sandbox's (ntdll's stub copied, a jump over it): an image's
   (MEM_IMAGE), as the process's first view is kernel32's image on Windows and Firefox's DLL blocklist hook reads
   it so (ReactOS 0095; a data view: its export name out of the view, the child's fault).
   Prints "ntactctx: from a PE file: created, its view MEM_IMAGE (1000000): right" (else wrong); the exit status
   only the creation's (a tree without 0095 maps a data view); "skipped" with the 11-byte stubs before 0093 */
#include <windows.h>
#include <stdio.h>
#include <string.h>

typedef LONG (NTAPI *map_fn)(HANDLE, HANDLE, PVOID *, ULONG_PTR, SIZE_T, PLARGE_INTEGER, PSIZE_T, DWORD, ULONG, ULONG);
static map_fn orig;
static DWORD types[16];
static int nviews;

static LONG NTAPI hook(HANDLE s, HANDLE p, PVOID *base, ULONG_PTR zb, SIZE_T cs, PLARGE_INTEGER off, PSIZE_T vs,
                       DWORD inh, ULONG at, ULONG prot)
{
    LONG st = orig(s, p, base, zb, cs, off, vs, inh, at, prot);
    MEMORY_BASIC_INFORMATION m;
    if (st >= 0 && p == GetCurrentProcess() && nviews < 16 && *(WORD *)*base == 0x5a4d &&
        VirtualQuery(*base, &m, sizeof m))
        types[nviews++] = m.Type;
    return st;
}

int main(void)
{
    BYTE *f = (BYTE *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtMapViewOfSection"), save[12];
    BYTE *t = VirtualAlloc(0, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    DWORD old;
    if (f && f[0] == 0xb8 && !memcmp(f + 5, "\x49\x89\xca\x0f\x05\xc3", 6)) {
        printf("ntactctx: 11-byte syscall stubs (a tree without 0093): skipped\n");    /* (no room for the jump) */
        return 0;
    }
    if (!f || !t || memcmp(f, "\x4c\x8b\xd1\xb8", 4) || !VirtualProtect(f, 12, PAGE_EXECUTE_READWRITE, &old)) {
        printf("ntactctx: NtMapViewOfSection's stub not hooked\n");
        return 1;
    }
    memcpy(t, f, 32);                           /* (mov r10,rcx; mov eax,N; ... syscall; ret: as it is anywhere) */
    orig = (map_fn)t;
    memcpy(save, f, 12);
    f[0] = 0x48, f[1] = 0xb8;                   /* mov rax, hook; jmp rax */
    void *h = (void *)hook;
    memcpy(f + 2, &h, 8);
    f[10] = 0xff, f[11] = 0xe0;
    FlushInstructionCache(GetCurrentProcess(), f, 12);

    WCHAR path[MAX_PATH];
    GetModuleFileNameW(0, path, MAX_PATH);
    ACTCTXW a = { sizeof a };
    a.dwFlags = ACTCTX_FLAG_RESOURCE_NAME_VALID;
    a.lpSource = path;
    a.lpResourceName = MAKEINTRESOURCEW(1);
    HANDLE c = CreateActCtxW(&a);
    DWORD err = GetLastError();

    memcpy(f, save, 12);
    FlushInstructionCache(GetCurrentProcess(), f, 12);
    int image = nviews > 0;
    for (int i = 0; i < nviews; i++)
        if (types[i] != MEM_IMAGE)
            image = 0;
    printf("ntactctx: from a PE file: %s, its view %s (%lx): %s\n", c != INVALID_HANDLE_VALUE ? "created" : "refused",
           !nviews ? "none" : image ? "MEM_IMAGE" : "not an image's", nviews ? types[0] : 0ul,
           c != INVALID_HANDLE_VALUE && image ? "right" : "wrong");
    if (c == INVALID_HANDLE_VALUE) {
        printf("ntactctx: CreateActCtxW error %lu\n", err);
        return 1;
    }
    ReleaseActCtx(c);
    return 0;
}
