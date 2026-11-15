/* kern/kern_pmf.c: const T * const a = &x, * const b = &y; derails the NEXT declaration */
struct d { int x; };
static const struct d a = { 1 }, b = { 2 };
const struct d * const pa = &a, * const pb = &b;
static const struct d c = { .x = 3 };
int f(void) { return pa->x + pb->x + c.x; }
