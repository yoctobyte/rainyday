/* win32k's callbacks into user mode (ticket 0084, M4): NOT runs the
   thread's PEB->KernelCallbackTable[api] through ntdll's
   KiUserCallbackDispatcher while a win32k call waits, and the call goes on
   at NtCallbackReturn. Through NOT's test routine (NtUserCallOneParam,
   routine 0x7E57, with NOT_TEST set: table[param >> 48](&param, 8), the
   call returns the result's first 8 bytes, else the status):
   - nested: table[0] computes n! by calling back for (n-1)! inside itself
   - a callback that only returns: its status comes back (the dispatcher's
     own NtCallbackReturn)
   - the caller's nonvolatile registers (rbx rbp rdi rsi r12-r15) as they were
   - NtCallbackReturn with no callback: STATUS_NO_CALLBACK_ACTIVE
     x86_64-w64-mingw32-gcc -O2 -nostdlib -e start -o ntcb.exe ntcb.c -lntdll -lkernel32 */
#include <windows.h>
#include <winternl.h>
#include <stdint.h>

#define NR_USER_CALL_ONE_PARAM 0x1002
#define TEST 0x7E57

NTSTATUS NTAPI NtCallbackReturn(PVOID, ULONG, NTSTATUS);

/* a raw win32k call: (a, b) to number nr */
uint64_t sys2(uint64_t a, uint64_t b, uint32_t nr);
__asm__(".globl sys2\nsys2:\n"
        "  mov %rcx, %r10\n  mov %r8d, %eax\n  syscall\n  ret\n");

/* the same call with the nonvolatile registers set to known values first
   and compared after: *bad gets a bit for each one that changed */
uint64_t callchk(uint64_t param, uint64_t routine, uint32_t *bad);
__asm__(".globl callchk\ncallchk:\n"
        "  push %rbx\n  push %rbp\n  push %rdi\n  push %rsi\n  push %r12\n  push %r13\n  push %r14\n  push %r15\n"
        "  sub $0x28, %rsp\n  mov %r8, 0x20(%rsp)\n"
        "  movabs $0x1111111111111111, %rbx\n  movabs $0x2222222222222222, %rbp\n"
        "  movabs $0x3333333333333333, %rdi\n  movabs $0x4444444444444444, %rsi\n"
        "  movabs $0x5555555555555555, %r12\n  movabs $0x6666666666666666, %r13\n"
        "  movabs $0x7777777777777777, %r14\n  movabs $0x0888888888888888, %r15\n"
        "  mov %rcx, %r10\n  mov $0x1002, %eax\n  syscall\n"
        "  xor %edx, %edx\n"
        "  movabs $0x1111111111111111, %r11\n  cmp %r11, %rbx\n  setne %cl\n  movzbl %cl, %ecx\n  or %ecx, %edx\n"
        "  movabs $0x2222222222222222, %r11\n  cmp %r11, %rbp\n  setne %cl\n  movzbl %cl, %ecx\n  shl $1, %ecx\n  or %ecx, %edx\n"
        "  movabs $0x3333333333333333, %r11\n  cmp %r11, %rdi\n  setne %cl\n  movzbl %cl, %ecx\n  shl $2, %ecx\n  or %ecx, %edx\n"
        "  movabs $0x4444444444444444, %r11\n  cmp %r11, %rsi\n  setne %cl\n  movzbl %cl, %ecx\n  shl $3, %ecx\n  or %ecx, %edx\n"
        "  movabs $0x5555555555555555, %r11\n  cmp %r11, %r12\n  setne %cl\n  movzbl %cl, %ecx\n  shl $4, %ecx\n  or %ecx, %edx\n"
        "  movabs $0x6666666666666666, %r11\n  cmp %r11, %r13\n  setne %cl\n  movzbl %cl, %ecx\n  shl $5, %ecx\n  or %ecx, %edx\n"
        "  movabs $0x7777777777777777, %r11\n  cmp %r11, %r14\n  setne %cl\n  movzbl %cl, %ecx\n  shl $6, %ecx\n  or %ecx, %edx\n"
        "  movabs $0x0888888888888888, %r11\n  cmp %r11, %r15\n  setne %cl\n  movzbl %cl, %ecx\n  shl $7, %ecx\n  or %ecx, %edx\n"
        "  mov 0x20(%rsp), %r8\n  mov %edx, (%r8)\n"
        "  add $0x28, %rsp\n"
        "  pop %r15\n  pop %r14\n  pop %r13\n  pop %r12\n  pop %rsi\n  pop %rdi\n  pop %rbp\n  pop %rbx\n  ret\n");

static HANDLE out;
static int depth, deepest;

static void say(const char *s)
{
    DWORD n;
    WriteFile(out, s, (DWORD)lstrlenA(s), &n, 0);
}

static void say_hex(const char *s, uint64_t v)
{
    char d[24], *p = d + sizeof d;
    *--p = 0;
    *--p = '\n';
    do
        *--p = "0123456789abcdef"[v & 15];
    while (v >>= 4);
    say(s);
    say(" 0x");
    say(p);
}

/* table[0]: n! by calling back for (n-1)! (rbx and friends used freely, as callbacks do) */
static NTSTATUS NTAPI factorial(PVOID buf, ULONG len)
{
    uint64_t n = len >= 8 ? *(uint64_t *)buf & 0xFFFFFFFFFFFFull : 0, r;
    depth++;
    if (depth > deepest)
        deepest = depth;
    r = n <= 1 ? 1 : n * sys2(n - 1, TEST, NR_USER_CALL_ONE_PARAM);
    depth--;
    return NtCallbackReturn(&r, 8, 0);
}

/* table[1]: only returns */
static NTSTATUS NTAPI plain(PVOID buf, ULONG len)
{
    (void)buf;
    (void)len;
    return 0x1234;
}

static PVOID table[2] = { (PVOID)factorial, (PVOID)plain };

void start(void)
{
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    /* PEB->KernelCallbackTable (0x58 on x64) */
    *(PVOID **)((char *)NtCurrentTeb()->ProcessEnvironmentBlock + 0x58) = table;

    uint32_t bad = 0xFFFF;
    uint64_t r = callchk(5, TEST, &bad);
    if (r == 120 && deepest == 5)
        say("ntcb: nested callbacks: 5! = 120, five deep\n");
    else {
        say_hex("ntcb: 5! came back as", r);
        say_hex("ntcb: deepest", (uint64_t)deepest);
    }
    if (bad == 0)
        say("ntcb: nonvolatile registers kept\n");
    else
        say_hex("ntcb: nonvolatile registers changed, mask", bad);
    r = sys2(1ull << 48, TEST, NR_USER_CALL_ONE_PARAM);
    if (r == 0x1234)
        say("ntcb: a callback's own return: its status\n");
    else
        say_hex("ntcb: plain callback came back as", r);
    uint64_t sum = 0;
    for (int i = 1; i <= 50; i++)
        sum += sys2((uint64_t)i % 4 + 1, TEST, NR_USER_CALL_ONE_PARAM);
    if (sum == 12 * (2 + 6 + 24 + 1) + 2 + 6)      /* (i%4+1: 2,3,4,1,..: 12 rounds of 2!+3!+4!+1!, then 2!, 3!) */
        say("ntcb: fifty in a row\n");
    else
        say_hex("ntcb: fifty in a row summed to", sum);
    if (NtCallbackReturn(0, 0, 0) == (NTSTATUS)0xC0000258)
        say("ntcb: no callback: NtCallbackReturn refused\n");
    say("ntcb: done\n");
    ExitProcess(0);
}
