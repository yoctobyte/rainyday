#include "sum.h"

long long sum_to(int n)
{
    long long s = 0;
    for (int i = 1; i <= n; i++)
        s += i;
    return s;
}
