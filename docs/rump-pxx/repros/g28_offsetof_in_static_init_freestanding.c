/* kern/vnode_if.c (every vop_*_desc), sys/net (domains): __builtin_offsetof
 * (VOPARG_OFFSETOF) in a static initialiser under --freestanding: "not a
 * constant this compiler can place in .data (AST node kind 39)" */
struct args { int a; void *b; long c; };
struct desc { int off; const char *name; int c_off; };
const struct desc d = { 1, "x", __builtin_offsetof(struct args, c) };
