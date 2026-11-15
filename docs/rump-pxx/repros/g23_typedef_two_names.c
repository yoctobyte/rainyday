/* sys/types.h: typedef int32_t __devmajor_t, __devminor_t; -- the second name is
 * not registered as a type (minor(dev) casts to it) */
typedef int A, B;
B g;
int f(long x) { return (B)x; }
