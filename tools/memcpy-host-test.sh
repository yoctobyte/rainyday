#!/usr/bin/env bash
# The kernel's memcpy, memset and user copies on this machine (x86-64), as a
# program: every length to 600 and some to 1700, at every alignment of both
# ends, against memcmp, with what lies around them checked and pages that
# may not be touched right before and after. x86-64's (with and without
# fast strings), the portable ones in 64 and (if gcc -m32 works) 32 bits;
# with a cross compiler and QEMU's user mode another CPU's:
#   CC=s390x-linux-gnu-gcc RUN=qemu-s390x tools/memcpy-host-test.sh
#   tools/memcpy-host-test.sh
# Copyright (c) 2026 René Tegel. SPDX-License-Identifier: MIT
set -eu
here=$(cd "$(dirname "$0")" && pwd)
k=$here/../kernel
w=$(mktemp -d)
trap 'rm -rf "$w"' EXIT
names='s/\bmemcpy\b/k_memcpy/g; s/\bmemset\b/k_memset/g'
cat > "$w/t.c" <<'C'
/* made by tools/memcpy-host-test.sh */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
void *k_memcpy(void *, const void *, size_t);
void *k_memset(void *, int, size_t);
long copy_from_user_raw(void *, const void *, uint64_t);
#ifdef X86
extern unsigned char mem_erms;
#define KINDS 3
#else
static unsigned char mem_erms;
#define KINDS 2
#endif
#define P 65536                         /* (at least a page, whatever the CPU) */

static unsigned char *room(void)
{
    unsigned char *a = mmap(0, 3 * P, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    mprotect(a, P, PROT_NONE);
    mprotect(a + 2 * P, P, PROT_NONE);
    return a + P;
}

int main(void)
{
    unsigned char *a = room(), *b = room();
    static unsigned char r[P];
    long bad = 0, c = 0;
    for (size_t i = 0; i < P; i++)
        r[i] = (unsigned char)(rand() >> 7);
    for (int e = 0; e < KINDS - 1; e++)
        for (int end = 0; end < 2; end++)
            for (size_t n = 0; n < 1700; n = n < 600 ? n + 1 : n + 37)
                for (int x = 0; x < 16; x++)
                    for (int y = 0; y < 17; y++)
                        for (int k = 0; k < KINDS; k++) {
                            if (k == 1 && y > 1)
                                continue;
                            unsigned char *d = end ? a + P - n - x : a + x, *s = end ? b + P - n - y : b + y;
                            mem_erms = (unsigned char)e;
                            for (int i = 1; i <= 16; i++) {
                                if (d - i >= a)
                                    d[-i] = 0xA5;
                                if (d + n + i <= a + P)
                                    d[n + (size_t)i - 1] = 0xA5;
                            }
                            memcpy(s, r + x, n);
                            if (k == 1) {
                                int v = y ? 0x181 : 0;
                                bad += k_memset(d, v, n) != d;
                                for (size_t i = 0; i < n; i++)
                                    if (d[i] != (unsigned char)v) {
                                        bad++;
                                        break;
                                    }
                            } else {
                                memset(d, 0x5A, n);
#ifdef X86
                                bad += k == 2 ? copy_from_user_raw(d, s, n) != 0 : k_memcpy(d, s, n) != d;
#else
                                bad += k_memcpy(d, s, n) != d;
#endif
                                bad += memcmp(d, r + x, n) != 0;
                            }
                            for (int i = 1; i <= 16; i++)
                                bad += (d - i >= a && d[-i] != 0xA5) || (d + n + i <= a + P && d[n + (size_t)i - 1] != 0xA5);
                            c++;
                        }
    printf("%ld copies, %ld wrong\n", c, bad);
    return bad != 0;
}
C
flags="-O2 -Wall -Wextra -fno-builtin -static"
{ echo '#include <stddef.h>'; sed "$names; /include \"string.h\"/d" "$k/lib/memcpy.c"; } > "$w/p.c"
one() { local n=$1; shift; "$@" $flags -o "$w/t" "$w/t.c" "$w/p.c" || return 0; echo -n "memcpy-host-test: $n: "; ${RUN:-} "$w/t"; }
one portable "${CC:-gcc}"
[[ -n ${CC:-} ]] && exit
echo 'int main(void) { return 0; }' > "$w/e.c"
if gcc -m32 -static -o "$w/e" "$w/e.c" 2>/dev/null; then one 'portable, 32 bits' gcc -m32; fi
sed "$names" "$k/arch/x86_64/memcpy.S" > "$w/m.S"
gcc $flags -DX86 -z noexecstack -o "$w/t" "$w/t.c" "$w/m.S" "$k/arch/x86_64/uaccess.S"
echo -n "memcpy-host-test: x86-64: "
"$w/t"
echo "memcpy-host-test: ok"
