void *ra(void) { return __builtin_return_address(0); }
void *fa(void) { return __builtin_frame_address(0); }
void pf(int *p) { __builtin_prefetch(p); }
int un(int x) { if (x) return 1; __builtin_unreachable(); }
int nan_(double d) { return __builtin_isnan(d); }
int tc(void) { int a; return __builtin_types_compatible_p(__typeof__(a), int); }
