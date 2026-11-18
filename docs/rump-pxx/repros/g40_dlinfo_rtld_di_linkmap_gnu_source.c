/* rump g40 (librumpuser/rumpuser_dl.c:414): with _GNU_SOURCE, glibc's
   <dlfcn.h> declares dlinfo() and RTLD_DI_LINKMAP (= 2); crtl's dlfcn.h,
   which pxx uses under --system-libs, has neither.
   gcc: builds, exits 0.  pxx 4f9d6eab29 --system-libs:
   "undeclared identifier 'RTLD_DI_LINKMAP'". */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <link.h>

int main(void)
{
    struct link_map *m = 0;
    void *h = dlopen(0, RTLD_NOW);
    if (!h || dlinfo(h, RTLD_DI_LINKMAP, &m) == -1 || !m)
        return 1;
    return RTLD_DI_LINKMAP == 2 ? 0 : 1;
}
