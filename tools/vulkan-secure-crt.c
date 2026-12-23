/* The secure CRT calls the Vulkan loader (tools/vulkan-loader-build.sh, ticket 0169) imports from msvcrt that
   ReactOS's msvcrt has not: _wfopen_s, strncat_s, strncpy_s, strtok_s, wcsncpy_s. Linked into vulkan-1.dll; mingw
   declares them dllimport, so the calls go through the __imp_ pointers defined at the end. Returns as MS's: 0, or
   EINVAL / ERANGE with the destination emptied. (No headers that declare them: their dllimport would clash.) */
#include <stddef.h>
#include <stdio.h>
#include <wchar.h>
#include <errno.h>

static int cpy(char *d, size_t n, const char *s, size_t c)
{
    if (!d || !n) return EINVAL;
    if (!s) { d[0] = 0; return EINVAL; }
    size_t i = 0;
    for (; i < c && s[i]; i++) {
        if (i + 1 >= n) { d[0] = 0; return ERANGE; }
        d[i] = s[i];
    }
    d[i] = 0;
    return 0;
}

static int rd_strncpy_s(char *d, size_t n, const char *s, size_t c) { return cpy(d, n, s, c); }

static int rd_strncat_s(char *d, size_t n, const char *s, size_t c)
{
    if (!d || !n) return EINVAL;
    size_t l = 0;
    while (l < n && d[l]) l++;
    if (l == n) { d[0] = 0; return EINVAL; }
    int r = cpy(d + l, n - l, s, c);
    if (r) d[0] = 0;
    return r;
}

static int rd_wcsncpy_s(wchar_t *d, size_t n, const wchar_t *s, size_t c)
{
    if (!d || !n) return EINVAL;
    if (!s) { d[0] = 0; return EINVAL; }
    size_t i = 0;
    for (; i < c && s[i]; i++) {
        if (i + 1 >= n) { d[0] = 0; return ERANGE; }
        d[i] = s[i];
    }
    d[i] = 0;
    return 0;
}

static int delim(char c, const char *ds)
{
    for (; *ds; ds++)
        if (*ds == c) return 1;
    return 0;
}

static char *rd_strtok_s(char *str, const char *ds, char **ctx)
{
    char *p = str ? str : *ctx;
    if (!p) return NULL;
    while (*p && delim(*p, ds)) p++;
    if (!*p) { *ctx = p; return NULL; }
    char *t = p;
    while (*p && !delim(*p, ds)) p++;
    if (*p) *p++ = 0;
    *ctx = p;
    return t;
}

static int rd_wfopen_s(FILE **f, const wchar_t *name, const wchar_t *mode)
{
    if (!f) return EINVAL;
    *f = _wfopen(name, mode);
    return *f ? 0 : errno ? errno : ENOENT;
}

void *__imp_strncpy_s = (void *)rd_strncpy_s, *__imp_strncat_s = (void *)rd_strncat_s,
     *__imp_wcsncpy_s = (void *)rd_wcsncpy_s, *__imp_strtok_s = (void *)rd_strtok_s,
     *__imp__wfopen_s = (void *)rd_wfopen_s;
