/* deflate-test: stdin through NOT's deflate encoder (not/nt_deflate.c, 0143) to stdout, fed in pieces of
   pseudo-random sizes (1 byte to 96 KiB, the seed argv[1]), so the window's slides fall everywhere.
   tools/deflate-check.sh inflates the output with zlib and compares. */
#include <stdio.h>
#include <stdlib.h>
#include "../not/nt_deflate.h"

int main(int argc, char **argv)
{
    unsigned s = argc > 1 ? (unsigned)atoi(argv[1]) : 1;
    size_t cap = 1 << 20, n = 0, k;
    unsigned char *in = malloc(cap);
    while (in && (k = fread(in + n, 1, cap - n, stdin)) > 0)
        if ((n += k) == cap)
            in = realloc(in, cap *= 2);
    struct zdef *z = zdef_new();
    if (!in || !z)
        return 2;
    for (size_t i = 0; i < n;) {
        s = s * 1103515245u + 12345u;
        size_t m = (s >> 8) % 98304 + 1;
        if ((s >> 4) % 4 == 0)
            m = (s >> 8) % 7 + 1;       /* (often tiny pieces) */
        if (m > n - i)
            m = n - i;
        if (zdef_write(z, in + i, m))
            return 3;
        i += m;
    }
    unsigned char *out;
    size_t on;
    if (zdef_end(z, &out, &on))
        return 4;
    fwrite(out, 1, on, stdout);
    free(out);
    zdef_free(z);
    return 0;
}
