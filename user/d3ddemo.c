/* d3ddemo: a small Direct3D 9 demo (ticket 0119), as a game draws: a lit, textured cube turning in a game loop
   (PeekMessage, timed by QueryPerformanceCounter), from a vertex and an index buffer, a texture made here, a depth
   buffer, fixed-function lighting; a red square drawn behind it, which the depth test must hide. Through ReactOS's
   d3d9 (Wine's, wined3d) over Mesa's opengl32 (softpipe). It reads its own frames back (GetRenderTargetData) and
   prints what it saw: the cube drawn and lit, the square hidden, the picture moving between frames, its frame rate.
   d3ddemo [SECONDS]   (default 20: then it ends; its window: "NOT d3d9 demo") */
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 320
#define H 240

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_DESTROY)
        PostQuitMessage(0);
    return DefWindowProcW(w, m, wp, lp);
}

struct vtx { float x, y, z, nx, ny, nz, u, v; };
#define FVF (D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX1)
struct tvtx { float x, y, z, rhw; DWORD c; };

static void ident(D3DMATRIX *m)
{
    memset(m, 0, sizeof *m);
    m->_11 = m->_22 = m->_33 = m->_44 = 1;
}

static void mul(D3DMATRIX *o, const D3DMATRIX *a, const D3DMATRIX *b)
{
    D3DMATRIX r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            float s = 0;
            for (int k = 0; k < 4; k++)
                s += a->m[i][k] * b->m[k][j];
            r.m[i][j] = s;
        }
    *o = r;
}

/* the cube's 24 vertices (4 a face, each face its normal) and 36 indices */
static void cube(struct vtx *v, WORD *ix)
{
    static const float n[6][3] = { { 0, 0, -1 }, { 0, 0, 1 }, { -1, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 } };
    for (int f = 0; f < 6; f++) {
        float nx = n[f][0], ny = n[f][1], nz = n[f][2];
        float ux = ny ? 1 : nz ? (nz < 0 ? 1 : -1) : 0, uy = 0, uz = nx ? (nx < 0 ? -1 : 1) : 0;   /* (a face's u) */
        float vx = ny * uz - nz * uy, vy = nz * ux - nx * uz, vz = nx * uy - ny * ux;          /* (and v: n x u) */
        for (int c = 0; c < 4; c++) {
            float su = c == 1 || c == 2 ? 1 : -1, sv = c >= 2 ? 1 : -1;
            struct vtx *p = &v[f * 4 + c];
            p->x = nx + su * ux + sv * vx, p->y = ny + su * uy + sv * vy, p->z = nz + su * uz + sv * vz;
            p->nx = nx, p->ny = ny, p->nz = nz;
            p->u = (su + 1) / 2, p->v = (sv + 1) / 2;
        }
        WORD b = (WORD)(f * 4);
        WORD t[6] = { b, (WORD)(b + 1), (WORD)(b + 2), b, (WORD)(b + 2), (WORD)(b + 3) };
        memcpy(ix + f * 6, t, sizeof t);
    }
}

static DWORD px(const D3DLOCKED_RECT *l, int x, int y)
{
    return ((const DWORD *)((const BYTE *)l->pBits + y * l->Pitch))[x] & 0xFFFFFF;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    int secs = argc > 1 ? atoi(argv[1]) : 20;
    WNDCLASSW wc = { 0, proc, 0, 0, GetModuleHandleW(0), 0, LoadCursor(0, IDC_ARROW), 0, 0, L"d3ddemo" };
    RegisterClassW(&wc);
    RECT r = { 0, 0, W, H };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND w = CreateWindowW(L"d3ddemo", L"NOT d3d9 demo", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 20, 20, r.right - r.left,
                           r.bottom - r.top, 0, 0, wc.hInstance, 0);
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d) {
        printf("d3ddemo: no Direct3D 9\n");
        return 1;
    }
    D3DPRESENT_PARAMETERS pp = { 0 };
    pp.Windowed = TRUE, pp.SwapEffect = D3DSWAPEFFECT_DISCARD, pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferWidth = W, pp.BackBufferHeight = H;
    pp.EnableAutoDepthStencil = TRUE, pp.AutoDepthStencilFormat = D3DFMT_D24S8;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    IDirect3DDevice9 *d = 0;
    HRESULT h = IDirect3D9_CreateDevice(d3d, 0, D3DDEVTYPE_HAL, w, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &d);
    printf("d3ddemo: device %08lx\n", (unsigned long)h);
    if (FAILED(h))
        return 1;
    /* the geometry: a vertex and an index buffer */
    struct vtx cv[24];
    WORD ci[36];
    cube(cv, ci);
    IDirect3DVertexBuffer9 *vb = 0;
    IDirect3DIndexBuffer9 *ib = 0;
    void *p;
    if (FAILED(IDirect3DDevice9_CreateVertexBuffer(d, sizeof cv, D3DUSAGE_WRITEONLY, FVF, D3DPOOL_MANAGED, &vb, 0)) ||
        FAILED(IDirect3DDevice9_CreateIndexBuffer(d, sizeof ci, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_MANAGED, &ib, 0))) {
        printf("d3ddemo: no buffers\n");
        return 1;
    }
    IDirect3DVertexBuffer9_Lock(vb, 0, 0, &p, 0), memcpy(p, cv, sizeof cv), IDirect3DVertexBuffer9_Unlock(vb);
    IDirect3DIndexBuffer9_Lock(ib, 0, 0, &p, 0), memcpy(p, ci, sizeof ci), IDirect3DIndexBuffer9_Unlock(ib);
    /* the texture: a green and white checkerboard */
    IDirect3DTexture9 *tx = 0;
    D3DLOCKED_RECT lr;
    if (FAILED(IDirect3DDevice9_CreateTexture(d, 64, 64, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tx, 0)) ||
        FAILED(IDirect3DTexture9_LockRect(tx, 0, &lr, 0, 0))) {
        printf("d3ddemo: no texture\n");
        return 1;
    }
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++)
            ((DWORD *)((BYTE *)lr.pBits + y * lr.Pitch))[x] = ((x / 8 + y / 8) & 1) ? 0xFFFFFFFF : 0xFF20C020;
    IDirect3DTexture9_UnlockRect(tx, 0);
    /* the camera, the light */
    D3DMATRIX view, proj;
    ident(&view);
    view._43 = 4;                       /* (the eye at z -4, looking along +z) */
    float zn = 1, zf = 10, fy = 1 / tanf(0.5f);
    memset(&proj, 0, sizeof proj);
    proj._11 = fy * H / W, proj._22 = fy, proj._33 = zf / (zf - zn), proj._34 = 1, proj._43 = -zn * zf / (zf - zn);
    IDirect3DDevice9_SetTransform(d, D3DTS_VIEW, &view);
    IDirect3DDevice9_SetTransform(d, D3DTS_PROJECTION, &proj);
    D3DLIGHT9 li = { 0 };
    li.Type = D3DLIGHT_DIRECTIONAL;
    li.Diffuse.r = li.Diffuse.g = li.Diffuse.b = 1;
    li.Direction.x = 0.3f, li.Direction.y = -0.4f, li.Direction.z = 1;
    D3DMATERIAL9 mt = { 0 };
    mt.Diffuse.r = mt.Diffuse.g = mt.Diffuse.b = mt.Diffuse.a = 1;
    mt.Ambient = mt.Diffuse;
    IDirect3DDevice9_SetLight(d, 0, &li);
    IDirect3DDevice9_LightEnable(d, 0, TRUE);
    IDirect3DDevice9_SetMaterial(d, &mt);
    IDirect3DDevice9_SetRenderState(d, D3DRS_LIGHTING, TRUE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_AMBIENT, 0xFF404040);
    IDirect3DDevice9_SetRenderState(d, D3DRS_ZENABLE, D3DZB_TRUE);
    IDirect3DSurface9 *sys = 0;
    IDirect3DDevice9_CreateOffscreenPlainSurface(d, W, H, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, 0);
    LARGE_INTEGER f, t0, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    int frames = 0, lit = 0, hidden = 0, moved = 0, clear_ok = 0, bad = 0;
    unsigned sum[2] = { 0, 0 };
    MSG m;
    for (;;) {
        while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT)
                goto out;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        QueryPerformanceCounter(&t);
        double s = (double)(t.QuadPart - t0.QuadPart) / (double)f.QuadPart;
        if (s > secs)
            break;
        float a = 0.6f + 0.15f * (float)frames;   /* (by frame, not time: the same pictures however fast) */
        D3DMATRIX ry, rx, wm;
        ident(&ry), ident(&rx);
        ry._11 = ry._33 = cosf(a), ry._13 = -sinf(a), ry._31 = sinf(a);
        rx._22 = rx._33 = cosf(a * 0.7f), rx._23 = sinf(a * 0.7f), rx._32 = -sinf(a * 0.7f);
        mul(&wm, &ry, &rx);
        IDirect3DDevice9_Clear(d, 0, 0, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF202040, 1, 0);
        IDirect3DDevice9_BeginScene(d);
        IDirect3DDevice9_SetTransform(d, D3DTS_WORLD, &wm);
        IDirect3DDevice9_SetRenderState(d, D3DRS_LIGHTING, TRUE);
        IDirect3DDevice9_SetTexture(d, 0, (IDirect3DBaseTexture9 *)tx);
        IDirect3DDevice9_SetFVF(d, FVF);
        IDirect3DDevice9_SetStreamSource(d, 0, vb, 0, sizeof(struct vtx));
        IDirect3DDevice9_SetIndices(d, ib);
        if (FAILED(IDirect3DDevice9_DrawIndexedPrimitive(d, D3DPT_TRIANGLELIST, 0, 0, 24, 0, 12)))
            bad++;
        /* behind it (depth 0.99), the red square: hidden where the cube is */
        static const struct tvtx q[4] = { { W / 2 - 20, H / 2 - 20, 0.99f, 1, 0xFFFF0000 }, { W / 2 + 20, H / 2 - 20, 0.99f, 1, 0xFFFF0000 },
                                          { W / 2 - 20, H / 2 + 20, 0.99f, 1, 0xFFFF0000 }, { W / 2 + 20, H / 2 + 20, 0.99f, 1, 0xFFFF0000 } };
        IDirect3DDevice9_SetTexture(d, 0, 0);
        IDirect3DDevice9_SetRenderState(d, D3DRS_LIGHTING, FALSE);
        IDirect3DDevice9_SetFVF(d, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        if (FAILED(IDirect3DDevice9_DrawPrimitiveUP(d, D3DPT_TRIANGLESTRIP, 2, q, sizeof q[0])))
            bad++;
        IDirect3DDevice9_EndScene(d);
        if ((frames == 10 || frames == 20) && sys) {   /* (two frames read back) */
            IDirect3DSurface9 *bb = 0;
            IDirect3DDevice9_GetBackBuffer(d, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
            if (bb && SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(d, bb, sys)) &&
                SUCCEEDED(IDirect3DSurface9_LockRect(sys, &lr, 0, D3DLOCK_READONLY))) {
                DWORD c = px(&lr, W / 2, H / 2), k = px(&lr, 2, 2);
                int rr = c >> 16 & 255, gg = c >> 8 & 255, b = c & 255;
                printf("d3ddemo: frame %d: middle %06lx, corner %06lx\n", frames, (unsigned long)c, (unsigned long)k);
                lit += (gg > 60 && !(rr > 200 && gg < 60 && b < 60)) ? 1 : 0;   /* (the cube: green or white, lit) */
                hidden += !(rr > 200 && gg < 60 && b < 60);
                clear_ok += k == 0x202040;
                for (int y = H / 2 - 40; y < H / 2 + 40; y++)
                    for (int x = W / 2 - 40; x < W / 2 + 40; x++)
                        sum[frames == 20] = sum[frames == 20] * 31 + px(&lr, x, y);
                IDirect3DSurface9_UnlockRect(sys);
            }
            if (bb)
                IDirect3DSurface9_Release(bb);
        }
        if (FAILED(IDirect3DDevice9_Present(d, 0, 0, 0, 0)))
            bad++;
        frames++;
    }
out:
    QueryPerformanceCounter(&t);
    double s = (double)(t.QuadPart - t0.QuadPart) / (double)f.QuadPart;
    moved = sum[0] != sum[1];
    printf("d3ddemo: %d frames in %.1f s (%.1f a second), %d calls failed\n", frames, s, frames / s, bad);
    printf("d3ddemo: cube lit %d/2, square hidden %d/2, background %d/2, moving %d\n", lit, hidden, clear_ok, moved);
    if (frames > 20 && !bad && lit == 2 && hidden == 2 && clear_ok == 2 && moved)
        printf("d3ddemo: ok\n");
    return 0;
}
