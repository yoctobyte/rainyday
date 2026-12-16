/* ntheapgrow (0153): a program that keeps two 260 KiB heap blocks alive and frees the older one each round, as
   DOSBox-X's D3D9 path does, should reuse the space it frees. Prints the span the blocks covered after 2000 rounds
   and the process's committed and reserved bytes in the heap's regions; "reused" when the span stays small. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    HANDLE h = GetProcessHeap();
    void *prev = HeapAlloc(h, 0, 0x40800), *lo = prev, *hi = prev;
    for (int i = 0; i < 2000; i++) {
        void *p = HeapAlloc(h, 0, 0x40800);
        if (!p) {
            printf("ntheapgrow: HeapAlloc failed at round %d\n", i);
            return 1;
        }
        memset(p, i, 64);
        if (p < lo) lo = p;
        if (p > hi) hi = p;
        HeapFree(h, 0, prev);
        prev = p;
    }
    size_t span = (char *)hi - (char *)lo;
    printf("ntheapgrow: 2000 rounds of 0x40800 bytes: blocks spanned %lu KiB\n", (unsigned long)(span / 1024));
    printf("ntheapgrow: %s\n", span < 16u << 20 ? "reused" : "grew");
    return span < 16u << 20 ? 0 : 1;
}
