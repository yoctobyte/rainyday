/* Gibux: stop the machine with a message. */
#ifndef GIBUX_PANIC_H
#define GIBUX_PANIC_H

void panic(const char *msg) __attribute__((noreturn));

/* Stop the machine. Under QEMU with isa-debug-exit, QEMU exits with status
   (code << 1) | 1; on real hardware it just halts. */
void machine_halt(int code) __attribute__((noreturn));

#endif
