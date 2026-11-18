/* Rainyday: stop the machine with a message. */
#ifndef RAINYDAY_PANIC_H
#define RAINYDAY_PANIC_H

void panic(const char *msg) __attribute__((noreturn));
/* how deep the boot CPU's stack went (main.c): said once, before /init;
   a panic if it reached its guard */
void boot_stack_check(void);

/* Stop the machine. Under QEMU with isa-debug-exit, QEMU exits with status
   (code << 1) | 1; on real hardware it just halts. */
void machine_halt(int code) __attribute__((noreturn));

#endif
