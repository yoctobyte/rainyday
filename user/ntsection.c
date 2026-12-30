/* ntsection: a pagefile section's views share their pages (NOT: a memfd of the process; before, each view was its
   own anonymous memory, and Firefox's shared string map read zeros through its second, read-only view: 0232).
   Written through one view; read through a second view, and through a view of a duplicated handle.
   Prints "ntsection: second view 4e4f5453, duplicate's 4e4f5453, written back 2a: right" (else wrong) */
#include <windows.h>
#include <stdio.h>

int main(void)
{
    HANDLE s = CreateFileMappingW(INVALID_HANDLE_VALUE, 0, PAGE_READWRITE, 0, 0x10000, 0), d = 0;
    DWORD *a = s ? MapViewOfFile(s, FILE_MAP_WRITE, 0, 0, 0) : 0;
    DWORD *b = s ? MapViewOfFile(s, FILE_MAP_READ, 0, 0, 0x10000) : 0;
    if (!a || !b) {
        printf("ntsection: not mapped (%lu): wrong\n", GetLastError());
        return 1;
    }
    a[0] = 0x4e4f5453;
    a[0x3fff] = 7;
    DuplicateHandle(GetCurrentProcess(), s, GetCurrentProcess(), &d, FILE_MAP_ALL_ACCESS, FALSE, 0);
    DWORD *e = d ? MapViewOfFile(d, FILE_MAP_WRITE, 0, 0, 0) : 0;
    DWORD second = b[0], dup = e ? e[0] : 0;
    if (e)
        e[1] = 0x2a;
    int ok = second == 0x4e4f5453 && dup == 0x4e4f5453 && b[0x3fff] == 7 && a[1] == 0x2a;
    printf("ntsection: second view %lx, duplicate's %lx, written back %lx: %s\n", second, dup, a[1], ok ? "right" : "wrong");
    return !ok;
}
