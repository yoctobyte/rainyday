/* an array of function pointers as a struct member, indexed through a
   pointer to the struct: gcc prints "ok 1 2", pxx 4225bfacc1 faults
   (it loads s->fn as a pointer and indexes what it points at) */
#include <stdio.h>
static void one(void) { printf(" 1"); }
static void two(void) { printf(" 2"); }
struct s { unsigned gsi; void (*fn[4])(void); void *arg[4]; };
static struct s tab[2];
int main(void)
{
    struct s *l = &tab[1];
    l->fn[0] = one;
    l->fn[1] = two;
    printf("ok");
    for (int i = 0; i < 4; i++)
        if (l->fn[i])
            l->fn[i]();
    printf("\n");
    return 0;
}
