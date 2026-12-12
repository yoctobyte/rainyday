/* nttls.c: static TLS in a DLL loaded later (ticket 0128): a thread started first, then LoadLibrary of
   nttlsdll.dll (its __declspec(thread) variables); each thread, the one from before, this one and one started
   after, has its own copy, first the template's (42, and 0 for the zero-filled one); the DLL's TLS callback
   called for the process's attach and the new thread's. "nttls fallback": the earlier thread left out (ntdll's
   fallback, NOT without ProcessTlsInformation: that thread has no slot for the DLL). */
#include <windows.h>
#include <stdio.h>
#include <string.h>

typedef int get_fn(int *);
typedef void set_fn(int);
typedef void cbs_fn(LONG *, LONG *);
static get_fn *get;
static set_fn *set;
static HANDLE go, back;
static int before[4], after[2], fallback;

static DWORD WINAPI early(LPVOID p)
{
    (void)p;
    WaitForSingleObject(go, INFINITE);
    if (fallback) {
        SetEvent(back);
        return 0;
    }
    before[0] = get(&before[1]);
    set(100);
    before[2] = get(&before[3]);
    SetEvent(back);
    return 0;
}

static DWORD WINAPI late(LPVOID p)
{
    (void)p;
    after[0] = get(&after[1]);
    set(5);
    return 0;
}

int main(int argc, char **argv)
{
    fallback = argc > 1 && !strcmp(argv[1], "fallback");
    setvbuf(stdout, 0, _IONBF, 0);
    go = CreateEventW(0, FALSE, FALSE, 0), back = CreateEventW(0, FALSE, FALSE, 0);
    HANDLE t1 = CreateThread(0, 0, early, 0, 0, 0);
    Sleep(200);                         /* (it runs, and waits: a thread from before the DLL) */
    HMODULE m = LoadLibraryW(L"nttlsdll.dll");
    if (!m) {
        printf("nttls: LoadLibrary %lu\n", GetLastError());
        return 1;
    }
    get = (get_fn *)GetProcAddress(m, "tls_get"), set = (set_fn *)GetProcAddress(m, "tls_set");
    cbs_fn *cbs = (cbs_fn *)GetProcAddress(m, "tls_callbacks");
    int z0, v0 = get(&z0), z1;
    set(7);
    int v1 = get(&z1);
    SetEvent(go);
    WaitForSingleObject(back, 10000);
    WaitForSingleObject(t1, 10000);
    int z2, v2 = get(&z2);
    HANDLE t2 = CreateThread(0, 0, late, 0, 0, 0);
    WaitForSingleObject(t2, 10000);
    int z3, v3 = get(&z3);
    LONG a = 0, ta = 0;
    cbs(&a, &ta);
    printf("nttls: this thread %d %d, set %d %d; the earlier thread %d %d, set %d %d; this one again %d %d; "
           "a later thread %d %d; this one %d %d\n", v0, z0, v1, z1, before[0], before[1], before[2], before[3],
           v2, z2, after[0], after[1], v3, z3);
    printf("nttls: callbacks: process attach %ld, thread attach %ld\n", a, ta);
    if (v0 == 42 && z0 == 0 && v1 == 7 && z1 == 8 && before[0] == 42 && before[1] == 0 && before[2] == 100 &&
        before[3] == 101 && v2 == 7 && z2 == 8 && after[0] == 42 && after[1] == 0 && v3 == 7 && a == 1 && ta >= 1)
        printf("nttls: static TLS of a DLL loaded later right\n");
    if (fallback && v0 == 42 && z0 == 0 && v1 == 7 && z1 == 8 && v2 == 7 && after[0] == 42 && after[1] == 0 && v3 == 7 && a == 1)
        printf("nttls: the fallback right (this thread and a later one)\n");
    return 0;
}
