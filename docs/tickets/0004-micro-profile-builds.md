# 0004 The `micro` profile compiles for a 32-bit target

State: open (after 0001-0003, 0005, 0006)

A `micro` profile (the shared core, no MMU, UART console, a RAM or small
filesystem) compiled by pxx for Xtensa (ESP32-S3) or RV32, and by gcc for
a 32-bit target as the reference. Compile and link only; booting is the
ESP32 port, later. Finds 64-bit assumptions and unaligned accesses.
pxx gaps go to a pxx session (lockstep).

Done when: the regression builds `micro` with both compilers, warnings
clean.
