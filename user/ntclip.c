/* ntclip (0152: SDL sets and reads the cursor's clip): ClipCursor then GetClipCursor gives the rectangle back,
   cut to the screen; ClipCursor(NULL) then gives the whole screen. Prints "ok" when both are right. */
#include <windows.h>
#include <stdio.h>

int main(void)
{
    RECT in = { 10, 20, 300, 200 }, got, scr = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    int ok = ClipCursor(&in) && GetClipCursor(&got) && EqualRect(&got, &in);
    printf("ntclip: set %ld,%ld,%ld,%ld got %ld,%ld,%ld,%ld\n", in.left, in.top, in.right, in.bottom,
           got.left, got.top, got.right, got.bottom);
    ok &= ClipCursor(NULL) && GetClipCursor(&got) && EqualRect(&got, &scr);
    printf("ntclip: freed: %ld,%ld,%ld,%ld (screen %ldx%ld)\n", got.left, got.top, got.right, got.bottom, scr.right, scr.bottom);
    printf("ntclip: %s\n", ok ? "ok" : "differs");
    return ok ? 0 : 1;
}
