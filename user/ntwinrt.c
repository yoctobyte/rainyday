/* ntwinrt: Windows.UI.ViewManagement.UISettings, as Qt 6's qwindows asks for it (notext.dll's, registered
   by NOT: nt_reg.c; 0234): combase's RoGetActivationFactory, ActivateInstance, IUISettings3::GetColorValue
   (Foreground black, Accent Windows 10's blue) and IUISettings::UIElementColor (Window white).
   Prints "ntwinrt: factory 0, foreground ff000000, accent ff0078d7, window ffffffff: right" (else wrong) */
#include <windows.h>
#include <stdio.h>

typedef struct { BYTE a, r, g, b; } color;
typedef struct obj { void **vt; } obj;
typedef HRESULT (WINAPI *qi_f)(obj *, REFIID, void **);
typedef HRESULT (WINAPI *activate_f)(obj *, obj **);
typedef HRESULT (WINAPI *colorvalue_f)(obj *, int, color *);

static const GUID iid_factory = { 0x00000035, 0, 0, { 0xc0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID iid_uisettings = { 0x85361600, 0x1c63, 0x4627, { 0xbc, 0xb1, 0x3a, 0x89, 0xe0, 0xbc, 0x9c, 0x55 } };
static const GUID iid_uisettings3 = { 0x03021be4, 0x5254, 0x4781, { 0x81, 0x94, 0x51, 0x68, 0xf7, 0xd0, 0x6d, 0x7b } };

static unsigned argb(color c) { return (unsigned)c.a << 24 | (unsigned)c.r << 16 | (unsigned)c.g << 8 | c.b; }

int main(void)
{
    static const WCHAR name[] = L"Windows.UI.ViewManagement.UISettings";
    HMODULE cb = LoadLibraryA("combase.dll");
    HRESULT (WINAPI *create)(const WCHAR *, UINT32, void **) = cb ? (void *)GetProcAddress(cb, "WindowsCreateString") : NULL;
    HRESULT (WINAPI *init)(int) = cb ? (void *)GetProcAddress(cb, "RoInitialize") : NULL;
    HRESULT (WINAPI *getfac)(void *, REFIID, void **) = cb ? (void *)GetProcAddress(cb, "RoGetActivationFactory") : NULL;
    if (!create || !init || !getfac) {
        printf("ntwinrt: no combase (%p): wrong\n", (void *)cb);
        return 1;
    }
    void *hs = NULL;
    obj *fac = NULL, *ins = NULL, *s1 = NULL, *s3 = NULL;
    color fg = { 0 }, ac = { 0 }, win = { 0 };
    init(1);                            /* (RO_INIT_MULTITHREADED) */
    HRESULT hr = create(name, (UINT32)wcslen(name), &hs);
    if (hr >= 0)
        hr = getfac(hs, &iid_factory, (void **)&fac);
    if (hr >= 0)
        hr = ((activate_f)fac->vt[6])(fac, &ins);
    if (hr >= 0)
        hr = ((qi_f)ins->vt[0])(ins, &iid_uisettings3, (void **)&s3);
    if (hr >= 0)
        hr = ((colorvalue_f)s3->vt[6])(s3, 1, &fg);
    if (hr >= 0)
        hr = ((colorvalue_f)s3->vt[6])(s3, 5, &ac);
    if (hr >= 0)
        hr = ((qi_f)ins->vt[0])(ins, &iid_uisettings, (void **)&s1);
    if (hr >= 0)
        hr = ((colorvalue_f)s1->vt[18])(s1, 11, &win);   /* (UIElementColor, UIElementType Window) */
    int ok = hr == 0 && argb(fg) == 0xff000000 && argb(ac) == 0xff0078d7 && argb(win) == 0xffffffff;
    printf("ntwinrt: factory %#lx, foreground %08x, accent %08x, window %08x: %s\n", (unsigned long)hr, argb(fg), argb(ac),
           argb(win), ok ? "right" : "wrong");
    return !ok;
}
