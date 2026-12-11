---
id: 0099
type: feature
area: proc
prio: 55
parent:
blocked-by:
owner:
created: 2026-12-10
summary: ReactOS's services started by services.exe under NOT in a full install (eventlog, rpcss/DCOM, plugplay, ...): eventvwr says the RPC server is unavailable; NOT's ncalrpc/LPC as their transport
---

# 0099 M5: ReactOS's services under NOT (eventlog, RPC/DCOM, plugplay)

Part of 0083's M5 (Wine's higher DLLs, everyday apps). From the M5 survey of
2026-12-10 (13 ReactOS programs in rulswtest's APP mode; see 0083's log).

services.exe runs under NOT (lsass, the SCM), but ReactOS's own services do not start in a full install: eventvwr gets 'the RPC server is unavailable'. eventlog, rpcss (DCOM's activator), plugplay and the like, over NOT's LPC/ncalrpc.

Done when: a full not-bundle install starts eventlog and rpcss; eventvwr lists the logs; an out-of-process COM server (a local server) is activated.

## Log

- 2026-12-10: opened.
- 2026-12-11: From 0098: cryptdlg's and w32time's registration need services.exe (and lsass) running while not-register runs; once services work under NOT, not-register could start them first.
