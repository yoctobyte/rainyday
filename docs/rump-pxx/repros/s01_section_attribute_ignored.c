/* NetBSD link sets (__link_set_add_*): needs section "link_set_foo" in the .o
 * and the linker's __start_/__stop_ symbols. pxx puts p1 in .data. CHECK: readelf -S */
struct ls { int a; };
static const struct ls lsv = { 3 };
__attribute__((__section__("link_set_foo"), __used__)) static const void *const p1 = &lsv;
extern const void *const __start_link_set_foo[], *const __stop_link_set_foo[];
long count(void) { return __stop_link_set_foo - __start_link_set_foo; }
