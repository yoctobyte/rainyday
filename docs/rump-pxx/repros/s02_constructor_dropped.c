/* rump with RUMP_USE_CTOR registers every component/module this way.
 * CHECK: readelf -S shows no .init_array in the --emit-obj object */
static int x;
__attribute__((constructor)) static void init(void) { x = 1; }
__attribute__((destructor)) static void fini(void) { x = 0; }
int get(void) { return x; }
