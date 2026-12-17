/* sdlrender (0152): SDL 2's renderer on a named backend (direct3d11, direct3d, opengl, software), as programs
   built on SDL draw: a 200x150 window cleared blue, a red rectangle in its middle, presented for a few seconds;
   the picture read back through the renderer (SDL_RenderReadPixels) at the middle and a corner.
   Prints the backend SDL took and "ok" when it is the one asked for and both pixels are right.
     sdlrender.exe BACKEND [SECONDS [fast]]   (fast: no delay between frames, the frame rate printed, NOT_PROF reset
   at the start and dumped at the end: the frame path's cost, 0155) */
#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

static unsigned pixel(SDL_Renderer *r, int x, int y)
{
    SDL_Rect at = { x, y, 1, 1 };
    Uint32 p = 0;
    if (SDL_RenderReadPixels(r, &at, SDL_PIXELFORMAT_RGB888, &p, 4))
        return 0xFFFFFFFFu;
    return p & 0xFFFFFF;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    const char *want = argc > 1 ? argv[1] : "direct3d11";
    int secs = argc > 2 ? atoi(argv[2]) : 3;
    int fast = argc > 3 && !strcmp(argv[3], "fast");
    SDL_SetMainReady();
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, want);
    if (SDL_Init(SDL_INIT_VIDEO)) {
        printf("sdlrender: SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    char title[64];
    snprintf(title, sizeof title, "SDL %s", want);
    SDL_Window *w = SDL_CreateWindow(title, 40, 40, 200, 150, SDL_WINDOW_SHOWN);
    if (!w) {
        printf("sdlrender: SDL_CreateWindow: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Renderer *r = SDL_CreateRenderer(w, -1, 0);
    if (!r) {
        printf("sdlrender: SDL_CreateRenderer: %s\n", SDL_GetError());
        return 1;
    }
    SDL_RendererInfo info;
    SDL_GetRendererInfo(r, &info);
    printf("sdlrender: renderer %s\n", info.name);
    unsigned mid = 0, corner = 0;
    if (fast)
        OutputDebugStringA("not-prof-reset");
    Uint32 start = SDL_GetTicks(), end = start + (Uint32)secs * 1000;
    int frames = 0;
    do {
        SDL_Event e;
        while (SDL_PollEvent(&e))
            ;
        SDL_SetRenderDrawColor(r, 0, 0, 255, 255);
        SDL_RenderClear(r);
        SDL_SetRenderDrawColor(r, 255, 0, 0, 255);
        SDL_Rect box = { 60, 40, 80, 70 };
        SDL_RenderFillRect(r, &box);
        if (!frames) {      /* (read back before presenting: the back buffer's contents after are undefined) */
            mid = pixel(r, 100, 75);
            corner = pixel(r, 5, 5);
        }
        SDL_RenderPresent(r);
        frames++;
        if (!fast)
            SDL_Delay(30);
    } while (SDL_GetTicks() < end);
    if (fast) {
        Uint32 ms = SDL_GetTicks() - start;
        OutputDebugStringA("not-prof-dump");
        printf("sdlrender: %.2f ms a frame (%d in %u ms)\n", ms ? (double)ms / frames : 0.0, frames, ms);
    }
    printf("sdlrender: %d frames; at the middle %06x, at a corner %06x\n", frames, mid, corner);
    int ok = !strcmp(info.name, want) && mid == 0xff0000 && corner == 0x0000ff;
    SDL_DestroyRenderer(r);
    SDL_DestroyWindow(w);
    SDL_Quit();
    printf("sdlrender: %s\n", ok ? "ok" : "differs");
    return ok ? 0 : 1;
}
