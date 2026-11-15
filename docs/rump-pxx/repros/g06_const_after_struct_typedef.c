/* sys/module.h modinfo_t, sys/syncobj.h syncobj_t */
typedef struct mi { int v; } const mi_t;
static const mi_t a = { 1 };
int f(void) { return a.v; }
