/* sys/vnode.h VOCALL (kern/vfs_vnops.c): a call through (*(ops[off]))(v),
 * ops an array of function pointers: "expected ')'" */
extern int (**ops)(void *);
int f(int off, void *v) { return (( *((ops)[(off)])) (v)); }
