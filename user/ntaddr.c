/* ntaddr: WaitOnAddress and WakeByAddress* (ReactOS patch 0088, 0234: kernel32 looked at the value every
   millisecond, so under NOT each look was a call to the server and Qt 6, whose mutexes and semaphores
   are WaitOnAddress's, painted nothing). Two threads take turns on one value 20000 times; four waiters
   all woken by one WakeByAddressAll; a wait on an unchanged value times out (ERROR_TIMEOUT); one on a
   changed value returns at once. Prints "ntaddr: 20000 turns in N ms, all 4 woken, timeout 1/1460,
   changed 1: right" (else wrong) */
#include <windows.h>
#include <stdio.h>

#ifdef NTADDR_HARNESS                   /* (the patch's own code, renamed, under another Windows: its logic) */
#include "ntaddr-harness.h"
#endif

#define TURNS 20000

static volatile LONG turn, woke, gate;

static DWORD WINAPI other(void *arg)
{
    (void)arg;
    for (LONG i = 1; i < TURNS; i += 2) {
        LONG want = i - 1;
        while (turn == want)            /* (wait while it is still the main thread's turn) */
            WaitOnAddress(&turn, &want, sizeof want, INFINITE);
        turn = i + 1;
        WakeByAddressSingle((PVOID)&turn);
    }
    return 0;
}

static DWORD WINAPI sleeper(void *arg)
{
    (void)arg;
    LONG zero = 0;
    while (gate == 0)
        WaitOnAddress(&gate, &zero, sizeof zero, INFINITE);
    InterlockedIncrement(&woke);
    return 0;
}

int main(void)
{
    DWORD t0 = GetTickCount();
    HANDLE h = CreateThread(0, 0, other, 0, 0, 0);
    for (LONG i = 0; i < TURNS; i += 2) {
        while (turn != i)
            WaitOnAddress(&turn, &(LONG){ i - 1 }, sizeof(LONG), INFINITE);
        turn = i + 1;
        WakeByAddressSingle((PVOID)&turn);
    }
    WaitForSingleObject(h, 10000);
    DWORD ms = GetTickCount() - t0;
    int turns_ok = turn == TURNS;

    HANDLE s[4];
    for (int i = 0; i < 4; i++)
        s[i] = CreateThread(0, 0, sleeper, 0, 0, 0);
    Sleep(200);
    gate = 1;
    WakeByAddressAll((PVOID)&gate);
    WaitForMultipleObjects(4, s, TRUE, 5000);

    LONG v = 5, same = 5, diff = 6;
    DWORD a = GetTickCount();
    BOOL r = WaitOnAddress(&v, &same, sizeof v, 100);
    DWORD e = GetLastError(), took = GetTickCount() - a;
    int timeout_ok = !r && e == ERROR_TIMEOUT && took >= 90;
    BOOL changed = WaitOnAddress(&v, &diff, sizeof v, INFINITE);

    int ok = turns_ok && woke == 4 && timeout_ok && changed;
    printf("ntaddr: %ld turns in %lu ms, all %ld woken, timeout %d/%lu, changed %d: %s\n", (long)turn, ms, (long)woke,
           !r, e, changed, ok ? "right" : "wrong");
    return !ok;
}
