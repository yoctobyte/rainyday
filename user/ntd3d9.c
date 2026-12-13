/* ntd3d9: Direct3D 9 in a window (ticket 0104). A red triangle (pre-transformed vertices) on blue, through
   d3d9 (Wine's, on wined3d and opengl32). Prints each step's result, the adapter's name, and what the
   window then shows at the triangle's middle and a corner.
   ntd3d9 [SECONDS]   (the window kept that long: a picture's time) */
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>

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
