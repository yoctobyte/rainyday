/* sys/cdefs_elf.h __weak_alias/__strong_alias: extern __typeof(sym) alias */
int real(int x) { return x; }
int *ptr;
__typeof__(ptr) ptr2;
extern __typeof__(real) alias1;
struct s { int a; } v;
__typeof__(v) w;
