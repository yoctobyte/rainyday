/* rump/dev/lib/libpci/rumpdev_bus_dma.c: sizeof(T [n - 1]) with a run-time n
 * is folded at compile time: "array dimension is negative (-1)" */
struct s { long a, b; };
unsigned long f(int n) { return sizeof(struct s) + sizeof(struct s [n - 1]); }
