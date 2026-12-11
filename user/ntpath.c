/* ntpath: GDI paths under NOT (0115), on a memory DC, read back with GetPixel:
   - BeginPath, a triangle (Polygon), EndPath, FillPath: red inside, not outside;
   - two nested squares, ALTERNATE: a hole; WINDING: none;
   - PolyDraw's Bezier in a path, StrokeAndFillPath; PathToRegion's box; SelectClipPath clipping a fill;
   - PolyDraw outside a path: a line drawn, the current position at its end.
   Prints "ntpath: ok N" or what failed. */
#include <windows.h>
#include <stdio.h>

static int bad;
#define CHECK(c, ...) do { if (!(c)) { printf("ntpath: FAIL " __VA_ARGS__); printf("\n"); bad++; } } while (0)

static void clear(HDC dc)
{
    RECT r = { 0, 0, 100, 100 };
    FillRect(dc, &r, (HBRUSH)GetStockObject(WHITE_BRUSH));
}

int main(void)
{
    HDC dc = CreateCompatibleDC(0);
    HDC screen = GetDC(0);
    HBITMAP bm = CreateCompatibleBitmap(screen, 100, 100);
    ReleaseDC(0, screen);
    SelectObject(dc, bm);
    HBRUSH red = CreateSolidBrush(RGB(255, 0, 0));
    SelectObject(dc, red);
    SelectObject(dc, GetStockObject(NULL_PEN));

    clear(dc);
    POINT tri[3] = { { 10, 10 }, { 90, 10 }, { 50, 90 } };
    CHECK(BeginPath(dc), "BeginPath");
    Polygon(dc, tri, 3);
    CHECK(GetPixel(dc, 50, 30) == RGB(255, 255, 255), "a path's Polygon drew (%06lx)", GetPixel(dc, 50, 30));
    CHECK(EndPath(dc), "EndPath");
    CHECK(FillPath(dc), "FillPath");
    CHECK(GetPixel(dc, 50, 30) == RGB(255, 0, 0), "the triangle's inside not red (%06lx)", GetPixel(dc, 50, 30));
    CHECK(GetPixel(dc, 15, 80) == RGB(255, 255, 255), "outside it painted (%06lx)", GetPixel(dc, 15, 80));
    CHECK(!FillPath(dc), "a used path filled again");

    for (int mode = ALTERNATE; mode <= WINDING; mode++) {
        clear(dc);
        SetPolyFillMode(dc, mode);
        POINT outer[4] = { { 10, 10 }, { 90, 10 }, { 90, 90 }, { 10, 90 } };
        POINT inner[4] = { { 30, 30 }, { 70, 30 }, { 70, 70 }, { 30, 70 } };
        BeginPath(dc);
        Polygon(dc, outer, 4);
        Polygon(dc, inner, 4);
        EndPath(dc);
        FillPath(dc);
        COLORREF mid = GetPixel(dc, 50, 50), ring = GetPixel(dc, 20, 50);
        CHECK(ring == RGB(255, 0, 0), "mode %d: the ring not red (%06lx)", mode, ring);
        CHECK(mid == (mode == ALTERNATE ? RGB(255, 255, 255) : RGB(255, 0, 0)), "mode %d: the middle %06lx", mode, mid);
    }
    SetPolyFillMode(dc, ALTERNATE);

    clear(dc);                          /* (a lens: a Bezier out and a line back) */
    POINT bz[4] = { { 10, 50 }, { 30, 0 }, { 70, 0 }, { 90, 50 } };
    BYTE ty[4] = { PT_MOVETO, PT_BEZIERTO, PT_BEZIERTO, PT_BEZIERTO | PT_CLOSEFIGURE };
    BeginPath(dc);
    CHECK(PolyDraw(dc, bz, ty, 4), "PolyDraw in a path");
    EndPath(dc);
    HPEN blue = CreatePen(PS_SOLID, 1, RGB(0, 0, 255));
    SelectObject(dc, blue);
    CHECK(StrokeAndFillPath(dc), "StrokeAndFillPath");
    CHECK(GetPixel(dc, 50, 35) == RGB(255, 0, 0), "the Bezier's inside not red (%06lx)", GetPixel(dc, 50, 35));
    CHECK(GetPixel(dc, 50, 10) == RGB(255, 255, 255), "above the curve painted (%06lx)", GetPixel(dc, 50, 10));
    int edge = 0;
    for (int y = 0; y < 50; y++)
        edge |= GetPixel(dc, 50, y) == RGB(0, 0, 255);
    CHECK(edge, "no blue outline on the curve at x 50");
    SelectObject(dc, GetStockObject(NULL_PEN));

    BeginPath(dc);
    Rectangle(dc, 20, 30, 60, 80);
    EndPath(dc);
    HRGN rg = PathToRegion(dc);
    RECT box = { 0 };
    CHECK(rg && GetRgnBox(rg, &box), "PathToRegion");
    CHECK(box.left == 20 && box.top == 30 && box.right >= 59 && box.right <= 61 && box.bottom >= 79 && box.bottom <= 81,
          "its box %ld,%ld-%ld,%ld", box.left, box.top, box.right, box.bottom);
    DeleteObject(rg);

    clear(dc);
    BeginPath(dc);
    Rectangle(dc, 0, 0, 40, 100);
    EndPath(dc);
    CHECK(SelectClipPath(dc, RGN_COPY), "SelectClipPath");
    RECT all = { 0, 0, 100, 100 };
    FillRect(dc, &all, red);
    SelectClipRgn(dc, 0);
    CHECK(GetPixel(dc, 10, 50) == RGB(255, 0, 0) && GetPixel(dc, 80, 50) == RGB(255, 255, 255),
          "the clip path: in %06lx, out %06lx", GetPixel(dc, 10, 50), GetPixel(dc, 80, 50));

    clear(dc);                          /* (no path: PolyDraw draws, and moves the position) */
    SelectObject(dc, blue);
    MoveToEx(dc, 10, 20, 0);
    POINT ln[1] = { { 90, 20 } };
    BYTE lt[1] = { PT_LINETO };
    CHECK(PolyDraw(dc, ln, lt, 1), "PolyDraw drawing");
    POINT at;
    GetCurrentPositionEx(dc, &at);
    CHECK(GetPixel(dc, 50, 20) == RGB(0, 0, 255), "PolyDraw's line missing (%06lx)", GetPixel(dc, 50, 20));
    CHECK(at.x == 90 && at.y == 20, "the position %ld,%ld", at.x, at.y);

    printf(bad ? "ntpath: %d failed\n" : "ntpath: ok %d\n", bad ? bad : 15);
    return bad != 0;
}
