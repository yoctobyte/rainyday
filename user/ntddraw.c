/* ntddraw: DirectDraw 7 in a window (0145: Wine 11.0's ddraw, on its wined3d and opengl32). An off-screen surface
   filled blue, a red rectangle blitted into it (colour-fill Blt), read back through Lock, then blitted to the
   window through a clipper on the primary surface, and the window read back. Prints each step's result.
   ntddraw [SECONDS]   (the window kept that long: a picture's time) */
#define COBJMACROS
#include <windows.h>
#include <ddraw.h>
#include <stdio.h>
#include <stdlib.h>

#define printf(...) (printf(__VA_ARGS__), fflush(stdout))   /* (a crash keeps what came before) */

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(w, m, wp, lp);
}

static void pump(DWORD ms)
{
    MSG m;
    for (DWORD t = GetTickCount(); GetTickCount() - t < ms;) {
        while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE))
            DispatchMessageW(&m);
        Sleep(20);
    }
}

/* the pixel at x,y of a locked surface, as 0xRRGGBB (16 or 32 bits a pixel, by its masks) */
static DWORD pixel(const DDSURFACEDESC2 *s, int x, int y)
{
    const BYTE *row = (const BYTE *)s->lpSurface + y * s->lPitch;
    const DDPIXELFORMAT *f = &s->ddpfPixelFormat;
    DWORD v = f->dwRGBBitCount == 16 ? ((const WORD *)row)[x] : ((const DWORD *)row)[x], c = 0;
    DWORD masks[3] = { f->dwRBitMask, f->dwGBitMask, f->dwBBitMask };
    for (int i = 0; i < 3; i++) {
        DWORD m = masks[i], k = v & m;
        if (!m)
            continue;
        while (!(m & 1))
            m >>= 1, k >>= 1;
        c = c << 8 | (k * 255 / m);
    }
    return c;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IOFBF, 4096);   /* (whole lines: wined3d's thread's messages kept out of them; ntd3d9.c) */
    WNDCLASSW wc = { 0, proc, 0, 0, GetModuleHandleW(0), 0, LoadCursor(0, IDC_ARROW), 0, 0, L"ntddraw" };
    RegisterClassW(&wc);
    RECT r = { 0, 0, 200, 150 };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND w = CreateWindowW(L"ntddraw", L"ntddraw", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 20, 20, r.right - r.left,
                           r.bottom - r.top, 0, 0, wc.hInstance, 0);
    static const char *dlls[] = { "opengl32.dll", "wined3d.dll", "ddraw.dll" };   /* (each said: a DLL that fails is named) */
    HMODULE m7 = 0;
    for (int i = 0; i < 3; i++) {
        HMODULE h = LoadLibraryA(dlls[i]);
        printf("ntddraw: %s %s\n", dlls[i], h ? "loaded" : "not loaded");
        if (!h)
            return 1;
        m7 = h;
    }
    HRESULT (WINAPI *create)(GUID *, void **, REFIID, IUnknown *) =
        (HRESULT (WINAPI *)(GUID *, void **, REFIID, IUnknown *))(void *)GetProcAddress(m7, "DirectDrawCreateEx");
    IDirectDraw7 *dd = 0;
    HRESULT h = create ? create(0, (void **)&dd, &IID_IDirectDraw7, 0) : E_FAIL;
    printf("ntddraw: DirectDrawCreateEx %08lx\n", (unsigned long)h);
    if (FAILED(h))
        return 1;
    DDDEVICEIDENTIFIER2 id = { 0 };
    IDirectDraw7_GetDeviceIdentifier(dd, &id, 0);
    printf("ntddraw: device %s (%s)\n", id.szDescription, id.szDriver);
    printf("ntddraw: SetCooperativeLevel %08lx\n", (unsigned long)IDirectDraw7_SetCooperativeLevel(dd, w, DDSCL_NORMAL));

    DDSURFACEDESC2 sd = { sizeof sd };
    sd.dwFlags = DDSD_CAPS;
    sd.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;
    IDirectDrawSurface7 *prim = 0, *off = 0;
    printf("ntddraw: primary %08lx\n", (unsigned long)IDirectDraw7_CreateSurface(dd, &sd, &prim, 0));
    IDirectDrawClipper *clip = 0;
    IDirectDraw7_CreateClipper(dd, 0, &clip, 0);
    IDirectDrawClipper_SetHWnd(clip, 0, w);
    printf("ntddraw: clipper %08lx\n", (unsigned long)IDirectDrawSurface7_SetClipper(prim, clip));

    DDSURFACEDESC2 od = { sizeof od };
    od.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
    od.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY;
    od.dwWidth = 200, od.dwHeight = 150;
    h = IDirectDraw7_CreateSurface(dd, &od, &off, 0);
    printf("ntddraw: off-screen %08lx\n", (unsigned long)h);
    if (FAILED(h) || !prim)
        return 1;
    DDBLTFX fx = { sizeof fx };
    DDSURFACEDESC2 fd = { sizeof fd };
    IDirectDrawSurface7_GetSurfaceDesc(off, &fd);
    printf("ntddraw: format %lu bits, masks %06lx %06lx %06lx\n", (unsigned long)fd.ddpfPixelFormat.dwRGBBitCount,
           (unsigned long)fd.ddpfPixelFormat.dwRBitMask, (unsigned long)fd.ddpfPixelFormat.dwGBitMask,
           (unsigned long)fd.ddpfPixelFormat.dwBBitMask);
    fx.dwFillColor = fd.ddpfPixelFormat.dwBBitMask;
    printf("ntddraw: fill blue %08lx\n", (unsigned long)IDirectDrawSurface7_Blt(off, 0, 0, 0, DDBLT_COLORFILL | DDBLT_WAIT, &fx));
    RECT red = { 64, 40, 136, 110 };
    fx.dwFillColor = fd.ddpfPixelFormat.dwRBitMask;
    printf("ntddraw: fill red %08lx\n", (unsigned long)IDirectDrawSurface7_Blt(off, &red, 0, 0, DDBLT_COLORFILL | DDBLT_WAIT, &fx));

    DDSURFACEDESC2 ld = { sizeof ld };
    h = IDirectDrawSurface7_Lock(off, 0, &ld, DDLOCK_WAIT | DDLOCK_READONLY, 0);
    printf("ntddraw: Lock %08lx\n", (unsigned long)h);
    if (FAILED(h))
        return 1;
    DWORD mid = pixel(&ld, 100, 75), corner = pixel(&ld, 3, 3);
    IDirectDrawSurface7_Unlock(off, 0);
    printf("ntddraw: surface at the middle %06lx, at a corner %06lx\n", (unsigned long)mid, (unsigned long)corner);

    RECT dst;
    GetClientRect(w, &dst);
    MapWindowPoints(w, 0, (POINT *)&dst, 2);   /* (the primary is the screen: the window's place on it) */
    printf("ntddraw: to the window %08lx\n", (unsigned long)IDirectDrawSurface7_Blt(prim, &dst, off, 0, DDBLT_WAIT, 0));
    pump(1000);
    HDC dc = GetDC(w);
    COLORREF wm = GetPixel(dc, 100, 75), wc0 = GetPixel(dc, 3, 3);   /* (GDI's COLORREF: 0xBBGGRR) */
    ReleaseDC(w, dc);
    printf("ntddraw: window at the middle %06lx, at a corner %06lx\n", (unsigned long)wm, (unsigned long)wc0);
    DWORD end = GetTickCount() + (argc > 1 ? atoi(argv[1]) : 0) * 1000u;
    while (GetTickCount() < end) {
        GetClientRect(w, &dst);
        MapWindowPoints(w, 0, (POINT *)&dst, 2);
        IDirectDrawSurface7_Blt(prim, &dst, off, 0, DDBLT_WAIT, 0);
        pump(100);
    }
    IDirectDrawSurface7_Release(off);
    IDirectDrawClipper_Release(clip);
    IDirectDrawSurface7_Release(prim);
    IDirectDraw7_Release(dd);
    printf("ntddraw: done\n");
    return 0;
}
