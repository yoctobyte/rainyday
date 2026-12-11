/* ntico: icons out of another program's resources, as Notepad++ loads
   its own (0106): each icon group loaded at 16x16 and 32x32 with
   LoadImageW, the failures told with the group's entries (size, depth,
   PNG or DIB).

   ntico PROGRAM.exe [MAX]
   Build: x86_64-w64-mingw32-gcc -O1 -o ntico.exe ntico.c */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

#pragma pack(push, 2)
typedef struct { BYTE w, h, colors, res; WORD planes, bpp; DWORD bytes; WORD id; } GRPENTRY;
typedef struct { WORD res, type, count; GRPENTRY e[1]; } GRPDIR;
#pragma pack(pop)

static HMODULE mod;
static int tried, failed, shown, max_ = 400;

static void tell(LPCWSTR name)
{
    HRSRC r = FindResourceW(mod, name, (LPCWSTR)RT_GROUP_ICON);
    GRPDIR *g = r ? LockResource(LoadResource(mod, r)) : 0;
    if (!g)
        return;
    for (int i = 0; i < g->count && i < 8; i++) {
        HRSRC ri = FindResourceW(mod, MAKEINTRESOURCEW(g->e[i].id), (LPCWSTR)RT_ICON);
        BYTE *b = ri ? LockResource(LoadResource(mod, ri)) : 0;
        printf("    entry %d: %dx%d %d bpp, %lu bytes, %s\n", i, g->e[i].w ? g->e[i].w : 256, g->e[i].h ? g->e[i].h : 256,
               g->e[i].bpp, (unsigned long)g->e[i].bytes, !b ? "missing" : b[0] == 0x89 && b[1] == 'P' ? "PNG" : "DIB");
    }
}

static BOOL CALLBACK each(HMODULE m, LPCWSTR type, LPWSTR name, LONG_PTR p)
{
    (void)m, (void)type, (void)p;
    if (tried >= max_)
        return FALSE;
    static const int sizes[] = { 16, 32 };
    for (int s = 0; s < 2; s++) {
        tried++;
        SetLastError(0);
        HICON h = LoadImageW(mod, name, IMAGE_ICON, sizes[s], sizes[s], 0);
        if (h) {
            DestroyIcon(h);
            continue;
        }
        failed++;
        if (shown++ < 6) {
            if (IS_INTRESOURCE(name))
                printf("  icon %u at %d: failed, error %lu\n", (unsigned)(ULONG_PTR)name, sizes[s], GetLastError());
            else
                printf("  icon %ls at %d: failed, error %lu\n", name, sizes[s], GetLastError());
            tell(name);
        }
    }
    return TRUE;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    if (argc < 2)
        return 2;
    if (argc > 2)
        max_ = atoi(argv[2]);
    mod = LoadLibraryExA(argv[1], 0, LOAD_LIBRARY_AS_DATAFILE);
    if (!mod) {
        printf("ntico: %s: error %lu\n", argv[1], GetLastError());
        return 1;
    }
    HMODULE png = LoadLibraryW(L"libpng.dll");
    printf("ntico: libpng.dll %s (error %lu), png_create_read_struct %s\n", png ? "loads" : "does not load", GetLastError(),
           png && GetProcAddress(png, "png_create_read_struct") ? "there" : "missing");
    HRSRC r = FindResourceW(mod, MAKEINTRESOURCEW(1), (LPCWSTR)RT_ICON);
    if (r) {                            /* (the first icon image: straight to CreateIconFromResourceEx) */
        BYTE *b = LockResource(LoadResource(mod, r));
        SetLastError(0);
        HICON h = CreateIconFromResourceEx(b, SizeofResource(mod, r), TRUE, 0x30000, 0, 0, 0);
        printf("ntico: icon image 1 (%s): CreateIconFromResourceEx %s, error %lu\n",
               b[0] == 0x89 ? "PNG" : "DIB", h ? "made it" : "failed", GetLastError());
    }
    HRSRC gr = FindResourceW(mod, MAKEINTRESOURCEW(201), (LPCWSTR)RT_GROUP_ICON);
    if (gr) {                           /* (a group of PNG images: the steps LoadImage takes, apart) */
        BYTE *g = LockResource(LoadResource(mod, gr));
        int id = LookupIconIdFromDirectoryEx(g, TRUE, 16, 16, 0);
        HRSRC ri = id ? FindResourceW(mod, MAKEINTRESOURCEW(id), (LPCWSTR)RT_ICON) : 0;
        BYTE *b = ri ? LockResource(LoadResource(mod, ri)) : 0;
        SetLastError(0);
        HICON h = b ? CreateIconFromResourceEx(b, SizeofResource(mod, ri), TRUE, 0x30000, 16, 16, 0) : 0;
        printf("ntico: group 201: image %d (%s, %lu bytes): CreateIconFromResourceEx %s, error %lu\n", id,
               b && b[0] == 0x89 ? "PNG" : "DIB", ri ? (unsigned long)SizeofResource(mod, ri) : 0, h ? "made it" : "failed",
               GetLastError());
    }
    EnumResourceNamesW(mod, (LPCWSTR)RT_GROUP_ICON, each, 0);
    printf("ntico: %d loads, %d failed\n", tried, failed);
    return failed ? 1 : 0;
}
