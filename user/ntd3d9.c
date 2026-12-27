/* ntd3d9: Direct3D 9 in a window (ticket 0104). A red triangle (pre-transformed vertices) on blue, through
   d3d9 (Wine's, on wined3d and opengl32). Prints each step's result, the adapter's name, and what the
   window then shows at the triangle's middle and a corner.
   Then d3dx9 (ReactOS's d3dx9_43, Wine's: its i386 one since ReactOS patch 0075): a matrix product, a texture,
   and a font's text drawn into the frame (D3DX's font rasterises through GDI into a DIB section), read back.
   ntd3d9 [SECONDS]   (the window kept that long: a picture's time) */
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <d3dx9.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(w, m, wp, lp);
}

struct vtx { float x, y, z, rhw; DWORD c; };

static HRESULT frame(IDirect3DDevice9 *d)
{
    static const struct vtx v[3] = {
        { 20, 130, 0.5f, 1, 0xFFFF0000 }, { 180, 130, 0.5f, 1, 0xFFFF0000 }, { 100, 15, 0.5f, 1, 0xFFFF0000 } };
    IDirect3DDevice9_Clear(d, 0, 0, D3DCLEAR_TARGET, 0xFF0000FF, 1, 0);
    IDirect3DDevice9_BeginScene(d);
    IDirect3DDevice9_SetFVF(d, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_CULLMODE, D3DCULL_NONE);   /* (its winding aside) */
    IDirect3DDevice9_SetRenderState(d, D3DRS_LIGHTING, FALSE);
    HRESULT h = IDirect3DDevice9_DrawPrimitiveUP(d, D3DPT_TRIANGLELIST, 1, v, sizeof v[0]);
    IDirect3DDevice9_EndScene(d);
    return h;
}

#define printf(...) (printf(__VA_ARGS__), fflush(stdout))   /* (a crash keeps what came before) */

/* d3dx9: by name (GetProcAddress), so a system without it says so here, after d3d9's own steps */
static void d3dx(IDirect3DDevice9 *d, HWND w)
{
    HMODULE x = LoadLibraryA("d3dx9_43.dll");
    printf("ntd3d9: d3dx9_43.dll %s\n", x ? "loaded" : "not loaded");
    if (!x)
        return;
    D3DXMATRIX *(WINAPI *rotz)(D3DXMATRIX *, FLOAT) = (void *)GetProcAddress(x, "D3DXMatrixRotationZ");
    D3DXMATRIX *(WINAPI *trans)(D3DXMATRIX *, FLOAT, FLOAT, FLOAT) = (void *)GetProcAddress(x, "D3DXMatrixTranslation");
    D3DXMATRIX *(WINAPI *mul)(D3DXMATRIX *, const D3DXMATRIX *, const D3DXMATRIX *) = (void *)GetProcAddress(x, "D3DXMatrixMultiply");
    HRESULT (WINAPI *mktex)(IDirect3DDevice9 *, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DTexture9 **) =
        (void *)GetProcAddress(x, "D3DXCreateTexture");
    HRESULT (WINAPI *mkfont)(IDirect3DDevice9 *, INT, UINT, UINT, UINT, BOOL, DWORD, DWORD, DWORD, DWORD, LPCWSTR,
                             ID3DXFont **) = (void *)GetProcAddress(x, "D3DXCreateFontW");
    if (!rotz || !trans || !mul || !mktex || !mkfont) {
        printf("ntd3d9: d3dx9 exports missing\n");
        return;
    }
    D3DXMATRIX a, b, c;
    rotz(&a, 1.5707963f), trans(&b, 1, 2, 3), mul(&c, &a, &b);   /* (a quarter turn, then a move: row vectors) */
    int ok = fabsf(c._11) < 1e-5f && fabsf(c._12 - 1) < 1e-5f && fabsf(c._21 + 1) < 1e-5f && c._41 == 1 && c._42 == 2 &&
             c._43 == 3 && c._44 == 1;
    printf("ntd3d9: D3DXMatrixMultiply %s\n", ok ? "right" : "wrong");
    IDirect3DTexture9 *t = 0;
    HRESULT h = mktex(d, 16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t);
    D3DSURFACE_DESC sd = { 0 };
    D3DLOCKED_RECT lr = { 0 };
    if (SUCCEEDED(h) && SUCCEEDED(IDirect3DTexture9_GetLevelDesc(t, 0, &sd)) &&
        SUCCEEDED(IDirect3DTexture9_LockRect(t, 0, &lr, 0, 0))) {
        for (int y = 0; y < 16; y++)
            memset((char *)lr.pBits + y * lr.Pitch, 0x7f, 64);
        IDirect3DTexture9_UnlockRect(t, 0);
    }
    printf("ntd3d9: D3DXCreateTexture %08lx %ux%u\n", (unsigned long)h, sd.Width, sd.Height);
    if (t)
        IDirect3DTexture9_Release(t);
    ID3DXFont *f = 0;
    h = mkfont(d, 40, 0, FW_BOLD, 1, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, NONANTIALIASED_QUALITY,
               DEFAULT_PITCH | FF_DONTCARE, L"Arial", &f);
    printf("ntd3d9: D3DXCreateFont %08lx\n", (unsigned long)h);
    if (FAILED(h))
        return;
    int lit = 0, high = 0;
    for (int i = 0; i < 2; i++) {   /* (twice: the first draw makes the glyphs' texture) */
        RECT r = { 10, 10, 190, 70 };
        IDirect3DDevice9_Clear(d, 0, 0, D3DCLEAR_TARGET, 0xFF0000FF, 1, 0);
        IDirect3DDevice9_BeginScene(d);
        high = ID3DXFont_DrawTextW(f, 0, L"WWWW", -1, &r, DT_LEFT | DT_TOP | DT_NOCLIP, 0xFFFFFF00);
        IDirect3DDevice9_EndScene(d);
        IDirect3DDevice9_Present(d, 0, 0, 0, 0);
    }
    MSG m;
    for (DWORD t0 = GetTickCount(); GetTickCount() - t0 < 1000;) {
        while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE))
            DispatchMessageW(&m);
        Sleep(50);
    }
    HDC dc = GetDC(w);
    for (int y = 10; y < 70; y++)
        for (int x0 = 10; x0 < 190; x0++) {
            COLORREF p = GetPixel(dc, x0, y);   /* (yellow: red and green high, blue low) */
            lit += GetRValue(p) > 0xc0 && GetGValue(p) > 0xc0 && GetBValue(p) < 0x40;
        }
    ReleaseDC(w, dc);
    printf("ntd3d9: DrawText height %d, %d pixels yellow\n", high, lit);
    printf("ntd3d9: d3dx9 text %s\n", high > 0 && lit > 100 ? "there" : "missing");
    ID3DXFont_Release(f);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IOFBF, 4096);   /* (each line out at once, flushed whole: printf below; unbuffered, msvcrt
                                           writes a character at a time, and wined3d's thread's messages land inside) */
    WNDCLASSW wc = { 0, proc, 0, 0, GetModuleHandleW(0), 0, LoadCursor(0, IDC_ARROW), 0, 0, L"ntd3d9" };
    RegisterClassW(&wc);
    RECT r = { 0, 0, 200, 150 };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND w = CreateWindowW(L"ntd3d9", L"ntd3d9", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 20, 20, r.right - r.left,
                           r.bottom - r.top, 0, 0, wc.hInstance, 0);
    /* (loaded one by one, each said: a DLL that fails to start is named) */
    static const char *dlls[] = { "opengl32.dll", "wined3d.dll", "d3d9.dll" };   /* (wined3d: Wine 11.0's, 0145) */
    HMODULE m9 = 0;
    for (int i = 0; i < 3; i++) {
        HMODULE h = LoadLibraryA(dlls[i]);
        printf("ntd3d9: %s %s\n", dlls[i], h ? "loaded" : "not loaded");
        if (!h)
            return 1;
        m9 = h;
    }
    IDirect3D9 *(WINAPI *create)(UINT) = (IDirect3D9 *(WINAPI *)(UINT))(void *)GetProcAddress(m9, "Direct3DCreate9");
    IDirect3D9 *d3d = create ? create(D3D_SDK_VERSION) : 0;
    printf("ntd3d9: Direct3DCreate9 %s\n", d3d ? "made" : "none");
    if (!d3d)
        return 1;
    D3DADAPTER_IDENTIFIER9 id = { 0 };
    IDirect3D9_GetAdapterIdentifier(d3d, 0, 0, &id);
    printf("ntd3d9: adapter %s (%s)\n", id.Description, id.Driver);
    D3DPRESENT_PARAMETERS pp = { 0 };
    pp.Windowed = TRUE, pp.SwapEffect = D3DSWAPEFFECT_DISCARD, pp.BackBufferFormat = D3DFMT_UNKNOWN;
    pp.hDeviceWindow = w;
    IDirect3DDevice9 *d = 0;
    HRESULT h = IDirect3D9_CreateDevice(d3d, 0, D3DDEVTYPE_HAL, w, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &d);
    printf("ntd3d9: CreateDevice %08lx\n", (unsigned long)h);
    if (FAILED(h))
        return 1;
    printf("ntd3d9: DrawPrimitiveUP %08lx\n", (unsigned long)frame(d));
    printf("ntd3d9: Present %08lx\n", (unsigned long)IDirect3DDevice9_Present(d, 0, 0, 0, 0));
    MSG m;
    for (DWORD t = GetTickCount(); GetTickCount() - t < 1000;) {  /* (wined3d presents on its own thread: a moment) */
        while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE))
            DispatchMessageW(&m);
        Sleep(50);
    }
    HDC dc = GetDC(w);
    COLORREF mid = GetPixel(dc, 100, 90), corner = GetPixel(dc, 3, 3);
    ReleaseDC(w, dc);
    printf("ntd3d9: window at the middle %06lx, at a corner %06lx\n", (unsigned long)mid, (unsigned long)corner);
    d3dx(d, w);
    DWORD end = GetTickCount() + (argc > 1 ? atoi(argv[1]) : 0) * 1000u;
    while (GetTickCount() < end) {
        while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE))
            DispatchMessageW(&m);
        frame(d);
        IDirect3DDevice9_Present(d, 0, 0, 0, 0);
        Sleep(100);
    }
    IDirect3DDevice9_Release(d);
    IDirect3D9_Release(d3d);
    printf("ntd3d9: done\n");
    return 0;
}
