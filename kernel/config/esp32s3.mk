# Profile esp32s3: an ESP32-S3 (Xtensa LX7, no MMU, 512 KB SRAM, flash and
# PSRAM behind the cache). The shared core with a serial console; no PCI,
# no paging, no ptrace, no /sys (its tree alone would take 80 KB). ticket 0014.
ARCH            := xtensa
CONFIG_NPROC    := 8        # each slot is a struct proc in SRAM
CONFIG_LOG_SIZE := 4096
CONFIG_TTY_RING := 1024
CONFIG_PIPE_SIZE := 4096    # (PIPE_BUF: the least a pipe may be)
CONFIG_PTIMERS  := 16
CONFIG_BCACHE_HASH := 256
CONFIG_NET_LOOP := 4
CONFIG_ARP_PENDING := 2
CONFIG_ND_MAX   := 4
CONFIG_ND_PENDING := 1
CONFIG_NET_DGRAM := 2048
CONFIG_KPROF_SLOTS := 256
CONFIG_KPROF_REPORT := 8192
