---
id: 0237
type: feature
area: proc
prio: 3
parent: 0232
blocked-by:
owner:
created: 2026-12-30
summary: Firefox's sandbox launcher reads and writes its suspended child's memory (ReadProcessMemory/WriteProcessMemory, VirtualAllocEx: its interceptions) before resuming it; NOT fails it with ERROR_PARTIAL_COPY (12-30, job 54bc). Until then MOZ_DISABLE_*_SANDBOX=1.
---

# 0237 Cross-process memory on a suspended child (Chromium sandbox)

What and why.

Done when: 

## Log

- 2026-12-30: opened.
