/* notdwft: Wine's dwrite/freetype.c is Unix code that opens libfreetype with dlopen. Here FreeType (ReactOS's copy)
   is linked into the same DLL, and its functions are looked up by name in notdwft.c's table */
void *notdwft_sym(const char *name);
#define RTLD_NOW 0
#define dlopen(n, f) ((void *)1)
#define dlclose(h) ((void)0)
#define dlsym(h, n) notdwft_sym(n)
