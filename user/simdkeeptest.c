/* simdkeeptest: a program's 32 vector registers, all 128 bits, are the same
   after a system call (Linux's promise on aarch64), whatever the kernel's
   compiler does with structures (pxx's cleared halves of v0..v3). */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef __aarch64__
int main(void) { printf("simdkeeptest: ok (not an aarch64)\n"); return 0; }
#else
static uint8_t in[32][16] __attribute__((aligned(16))), out[32][16] __attribute__((aligned(16)));
#define ALL(op) \
    op " q0, q1, [x9]\n\t" op " q2, q3, [x9, #32]\n\t" op " q4, q5, [x9, #64]\n\t" op " q6, q7, [x9, #96]\n\t" \
    op " q8, q9, [x9, #128]\n\t" op " q10, q11, [x9, #160]\n\t" op " q12, q13, [x9, #192]\n\t" op " q14, q15, [x9, #224]\n\t" \
    op " q16, q17, [x9, #256]\n\t" op " q18, q19, [x9, #288]\n\t" op " q20, q21, [x9, #320]\n\t" op " q22, q23, [x9, #352]\n\t" \
    op " q24, q25, [x9, #384]\n\t" op " q26, q27, [x9, #416]\n\t" op " q28, q29, [x9, #448]\n\t" op " q30, q31, [x9, #480]\n\t"
#define V "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15", "v16", \
          "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31"

static int bad;
static long call(const char *what, long nr, long a, long b, long c, long d)
{
    register long x8 __asm__("x8") = nr, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c, x3 __asm__("x3") = d;
    register uint8_t *i __asm__("x10") = in[0], *o __asm__("x11") = out[0];
    __asm__ volatile ("mov x9, x10\n\t" ALL("ldp") "svc #0\n\tmov x9, x11\n\t" ALL("stp")
                      : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x8), "r"(i), "r"(o) : "x9", "memory", V);
    for (int r = 0; r < 32; r++)
        if (memcmp(in[r], out[r], 16)) {
            uint64_t w[2];
            memcpy(w, out[r], 16);
            printf("simdkeeptest: FAIL %s: v%d is %016llx %016llx after it\n", what, r, (unsigned long long)w[1], (unsigned long long)w[0]);
            bad = 1;
        }
    return x0;
}

int main(void)
{
    static char buf[65536];
    static const char *const files[] = { "/proc/self/stat", "/proc/self/maps", "/proc/meminfo", "/proc/cpuinfo", "/proc/mounts",
        "/proc/self/status", "/sys/devices/system/cpu/online", "/proc/interrupts" };
    for (int i = 0; i < 512; i++)
        in[0][i] = (uint8_t)(i * 7 + 1);
    for (unsigned i = 0; i < sizeof files / sizeof files[0]; i++) {
        long fd = call(files[i], SYS_openat, AT_FDCWD, (long)files[i], O_RDONLY, 0);
        if (fd < 0)
            continue;
        call(files[i], SYS_read, fd, (long)buf, sizeof buf, 0);
        call(files[i], SYS_close, fd, 0, 0, 0);
    }
    call("getpid", SYS_getpid, 0, 0, 0, 0);
    call("getcwd", SYS_getcwd, (long)buf, sizeof buf, 0, 0);
    call("clock_nanosleep", SYS_clock_nanosleep, 1, 0, (long)&(long[2]){ 0, 20000000 }, 0);     /* (switched away and back) */
    printf(bad ? "simdkeeptest: FAIL\n" : "simdkeeptest: ok\n");
    return bad;
}
#endif
