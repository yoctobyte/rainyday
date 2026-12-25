/* Direct2D through NOT (ticket 0145): Wine's d2d1 drawing on a Direct3D 11 swap chain's surface (a DXGI surface
   render target, as programs that mix the two do): a blue clear and a red rectangle in the middle, read back from
   the back buffer through a staging texture: the middle must be red, a corner blue. Exit status 0 when right.
     x86_64-w64-mingw32-gcc -O2 -o d2drect.exe d2drect.c -ld2d1 -ld3d11 -ldxguid -lgdi32 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d2d1.h>
#include <stdio.h>

#define W 256
#define H 256

/* (mingw's dxguid has not got it) */
static const GUID iid_factory = { 0x06152247, 0x6f50, 0x465a, { 0x92, 0x45, 0x11, 0x8b, 0xfd, 0x3b, 0x60, 0x07 } };

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    return DefWindowProcA(h, m, w, l);
}

static int fail(const char *what, HRESULT hr)
{
    printf("d2drect: %s %08lx\n", what, hr);
    fflush(stdout);
    return 1;
}

/* each access fault said as it happens, caught or not (0150: a DLL whose load faults inside the loader): where
   (module and offset) and what it touched */
static LONG CALLBACK said(EXCEPTION_POINTERS *e)
{
    EXCEPTION_RECORD *r = e->ExceptionRecord;
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        HMODULE m = 0;
        char n[MAX_PATH] = "?";
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)r->ExceptionAddress, &m);
        if (m)
            GetModuleFileNameA(m, n, sizeof n);
        printf("d2drect: fault at %p (%s+0x%llx), %s %p\n", r->ExceptionAddress, n,
               (unsigned long long)((char *)r->ExceptionAddress - (char *)m),
               r->ExceptionInformation[0] ? "writing" : "reading", (void *)r->ExceptionInformation[1]);
#ifdef __i386__
        {   /* (32-bit, 0200: the context's eip and esp, and what looks like return addresses on its stack) */
            CONTEXT *x = e->ContextRecord;
            printf("d2drect: eip %08lx esp %08lx ebp %08lx eax %08lx ecx %08lx edx %08lx\n", x->Eip, x->Esp, x->Ebp,
                   x->Eax, x->Ecx, x->Edx);
            DWORD *sp = (DWORD *)x->Esp;
            for (int i = 0, k = 0; sp && i < 256 && k < 8; i++) {
                HMODULE mm = 0;
                char nn[MAX_PATH];
                if (IsBadReadPtr(sp + i, 4))
                    break;
                if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       (LPCSTR)(ULONG_PTR)sp[i], &mm) && mm && GetModuleFileNameA(mm, nn, sizeof nn)) {
                    printf("d2drect:   esp+%#x: %s+%#lx\n", 4 * i, nn, (unsigned long)(sp[i] - (DWORD)(ULONG_PTR)mm));
                    k++;
                }
            }
        }
#endif
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

int main(void)
{
    AddVectoredExceptionHandler(1, said);
    setvbuf(stdout, 0, _IONBF, 0);   /* (each line out before anything that may go wrong) */
    WNDCLASSA wc = { 0 };
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleA(0);
    wc.lpszClassName = "d2drect";
    RegisterClassA(&wc);
    RECT r = { 0, 0, W, H };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hw = CreateWindowA("d2drect", "NOT d2d1 rectangle", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 60, 60,
                            r.right - r.left, r.bottom - r.top, 0, 0, wc.hInstance, 0);

    DXGI_SWAP_CHAIN_DESC sd = { 0 };
    sd.BufferDesc.Width = W;
    sd.BufferDesc.Height = H;
    sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;   /* (Direct2D's format) */
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 1;
    sd.OutputWindow = hw;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    static const D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    IDXGISwapChain *sc;
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(0, D3D_DRIVER_TYPE_HARDWARE, 0, D3D11_CREATE_DEVICE_BGRA_SUPPORT, want, 3,
                                               D3D11_SDK_VERSION, &sd, &sc, &dev, 0, &ctx);
    if (FAILED(hr))
        return fail("device", hr);

    ID2D1Factory *f;
    if (FAILED(hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &iid_factory, 0, (void **)&f)))
        return fail("factory", hr);
    IDXGISurface *surf;
    ID3D11Texture2D *back;
    IDXGISwapChain_GetBuffer(sc, 0, &IID_IDXGISurface, (void **)&surf);
    IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&back);
    D2D1_RENDER_TARGET_PROPERTIES rp = { D2D1_RENDER_TARGET_TYPE_DEFAULT,
                                         { DXGI_FORMAT_UNKNOWN, D2D1_ALPHA_MODE_PREMULTIPLIED }, 96, 96,
                                         D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT };
    ID2D1RenderTarget *rt;
    if (FAILED(hr = ID2D1Factory_CreateDxgiSurfaceRenderTarget(f, surf, &rp, &rt)))
        return fail("render target", hr);
    ID2D1SolidColorBrush *red;
    D2D1_COLOR_F cred = { 1, 0, 0, 1 }, cblue = { 0, 0, 1, 1 };
    ID2D1RenderTarget_CreateSolidColorBrush(rt, &cred, 0, &red);
    ID2D1RenderTarget_BeginDraw(rt);
    ID2D1RenderTarget_Clear(rt, &cblue);
    D2D1_RECT_F box = { 64, 64, 192, 192 };
    ID2D1RenderTarget_FillRectangle(rt, &box, (ID2D1Brush *)red);
    if (FAILED(hr = ID2D1RenderTarget_EndDraw(rt, 0, 0)))
        return fail("EndDraw", hr);
    printf("d2drect: drawn\n");

    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D *st;
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11Texture2D_GetDesc(back, &d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    if (FAILED(hr = ID3D11Device_CreateTexture2D(dev, &d, 0, &st)))
        return fail("staging", hr);
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)back);
    if (FAILED(hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m)))
        return fail("map", hr);
    const unsigned char *mid = (const unsigned char *)m.pData + H / 2 * m.RowPitch + W / 2 * 4;   /* (B8G8R8A8) */
    const unsigned char *cor = (const unsigned char *)m.pData + 4 * m.RowPitch + 4 * 4;
    unsigned vm = mid[2] << 16 | mid[1] << 8 | mid[0], vc = cor[2] << 16 | cor[1] << 8 | cor[0];
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
    IDXGISwapChain_Present(sc, 0, 0);
    printf("d2drect: middle %06x corner %06x\n", vm, vc);
    int ok = vm == 0xff0000 && vc == 0x0000ff;
    printf("d2drect: %s\n", ok ? "ok" : "wrong picture");
    fflush(stdout);
    return ok ? 0 : 1;
}
