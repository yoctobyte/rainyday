/* RULSW M1's test PE (ticket 0083): a Windows console program with no
   imports at all, built with mingw (-nostdlib); it makes raw NT system
   calls (ReactOS's numbers) as ntdll's stubs do, and checks what the
   loader (nnt/peload) set up: the TEB through gs (Self at gs:0x30, the
   PEB at gs:0x60), the PEB handed to the entry in rcx, the image base
   in the PEB. Exits with 7 through NtTerminateProcess.
     x86_64-w64-mingw32-gcc -O2 -fno-builtin -nostdlib -e ntmain -Wl,--subsystem,console -o ntraw.exe ntraw.c */
#include <stdint.h>
#include "../nnt/ntnames.h"

uint32_t nt_nr;
__asm__(".text\n.globl nt_stub\nnt_stub:\n  mov %rcx, %r10\n  mov nt_nr(%rip), %eax\n  syscall\n  ret\n");
uint32_t nt_stub(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

static uint32_t nt(uint32_t nr, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e,
                   uint64_t f, uint64_t g, uint64_t h, uint64_t i)
{
    nt_nr = nr;
    return nt_stub(a, b, c, d, e, f, g, h, i);
}

static uint64_t iosb[2];

static void say(const char *s)
{
    uint64_t n = 0;
    while (s[n])
        n++;
    nt(NR_NtWriteFile, 8, 0, 0, 0, (uint64_t)iosb, (uint64_t)s, n, 0, 0);
}

static uint64_t gs_q(uint32_t off)
{
    uint64_t v;
    __asm__ volatile ("movq %%gs:(%1), %0" : "=r"(v) : "r"((uint64_t)off));
    return v;
}

extern char __ImageBase[];

void ntmain(void *peb)
{
    say("ntraw: hello from a PE\n");
    uint64_t teb = gs_q(0x30), tebpeb = gs_q(0x60);
    say(teb && *(uint64_t *)(teb + 0x30) == teb ? "ntraw: TEB ok\n" : "ntraw: TEB BAD\n");
    say(tebpeb == (uint64_t)peb ? "ntraw: PEB in rcx and gs:0x60 ok\n" : "ntraw: PEB BAD\n");
    say(*(uint64_t *)((char *)peb + 0x10) == (uint64_t)__ImageBase ? "ntraw: image base ok\n"
                                                                    : "ntraw: image base BAD\n");
    nt(NR_NtTerminateProcess, (uint64_t)-1, 7, 0, 0, 0, 0, 0, 0, 0);
    say("ntraw: NtTerminateProcess returned\n");
}
