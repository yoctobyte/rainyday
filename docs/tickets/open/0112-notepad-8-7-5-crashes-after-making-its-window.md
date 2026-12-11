---
id: 0112
type: bug
area: proc
prio: 40
parent: 0083
blocked-by:
owner:
created: 2026-12-11
summary: 
---

# 0112 Notepad++ 8.7.5 crashes after making its window: messages recurse until the stack overflows (0106)

What and why.

Done when: 

## Log

- 2026-12-11: opened.
- 2026-12-11: From 0106's acceptance set (tools/apps-check.sh notepadpp). It now loads: missing exports added (not/reactos/0010-0014) and PNG icons from resources (0015). Its window 'new 1 - Notepad++' is made (black so far), then the main thread's stack overflows: 'stack overflow: a fault at 0x7f7decc07000, below its reserve'. The stack shows notepad++ frames +0x12bdb0/+0x12bf3f/+0x58faa4 between ntdll frames +0x56df6/+0x59c44 (callbacks), so messages recurse. Then an access violation at notepad++.exe+0x99d60, a std::vector search through a garbage object. Also asked for: SystemParametersInfo 0x1020 (now answered) and NtUserLockWindowUpdate (now there). hello.txt is not opened yet (title 'new 1').
