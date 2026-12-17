/* cchello (0161): built on NOT by w64devkit's make and gcc (cc1, as, ld, each a process of its own), then run */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "sum.h"

int main(void)
{
    int n = 1000;
    long long s = sum_to(n);
    char host[64] = "";
    DWORD len = sizeof host;
    GetComputerNameA(host, &len);
    printf("cchello: sum to %d is %lld; built by gcc %s; %s\n", n, s, __VERSION__, host[0] ? "computer named" : "no name");
    return s == 500500 ? 0 : 1;
}
