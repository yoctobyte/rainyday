/* Direct3D 11 through NOT (ticket 0145): a window with a DXGI swap chain, shaders compiled at run time by
   d3dcompiler_47, a red triangle drawn over a blue clear, read back from the back buffer through a staging
   texture: the triangle's middle must be red, a corner blue. Wine's d3d11, dxgi, d3dcompiler_47 and wined3d
   over Mesa's opengl32. Prints its lines for tools/d3d11-check.sh; exit status 0 when the picture is right.
     x86_64-w64-mingw32-gcc -O2 -o d3d11tri.exe d3d11tri.c -ld3d11 -ld3dcompiler_47 -ldxguid -lgdi32
     d3d11tri.exe [FRAMES [WINEDEBUG]]   (WINEDEBUG: Wine's debug channels, for a child run) */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 256
#define H 256

static const char hlsl[] =
    "float4 vs(float2 p : POSITION) : SV_Position { return float4(p, 0, 1); }\n"
    "float4 ps(float4 p : SV_Position) : SV_Target { return float4(1, 0, 0, 1); }\n";

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    return DefWindowProcA(h, m, w, l);
}

static ID3DBlob *compile(const char *entry, const char *target)
{
    ID3DBlob *code = 0, *err = 0;
    HRESULT hr = D3DCompile(hlsl, sizeof hlsl - 1, "d3d11tri", 0, 0, entry, target, 0, 0, &code, &err);
    if (FAILED(hr)) {
        printf("d3d11tri: D3DCompile %s %08lx %s\n", entry, hr, err ? (char *)ID3D10Blob_GetBufferPointer(err) : "");
        fflush(stdout);
        exit(1);
    }
    return code;
}

/* the back buffer's pixel at (x, y), as 0xRRGGBB */
static unsigned pixel(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *back, int x, int y)
{
    static ID3D11Texture2D *st;
    D3D11_MAPPED_SUBRESOURCE m;
    if (!st) {
        D3D11_TEXTURE2D_DESC d;
        ID3D11Texture2D_GetDesc(back, &d);
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        d.MiscFlags = 0;
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, 0, &st)))
            return ~0u;
    }
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)back);
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m)))
        return ~0u;
    const unsigned char *p = (const unsigned char *)m.pData + y * m.RowPitch + x * 4;   /* (R8G8B8A8) */
    unsigned v = p[0] << 16 | p[1] << 8 | p[2];
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
    return v;
}

int main(int argc, char **argv)
{
    int frames = argc > 1 ? atoi(argv[1]) : 30;
    /* argv[2]: VAR=VALUE@VAR=VALUE... ('@': the suite's APP line goes through a shell) (DXVK_LOG_LEVEL, VK_LOADER_DEBUG, VN_DEBUG): set here, before d3d11.dll
       loads (it is loaded below, not imported); or WINEDEBUG's value, which ntdll reads at the start: so in a child */
    if (argc > 2 && strchr(argv[2], '=')) {
        char list[1024], *v, *next;
        snprintf(list, sizeof list, "%s", argv[2]);
        for (v = list; v && *v; v = next) {
            char *eq;
            next = strchr(v, '@');
            if (next)
                *next++ = 0;
            if ((eq = strchr(v, '=')))
                *eq = 0, SetEnvironmentVariableA(v, eq + 1);
        }
    } else if (argc > 2 && !GetEnvironmentVariableA("WINEDEBUG", 0, 0)) {
        STARTUPINFOA si = { sizeof si };
        PROCESS_INFORMATION pi;
        DWORD st = 1;
        SetEnvironmentVariableA("WINEDEBUG", argv[2]);
        if (!CreateProcessA(0, GetCommandLineA(), 0, 0, TRUE, 0, 0, 0, &si, &pi))
            return 1;
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &st);
        return (int)st;
    }
    WNDCLASSA wc = { 0 };
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleA(0);
    wc.lpszClassName = "d3d11tri";
    RegisterClassA(&wc);
    RECT r = { 0, 0, W, H };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hw = CreateWindowA("d3d11tri", "NOT d3d11 triangle", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40, 40,
                            r.right - r.left, r.bottom - r.top, 0, 0, wc.hInstance, 0);

    DXGI_SWAP_CHAIN_DESC sd = { 0 };
    sd.BufferDesc.Width = W;
    sd.BufferDesc.Height = H;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 1;
    sd.OutputWindow = hw;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    static const D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0,
        D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_2, D3D_FEATURE_LEVEL_9_1 };   /* (9_x: Direct3D 11 on a GPU of
                                                    Direct3D 9's kind, as softpipe is to wined3d; a real GPU gives 11_0) */
    D3D_FEATURE_LEVEL got = 0;
    IDXGISwapChain *sc = 0;
    ID3D11Device *dev = 0;
    ID3D11DeviceContext *ctx = 0;
    PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN create = 0;
    HMODULE d3d11 = LoadLibraryA("d3d11.dll");
    if (d3d11)
        create = (PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN)(void *)GetProcAddress(d3d11, "D3D11CreateDeviceAndSwapChain");
    if (!create) {
        printf("d3d11tri: no d3d11.dll (%lu)\n", GetLastError());
        return 1;
    }
    HRESULT hr = create(0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, want, sizeof want / sizeof *want, D3D11_SDK_VERSION, &sd,
                                               &sc, &dev, &got, &ctx);
    printf("d3d11tri: device %08lx\n", hr);
    if (FAILED(hr)) {
        fflush(stdout);
        return 1;
    }
    printf("d3d11tri: feature level %x\n", got);

    ID3D11Texture2D *back;
    ID3D11RenderTargetView *rtv;
    IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&back);
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)back, 0, &rtv);

    int l9 = got < D3D_FEATURE_LEVEL_10_0;   /* (9_x: shader model 4's level-9 profiles) */
    ID3DBlob *vsb = compile("vs", l9 ? "vs_4_0_level_9_1" : "vs_4_0"), *psb = compile("ps", l9 ? "ps_4_0_level_9_1" : "ps_4_0");
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    ID3D11InputLayout *il;
    const char *step = "vertex shader";
    hr = ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), 0, &vs);
    if (SUCCEEDED(hr) && (step = "pixel shader"))
        hr = ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), 0, &ps);
    D3D11_INPUT_ELEMENT_DESC ie = { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
    if (SUCCEEDED(hr) && (step = "input layout"))
        hr = ID3D11Device_CreateInputLayout(dev, &ie, 1, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), &il);
    static const float tri[] = { -0.8f, -0.8f, 0.0f, 0.8f, 0.8f, -0.8f };   /* (clockwise: front-facing) */
    D3D11_BUFFER_DESC bd = { sizeof tri, D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0 };
    D3D11_SUBRESOURCE_DATA init = { tri, 0, 0 };
    ID3D11Buffer *vb = 0;
    if (SUCCEEDED(hr) && (step = "vertex buffer"))
        hr = ID3D11Device_CreateBuffer(dev, &bd, &init, &vb);
    if (FAILED(hr))
        printf("d3d11tri: %s failed\n", step);
    printf("d3d11tri: shaders and buffer %08lx\n", hr);
    if (FAILED(hr)) {
        fflush(stdout);
        return 1;
    }

    D3D11_VIEWPORT vp = { 0, 0, W, H, 0, 1 };
    UINT stride = 8, off = 0;
    static const float blue[4] = { 0, 0, 1, 1 };
    unsigned mid = 0, corner = 0;
    DWORD t0 = GetTickCount();
    for (int f = 0; f < frames; f++) {
        MSG m;
        while (PeekMessageA(&m, 0, 0, 0, PM_REMOVE))
            DispatchMessageA(&m);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, 0);
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
        ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, blue);
        ID3D11DeviceContext_IASetInputLayout(ctx, il);
        ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &vb, &stride, &off);
        ID3D11DeviceContext_VSSetShader(ctx, vs, 0, 0);
        ID3D11DeviceContext_PSSetShader(ctx, ps, 0, 0);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
        if (f == frames - 1) {   /* (read before Present: a DISCARD buffer's contents end there) */
            mid = pixel(dev, ctx, back, W / 2, H / 2);
            corner = pixel(dev, ctx, back, 4, 4);
        }
        IDXGISwapChain_Present(sc, 0, 0);
    }
    printf("d3d11tri: %d frames in %lu ms\n", frames, GetTickCount() - t0);
    printf("d3d11tri: middle %06x corner %06x\n", mid, corner);
    int ok = mid == 0xff0000 && corner == 0x0000ff;
    printf("d3d11tri: %s\n", ok ? "ok" : "wrong picture");
    fflush(stdout);
    return ok ? 0 : 1;
}
