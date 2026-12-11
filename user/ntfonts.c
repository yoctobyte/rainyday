/* ntfonts: fonts a program adds (ticket 0103). A face no system has (Source Sans Pro, from ReactOS's
   CD, staged outside its Fonts folder) added privately from its file, then from memory: each time the
   face is found by name (its file's bytes: GetFontData), enumerated, described (GetFontResourceInfoW, as fontview asks), and draws, and
   unlike Tahoma; removed, the name falls back again.
   ntfonts FILE */
#include <windows.h>
#include <stdio.h>

typedef BOOL(WINAPI *info_fn)(LPCWSTR, DWORD *, void *, DWORD);

static HDC dc;
static HBITMAP bm;
static unsigned char *px;

/* the face a name gives: its file's size (GetTextFace says the name asked, here as on Windows' substitutes) */
static long face_of(const wchar_t *name)
{
    HFONT f = CreateFontW(-24, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, name);
    HGDIOBJ old = SelectObject(dc, f);
    long size = (long)GetFontData(dc, 0, 0, 0, 0);
    SelectObject(dc, old);
    DeleteObject(f);
    return size;
}

/* "Hamburgefonts" drawn in the face: its ink (pixels not white) and a hash of them */
static void draw(const wchar_t *name, int *ink, unsigned *hash)
{
    HFONT f = CreateFontW(-24, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, name);
    HGDIOBJ old = SelectObject(dc, f);
    RECT r = { 0, 0, 240, 40 };
    FillRect(dc, &r, GetStockObject(WHITE_BRUSH));
    SetBkMode(dc, TRANSPARENT);
    TextOutW(dc, 2, 4, L"Hamburgefonts", 13);
    GdiFlush();
    SelectObject(dc, old);
    DeleteObject(f);
    *ink = 0, *hash = 2166136261u;
    for (int i = 0; i < 240 * 40; i++) {
        unsigned v = px[i * 4] | px[i * 4 + 1] << 8 | px[i * 4 + 2] << 16;
        if (v != 0xFFFFFF)
            (*ink)++;
        *hash = (*hash ^ v) * 16777619u;
    }
}

static int CALLBACK enum_cb(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD type, LPARAM p)
{
    (void)lf, (void)tm, (void)type;
    (*(int *)p)++;
    return 1;
}

static int enumerated(void)
{
    LOGFONTW lf = { 0 };
    lf.lfCharSet = DEFAULT_CHARSET;
    lstrcpyW(lf.lfFaceName, L"Source Sans Pro");
    int n = 0;
    EnumFontFamiliesExW(dc, &lf, enum_cb, (LPARAM)&n, 0);
    return n;
}

static void check(const char *how, const wchar_t *file)
{
    printf("ntfonts: %s: face of %ld bytes, enumerated %d\n", how, face_of(L"Source Sans Pro"), enumerated());
    int ink, tink;
    unsigned h, th;
    draw(L"Source Sans Pro", &ink, &h);
    draw(L"Tahoma", &tink, &th);
    printf("ntfonts: %s: drawn, ink %s, unlike Tahoma's %d\n", how, ink > 200 ? "yes" : "no", h != th);
    if (file) {
        info_fn info = (info_fn)(void *)GetProcAddress(GetModuleHandleA("gdi32.dll"), "GetFontResourceInfoW");
        LOGFONTW lfs[8] = { 0 };
        wchar_t title[128] = { 0 };
        DWORD n = sizeof lfs, tn = sizeof title;
        BOOL a = info && info(file, &n, lfs, 2), b = info && info(file, &tn, title, 1);
        printf("ntfonts: %s: resource info %d: %lu LOGFONTs, the first %ls weight %ld; title %d: %ls\n", how, a,
               (unsigned long)(n / sizeof(LOGFONTW)), lfs[0].lfFaceName, (long)lfs[0].lfWeight, b, title);
    }
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    wchar_t file[MAX_PATH];
    MultiByteToWideChar(CP_ACP, 0, argv[1], -1, file, MAX_PATH);
    dc = CreateCompatibleDC(0);
    BITMAPINFO bi = { { sizeof bi.bmiHeader, 240, -40, 1, 32, BI_RGB } };
    bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, 0, 0);
    SelectObject(dc, bm);

    printf("ntfonts: before: face of %ld bytes, enumerated %d\n", face_of(L"Source Sans Pro"), enumerated());

    int n = AddFontResourceExW(file, FR_PRIVATE, 0);
    printf("ntfonts: AddFontResourceEx %d\n", n);
    check("file", file);
    printf("ntfonts: RemoveFontResourceEx %d\n", RemoveFontResourceExW(file, FR_PRIVATE, 0));
    printf("ntfonts: removed: face of %ld bytes, enumerated %d\n", face_of(L"Source Sans Pro"), enumerated());

    HANDLE fh = CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
    DWORD size = GetFileSize(fh, 0), got = 0;
    void *bytes = HeapAlloc(GetProcessHeap(), 0, size);
    ReadFile(fh, bytes, size, &got, 0);
    CloseHandle(fh);
    DWORD faces = 0;
    HANDLE mem = AddFontMemResourceEx(bytes, got, 0, &faces);
    printf("ntfonts: AddFontMemResourceEx %s, %lu faces (file %lu bytes)\n", mem ? "a handle" : "none",
           (unsigned long)faces, (unsigned long)got);
    check("memory", 0);
    printf("ntfonts: RemoveFontMemResourceEx %d\n", RemoveFontMemResourceEx(mem));
    printf("ntfonts: removed: face of %ld bytes, enumerated %d\n", face_of(L"Source Sans Pro"), enumerated());
    printf("ntfonts: done\n");
    return 0;
}
