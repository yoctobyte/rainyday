/* ntsuspend: a suspended child's memory, as a sandbox launcher uses it before the child runs (Chromium's and
   Firefox's, 0237): VirtualAllocEx in it and WriteProcessMemory there, ReadProcessMemory of its ntdll (the
   parent's, at the same base), and a write over its image's code (VirtualProtectEx around it), all before
   ResumeThread. The child (this program, "child") finds the region's bytes through a global the parent wrote,
   and calls the function the parent patched.
   Prints "ntsuspend: ntdll read same, child exit 0: right" (else wrong); the child "region ok, probe 2" */
#include <windows.h>
#include <stdio.h>
#include <string.h>

volatile ULONG_PTR slot;                /* (the parent writes the region's address here, in the child's image) */

__attribute__((noinline)) int probe(void)
{
    __asm__ volatile("" ::: "memory");
    return 1;
}

int (*volatile probe_at)(void) = probe;

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "child")) {
        const char *r = (const char *)slot;
        int ok = r && !memcmp(r, "NOTSUSPEND", 11);
        int v = probe_at();
        printf("region %s, probe %d", ok ? "ok" : "missing", v);
        fflush(stdout);
        return ok && v == 2 ? 0 : 1;
    }
    char me[MAX_PATH], cmd[MAX_PATH + 16];
    GetModuleFileNameA(0, me, sizeof me);
    snprintf(cmd, sizeof cmd, "\"%s\" child", me);
    STARTUPINFOA si = { sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(me, cmd, 0, 0, TRUE, CREATE_SUSPENDED, 0, 0, &si, &pi)) {
        printf("ntsuspend: CreateProcess %lu: wrong\n", GetLastError());
        return 1;
    }
    int bad = 0;
    /* its ntdll: the parent's bytes (one base in every process) */
    BYTE *nc = (BYTE *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtClose"), mine[16], its[16];
    SIZE_T got = 0;
    memcpy(mine, nc, sizeof mine);
    int same = ReadProcessMemory(pi.hProcess, nc, its, sizeof its, &got) && got == sizeof its && !memcmp(mine, its, sizeof its);
    /* a region in it, written */
    void *r = VirtualAllocEx(pi.hProcess, 0, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    ULONG_PTR ra = (ULONG_PTR)r;
    if (!r || !WriteProcessMemory(pi.hProcess, r, "NOTSUSPEND", 11, &got) ||
        !WriteProcessMemory(pi.hProcess, (void *)&slot, &ra, sizeof ra, &got))
        printf("ntsuspend: region (%lu)\n", GetLastError()), bad = 1;
    /* reserved PAGE_NOACCESS, a page committed PAGE_EXECUTE_READWRITE, written (Chromium's sandbox's thunks,
       0232: WriteProcessMemory asks the old protection; NOACCESS, it refuses) */
    BYTE *t = VirtualAllocEx(pi.hProcess, 0, 0x2000, MEM_RESERVE, PAGE_NOACCESS), tb[5];
    if (!t || VirtualAllocEx(pi.hProcess, t, 0x1000, MEM_COMMIT, PAGE_EXECUTE_READWRITE) != t ||
        !WriteProcessMemory(pi.hProcess, t, "THUNK", 5, &got) ||
        !ReadProcessMemory(pi.hProcess, t, tb, 5, &got) || memcmp(tb, "THUNK", 5))
        printf("ntsuspend: committed thunk (%lu)\n", GetLastError()), bad = 1;
    /* its code, patched: probe returns 2 (mov eax, 2; ret) */
    static const BYTE two[] = { 0xB8, 2, 0, 0, 0, 0xC3 };
    DWORD old = 0, old2 = 0;
    if (!VirtualProtectEx(pi.hProcess, (void *)probe, sizeof two, PAGE_EXECUTE_READWRITE, &old) ||
        !WriteProcessMemory(pi.hProcess, (void *)probe, two, sizeof two, &got) ||
        !VirtualProtectEx(pi.hProcess, (void *)probe, sizeof two, old, &old2))
        printf("ntsuspend: patch (%lu)\n", GetLastError()), bad = 1;
    BYTE back[6];
    if (!ReadProcessMemory(pi.hProcess, (void *)probe, back, sizeof back, &got) || memcmp(back, two, sizeof two))
        printf("ntsuspend: patch not read back\n"), bad = 1;
    fflush(stdout);
    ResumeThread(pi.hThread);
    WaitForSingleObject(pi.hProcess, 20000);
    DWORD code = 99;
    GetExitCodeProcess(pi.hProcess, &code);
    printf("\nntsuspend: ntdll read %s, child exit %lu: %s\n", same ? "same" : "different", code,
           same && !bad && code == 0 ? "right" : "wrong");
    return !(same && !bad && code == 0);
}
