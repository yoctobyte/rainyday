/* RULSW's M0 test (ticket 0083): a Linux program that enters NT mode
   (prctl PR_RULSW_ENTER) and then makes raw NT system calls the way
   ntdll's stubs do (mov r10, rcx; mov eax, N; syscall), served by NOT
   (not/not.c). After the prctl every system call is an NT one: output
   only through NtWriteFile. Exits through NtTerminateProcess with 42.

     rulswtest          (not running) */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <rainyday/rulsw.h>
#include "../not/ntnames.h"

uint32_t nt_nr;
__asm__(".text\n.globl nt_stub\nnt_stub:\n"
        "  mov %rcx, %r10\n  mov nt_nr(%rip), %eax\n  syscall\n  ret\n");
typedef uint32_t __attribute__((ms_abi)) (*ntcall)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                                     uint64_t, uint64_t, uint64_t, uint64_t);
extern char nt_stub[];

static uint32_t nt(uint32_t nr, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e,
                   uint64_t f, uint64_t g, uint64_t h, uint64_t i)
{
    nt_nr = nr;
    return ((ntcall)(void *)nt_stub)(a, b, c, d, e, f, g, h, i);
}

static uint64_t iosb[2];

static uint32_t say(const char *s)
{
    return nt(NR_NtWriteFile, 8, 0, 0, 0, (uint64_t)iosb, (uint64_t)s, strlen(s), 0, 0);
}

int main(void)
{
    if (prctl(PR_RULSW_ENTER, 0, 0, 0, 0) != 0) {
        perror("rulsw: PR_RULSW_ENTER");
        return 1;
    }
    char line[160];
    uint32_t st = say("rulsw: hello from an NT process\n");
    snprintf(line, sizeof line, "rulsw: NtWriteFile status %#x, iosb %#llx %llu\n", st,
             (unsigned long long)iosb[0], (unsigned long long)iosb[1]);
    say(line);
    st = nt(NR_NtClose, 12345, 0, 0, 0, 0, 0, 0, 0, 0);
    snprintf(line, sizeof line, "rulsw: NtClose of a bad handle %#x\n", st);
    say(line);
    st = nt(NR_NtAddBootEntry, 0, 0, 0, 0, 0, 0, 0, 0, 0);   /* (a call NOT will not have: boot entries) */
    snprintf(line, sizeof line, "rulsw: NtAddBootEntry %#x\n", st);
    say(line);
    st = nt(NR_NtWriteFile, 8, 0, 0, 0, (uint64_t)iosb, 16, 10, 0, 0);    /* (a bad buffer: write's EFAULT) */
    snprintf(line, sizeof line, "rulsw: NtWriteFile of a bad buffer %#x\n", st);
    say(line);
    nt(NR_NtTerminateProcess, (uint64_t)-1, 42, 0, 0, 0, 0, 0, 0, 0);
    say("rulsw: NtTerminateProcess returned\n");
    return 1;
}
