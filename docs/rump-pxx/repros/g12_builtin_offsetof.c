struct s { int a; char b[3]; };
int f(void) { return __builtin_offsetof(struct s, b); }
int g(void) { return __builtin_offsetof(struct s, b[2]); }
