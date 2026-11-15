/* sys/bitops.h ilog2() in an array size (kern/vfs_bio.c bmempools[NMEMPOOLS]) */
static int a[__builtin_constant_p(4) ? 4 : 8];
int f(void) { return sizeof a; }
