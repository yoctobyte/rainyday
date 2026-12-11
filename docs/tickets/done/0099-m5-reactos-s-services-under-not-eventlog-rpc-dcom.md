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
- 2026-12-11: open -> working. started
- 2026-12-11: Done. The services' own files were what was missing: tools/not-service-files.sh lists every service's ImagePath and ServiceDll in NOT's registry, plus services.exe, lsass and the spooler's by-name DLLs; not-bundle ships them, and rulswtest stages them when services run. NOT now starts not/not-start once ready, as Windows's session manager would: services.exe and lsass (NOT_SERVICES=0: not), then not-register (so cryptdlg's and w32time's registration find the service manager). rulswtest APPSTART=1 does the same. With that: eventlog, rpcss, DcomLaunch (plugplay), the svchost groups (srvsvc, wkssvc, browser, schedsvc...) start, and eventvwr lists the System and Application logs. New user/ntcomsrv.c is an out-of-process COM server and its client in one: activated over rpcss (CLSCTX_LOCAL_SERVER), its IPersist::GetClassID answers from the server's process. Check: APPSTART=1 APP=ntcomsrv.exe APPFILES=ntcomsrv.exe=... APPPRE='cp /tmp/ntcomsrv.exe .; regsvr32 ole32, oleaut32, actxprxy' (actxprxy: IServiceProvider's proxy, which combase marshals its class objects to rpcss with). Left, not in this ticket: the spooler's localspl fails its DllMain (c0000142); wbem's wmisvc is not on ReactOS's ISO; services.exe's first RegisterEventSource calls come before eventlog is up (1722).
- 2026-12-11: working -> done. services start with NOT; eventvwr lists logs; a local COM server activated
