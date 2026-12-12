/* ntgpu (ticket 0120): \\.\NotGpu, NOT's device to the host's GPU (not/notgpu.h), from a Windows program: opened
   (NOT starts a not-gpu for it), vtest messages written and read, a resource's memory taken as a section
   (IOCTL_NOTGPU_RECV_FD) and mapped, writes seen both ways. Against user/notgpu-stub.c (rulswtest's VM). */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "../not/notgpu.h"

static HANDLE g;

static int put(const void *b, DWORD n)
{
    DWORD w = 0;
    return WriteFile(g, b, n, &w, 0) && w == n;
}

static int get(void *b, DWORD n)
{
    for (DWORD got = 0; got < n;) {
        DWORD r = 0;
        if (!ReadFile(g, (char *)b + got, n - got, &r, 0) || !r)
            return 0;
        got += r;
    }
    return 1;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    g = CreateFileW(L"\\\\.\\NotGpu", GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    if (g == INVALID_HANDLE_VALUE) {
        printf("ntgpu: no NotGpu (%lu)\n", GetLastError());
        return 1;
    }
    uint32_t cr[2 + 2] = { 8, 8 };      /* CREATE_RENDERER, its name: "ntgpu" (the length in bytes: vtest's exception) */
    memcpy(cr + 2, "ntgpu\0\0", 8);
    uint32_t pv[3] = { 1, 11, 3 }, r[3] = { 0 };
    int ver = put(cr, sizeof cr) && put(pv, sizeof pv) && get(r, sizeof r) && r[1] == 11;
    printf("ntgpu: protocol %u (%d)\n", r[2], ver);
    uint32_t rc[2 + 11] = { 11, 12, 0, 2 /* PIPE_TEXTURE_2D */, 1, 2, 64, 64, 1, 1, 0, 0, 65536 };
    uint32_t rr[3] = { 0 };
    int res = put(rc, sizeof rc) && get(rr, sizeof rr) && rr[1] == 12;
    struct notgpu_fd o = { 0, 0 };
    DWORD got = 0;
    BOOL io = res && DeviceIoControl(g, IOCTL_NOTGPU_RECV_FD, 0, 0, &o, sizeof o, &got, 0);
    char *p = io && o.section ? MapViewOfFile((HANDLE)(ULONG_PTR)o.section, FILE_MAP_WRITE, 0, 0, 0) : 0;
    printf("ntgpu: resource %u (%d), section %d: %llu bytes, mapped %d, it reads \"%.10s\"\n", rr[2], res, io,
           (unsigned long long)o.size, p != 0, p ? p : "");
    int seen = 0;
    if (p) {
        strcpy(p, "windows wrote");
        uint32_t bw[4] = { 2, 7, rr[2], 0 }, br[3] = { 0, 0, 9 };
        seen = put(bw, sizeof bw) && get(br, sizeof br) && br[1] == 7 && br[2] == 0;
    }
    printf("ntgpu: the helper saw the write %d\n", seen);
    if (ver && r[2] == 3 && rr[2] == 1 && o.size == 65536 && p && !memcmp(p, "windows wrote", 13) && seen)
        printf("ntgpu: device right (the helper started, messages both ways, memory shared as a section)\n");
    if (p)
        UnmapViewOfFile(p);
    CloseHandle((HANDLE)(ULONG_PTR)o.section);
    CloseHandle(g);
    return 0;
}
