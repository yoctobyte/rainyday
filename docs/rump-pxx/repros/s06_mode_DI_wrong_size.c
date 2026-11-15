/* gcc: 8 1 ; pxx (v at 4225bfacc1): 4 1 -- silently wrong */
int printf(const char *, ...);
typedef int di_t __attribute__((__mode__(__DI__)));
typedef unsigned int qi_t __attribute__((__mode__(__QI__)));
int main(void) { printf("%zu %zu\n", sizeof(di_t), sizeof(qi_t)); return 0; }
