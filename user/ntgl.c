/* ntgl: OpenGL in a window (ticket 0104). A red triangle on blue, double-buffered, through opengl32
   (ReactOS's software GL when no ICD; a host's GL where there is one). Prints what GL says it is, and
   what the window then shows at the triangle's middle and a corner (GetPixel, from the window's DC:
   what was swapped to it).
   ntgl [SECONDS]   (the window kept that long: a picture's time) */
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(w, m, wp, lp);
}

static void frame(void)
{
    glViewport(0, 0, 200, 150);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0);
    glVertex2f(-0.8f, -0.8f);
    glVertex2f(0.8f, -0.8f);
    glVertex2f(0, 0.8f);
    glEnd();
    glFinish();
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);      /* (each line out at once: a crash keeps what came before) */
    WNDCLASSW wc = { CS_OWNDC, proc, 0, 0, GetModuleHandleW(0), 0, LoadCursor(0, IDC_ARROW), 0, 0, L"ntgl" };
    RegisterClassW(&wc);
    RECT r = { 0, 0, 200, 150 };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND w = CreateWindowW(L"ntgl", L"ntgl", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 20, 20, r.right - r.left,
                           r.bottom - r.top, 0, 0, wc.hInstance, 0);
    HDC dc = GetDC(w);
    PIXELFORMATDESCRIPTOR pfd = { sizeof pfd, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER,
                                  PFD_TYPE_RGBA, 32 };
    pfd.cDepthBits = 16;
    int pf = ChoosePixelFormat(dc, &pfd);
    BOOL set = SetPixelFormat(dc, pf, &pfd);
    HGLRC rc = wglCreateContext(dc);
    BOOL cur = wglMakeCurrent(dc, rc);
    printf("ntgl: pixel format %d, set %d, context %s, current %d\n", pf, set, rc ? "made" : "none", cur);
    if (!cur)
        return 1;
    printf("ntgl: %s; %s; %s\n", glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION));
    MSG m;
    while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE))
        DispatchMessageW(&m);
    frame();
    unsigned char px[4] = { 0 };
    glReadPixels(100, 60, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    printf("ntgl: back buffer at the middle %u,%u,%u\n", px[0], px[1], px[2]);
    printf("ntgl: SwapBuffers %d, glGetError %u\n", SwapBuffers(dc), glGetError());
    COLORREF mid = GetPixel(dc, 100, 90), corner = GetPixel(dc, 3, 3);
    printf("ntgl: window at the middle %06lx, at a corner %06lx\n", (unsigned long)mid, (unsigned long)corner);
    DWORD end = GetTickCount() + (argc > 1 ? atoi(argv[1]) : 0) * 1000u;
    while (GetTickCount() < end) {
        while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE))
            DispatchMessageW(&m);
        frame();
        SwapBuffers(dc);
        Sleep(100);
    }
    wglMakeCurrent(0, 0);
    wglDeleteContext(rc);
    ReleaseDC(w, dc);
    printf("ntgl: done\n");
    return 0;
}
