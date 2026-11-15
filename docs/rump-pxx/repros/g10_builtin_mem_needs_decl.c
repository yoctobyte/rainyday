/* sys/endian.h be16enc() etc: __builtin_memcpy with no memcpy prototype in scope */
void f(void *d, unsigned u) { __builtin_memcpy(d, &u, sizeof(u)); }
void g(void *d) { __builtin_memset(d, 0, 8); }
unsigned long h(const char *s) { return __builtin_strlen(s); }
