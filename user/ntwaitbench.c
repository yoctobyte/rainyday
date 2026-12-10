/* A wait-heavy NT program (ticket 0085): two threads hand a turn back and
   forth through two auto-reset events, N times; then one thread waits on
   a set event N times (a wait satisfied at once); N calls that wait for
   nothing (ResetEvent: the call path alone). The time per round trip
   and per wait, to compare NOT's own waits with /dev/ntsync's.
     x86_64-w64-mingw32-gcc -O2 -o ntwaitbench.exe ntwaitbench.c -lkernel32 */
#include <windows.h>
#include <stdio.h>

#define N 5000
static HANDLE a, b;

static DWORD WINAPI other(void *p)
{
    (void)p;
    for (int i = 0; i < N; i++) {
        WaitForSingleObject(a, INFINITE);
        SetEvent(b);
    }
    return 0;
}

int main(void)
{
    LARGE_INTEGER f, t0, t1, t2;
    setvbuf(stdout, 0, _IONBF, 0);
    QueryPerformanceFrequency(&f);
    a = CreateEventW(0, FALSE, FALSE, 0), b = CreateEventW(0, FALSE, FALSE, 0);
    HANDLE th = CreateThread(0, 0, other, 0, 0, 0);
    QueryPerformanceCounter(&t0);
    for (int i = 0; i < N; i++) {
        SetEvent(a);
        WaitForSingleObject(b, INFINITE);
    }
    QueryPerformanceCounter(&t1);
    printf("ntwaitbench: handed back and forth\n");
    WaitForSingleObject(th, INFINITE);
    HANDLE m = CreateEventW(0, TRUE, TRUE, 0);
    LARGE_INTEGER t1b;
    QueryPerformanceCounter(&t1b);
    for (int i = 0; i < N; i++)
        WaitForSingleObject(m, INFINITE);
    QueryPerformanceCounter(&t2);
    LARGE_INTEGER t3, t4;
    QueryPerformanceCounter(&t3);
    for (int i = 0; i < N; i++)
        ResetEvent(a);                  /* (a call that waits for nothing: NT's call path alone) */
    QueryPerformanceCounter(&t4);
    double us = 1e6 / (double)f.QuadPart;
    printf("ntwaitbench: call %.1f us\n", (double)(t4.QuadPart - t3.QuadPart) * us / N);
    printf("ntwaitbench: round trip %.1f us, wait %.1f us\n", (double)(t1.QuadPart - t0.QuadPart) * us / N,
           (double)(t2.QuadPart - t1b.QuadPart) * us / N);
    return 0;
}
