/* CHECK: nm shows T wk and U maybe; gcc shows W wk and w maybe */
__attribute__((weak)) int wk(void) { return 2; }
extern int maybe(void) __attribute__((weak));
int call(void) { return maybe ? maybe() : 0; }
