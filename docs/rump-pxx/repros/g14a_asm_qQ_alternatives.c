/* sys/arch/x86/include/lock.h __cpu_simple_lock_try */
typedef unsigned char u8;
int try_lock(volatile u8 *lockp) { u8 val = 1; __asm volatile("xchgb %0,(%2)" : "=qQ"(val) : "0"(val), "r"(lockp)); return val == 0; }
