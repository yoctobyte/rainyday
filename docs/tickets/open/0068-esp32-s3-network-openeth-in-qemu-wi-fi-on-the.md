---
id: 0068
type: feature
area: esp32
prio: 30
parent: 
blocked-by:
owner:
created: 2026-11-27
summary: stages 5-6 of 0014: openeth in QEMU, then Wi-Fi through the radio blobs (downloaded on the fly, never shipped)
---

# 0068 ESP32-S3 network: openeth in QEMU, Wi-Fi on the board

Stages 5 and 6 of 0014 (closed when its done-when was met: a shell on the
serial console, programs from flash, regress booting both kernels).

- **openeth in QEMU**: Espressif's QEMU emulates an OpenCores Ethernet MAC
  (`-nic user,model=open_eth`) at its documented address; a driver in
  the kernel's net stack (or gated, as the PC's NICs), DHCP, a ping and a
  TCP connection from a program.
- **Wi-Fi on the board**: the closed radio blobs reach the OS through
  `wifi_osi_funcs_t` (notes: ~/rainyday-payload/esp32/wifi-osi.md).
  Decided by the owner (2026-11-27): Rainyday ships none of them; they
  are downloaded on the fly (from Espressif, at build or install time),
  as the distro compiles on install.
- Also open from 0014: quad PSRAM (the SuperMini's), shared code or XIP
  for programs that are not linked at fixed addresses (pipelines of PIE
  programs: each copy in PSRAM), the pxx register allocator for code size
  (pxx's side).

Done when: in QEMU, an S3 program talks TCP and UDP over openeth, both
kernels, in regress (done); Wi-Fi on the board, its blobs fetched on the fly.

## Log

- 2026-11-27: opened.
- 2026-11-27: openeth (arch/xtensa/openeth.c): QEMU's OpenCores MAC at 0x600CD000 (found by info mtree), interrupt source 0 (QEMU's esp32s3.c wires it to ETS_ETH_MAC_INTR_SOURCE, an alias of the Wi-Fi MAC's); probed by MODER's reset value, 2 TX and 6 RX buffers in SRAM (16 KiB, only when found), eth0 with QEMU's 10.0.2.15 as on the PC. tests/xtensa/net.c: TCP to a host server (a reply over one segment) and a UDP echo; in esp32test (11/11, gcc and pxx kernels), so in regress. Warning-clean on both toolchains.
- 2026-11-27: the owner's decision on the blobs: download them on the fly, ship nothing of Espressif's.
- 2026-11-29: Wi-Fi, stage 1: tools/esp32-wifi-blobs.sh fetches Espressif's libraries on the fly (nothing of theirs in the tree, the owner's rule): esp32-wifi-lib cd66d383 and esp-phy-lib ac744ff2, the commits ESP-IDF v6.0.1 pins (the OS table's layout is checked by the library against that version's header), into ~/.cache/rainyday/esp32-blobs, each library checked against tools/esp32-wifi-blobs.sha256 (the libraries' own sums: GitHub's tarballs are made on request). The four linked (libnet80211, libpp, libcore, libphy) are byte for byte ESP-IDF's. A trial link (the blobs, ESP-IDF's ROM scripts) leaves 14 symbols outside the OS table: libc's (memcpy, memset, memmove, memcmp, strlen, strcpy, strncpy, strncmp), phy_printf, regulatory_data and regdomain_table, g_espnow_user_oui, WIFI_EVENT; esp_wifi_init itself is ESP-IDF's open wifi_init.c around the blob's esp_wifi_init_internal. Next: kernel threads (the blob makes its own tasks; Rainyday has none on any arch), then the OS table's primitives (ISR-safe spinlocks, semaphores, recursive mutexes, queues with an ISR send, event groups, µs timers run in a thread), the init sequence, the PHY (ESP-IDF's open esp_phy around libphy), the blobs' IRAM/DRAM sections in esp32s3.ld, then a scan.
- 2026-11-29: Kernel threads (the Wi-Fi library makes its own tasks; there were none on any arch): kthread_create(fn, arg, name, rt_prio) in proc.c, made only once init runs (pid 1 is init's); its first switch lands in user_return as a new process's does, which runs fn(arg) instead of going to user mode; as kernel code it holds the big lock with interrupts masked and blocks by sleep_nointr; root's credentials, no memory or files, no signal table (kill gets ESRCH); rt_prio > 0: SCHED_FIFO; kthread_exit keeps the slot (one per ended thread). ktest.c: the kernel's self-tests at boot (ktest=NAME, once init runs); ktest=kthread: two threads (one FIFO) hand a count back and forth 100 times by sleep and wakeup, and a signal does not reach them. x86 (1 and 2 CPUs) and xtensa (QEMU, tests/xtensa/idle.c as init), gcc and pxx; in esp32test. The test board is not on plexus at the moment (no CH343 5A84004381 in /dev/serial/by-id), so the radio waits; the OS table's primitives go on in QEMU.
- 2026-11-29: The OS table's primitives, kernel/rtos.c (rtos.h): counting semaphores, recursive mutexes, message queues (send to the back or the front, a send from an interrupt that never waits and says whether a receiver was waiting), 24-bit event groups (any/all, cleared on the way out), timers (fn in a FIFO timer thread, once or periodic, armed and disarmed without blocking); times in ticks, RTOS_FOREVER, 0: look once; each wait sleeps on its object's channel, to the deadline tick when it has one. Kernel code runs masked under the big lock, so on the S3's one Wi-Fi CPU no lock of their own is needed. ktest=rtos: semaphore takes woken by gives and a timed take timing out, a mutex taken twice by its owner and another kept out then let in, queue order and full/empty, the interrupt send, events any and all, a one-shot and a 20 ms periodic timer disarmed; x86 (1 and 2 CPUs) and xtensa, gcc and pxx; in esp32test. Next: the OS table itself (wifi_osi_funcs_t, 121 entries) over these, then the init sequence.
- 2026-11-29: The OS table, kernel/arch/xtensa/wifi_osi.c (g_wifi_osi_funcs): ESP-IDF v6.0.1's wifi_osi_funcs_t for the S3, version 8, 118 entries between _version and _magic; wifi_osi.h's field list made from that header's order, the layout checked field by field (offsetof) against ESP-IDF's own header with the Xtensa gcc. Over rtos.c and kernel threads: FreeRTOS priority p runs FIFO at p+1 (max 25; the rtos timer thread at 23, as esp_timer's 22); the critical section is the interrupt mask (one CPU); _is_from_isr from a depth count irq.c now keeps; _set_intr/_set_isr/_ints_on/_ints_off through new irq.c calls that bind a CPU interrupt the caller picks (0 and 4 stay out of the kernel's own pool); ETSTimers kept as ESP-IDF's emulation does (a mark in timer_expire, the timer in timer_arg); the static queue's handle in its first word; the per-thread semaphore in struct proc; memory from the kernel heap (internal SRAM, never PSRAM); the MAC from eFuse (bytes reversed, the AP's +1), the RNG, the slow clock's calibration register; NVS none (the init will ask for none); the log through kvprintf (wifi_log_level, errors and warnings by default); WIFI_EVENT defined; coexistence returns 0. Still empty: the PHY, the Wi-Fi clocks and the MAC reset (next, with the library's start). ktest=osi (arch_ktest, the new per-arch hook): a task made through the table, a software interrupt (CPU 7) bound by _set_isr whose handler sends from the interrupt and wakes the task's receive, is_from_isr both ways, the thread semaphore, the critical section nested, a periodic ETSTimer disarmed and done, the MAC; QEMU, gcc and pxx; in esp32test. Timers run at the tick (10 ms): a finer one (the systimer's alarm) if the library needs it. Next: the PHY and clocks (ESP-IDF's esp_phy port and the S3's clock gates), the blobs linked (WIFI_BLOBS=dir from esp32-wifi-blobs.sh, their sections in esp32s3.ld), then esp_wifi_init on the board.
