/* sys/vmem.h: typedef int (vmem_import_t)(...); struct member vmem_import_t * */
typedef int (imp_t)(int, int);
struct s { imp_t *fn; };
int call(struct s *p) { return p->fn(1, 2); }
