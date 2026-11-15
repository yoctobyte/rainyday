#define M() ({ __label__ out; goto out; out: 1; })
int f(void) { return M() + M(); }
