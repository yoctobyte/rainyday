---
id: 0219
type: feature
area: proc
prio: 75
parent: 0200
blocked-by:
owner:
created: 2026-12-26
summary: Wine's wow64 stubs the LPC server calls and NOT refuses a 32-bit client's connect to any port but CSR's; the suite's x86 ntpipe 'lpc port right' is the one known gap left. Few programs use LPC directly (rpcrt4's ncalrpc goes over named pipes).
---

# 0219 32-bit programs' own LPC ports (client and server, not CSR's)

A 32-bit program can be a CSR client (NtConnectPort to `\Windows\ApiPort` goes through NtWow64Call, nt_csr.c),
but nothing else in LPC works for it:

- Wine 11's wow64 has the server calls as stubs: NtCreatePort, NtListenPort, NtAcceptConnectPort,
  NtCompleteConnectPort, NtReplyWaitReceivePort, NtReplyPort.
- NOT's `connect_port` answers STATUS_NOT_SUPPORTED to a 32-bit connect to any other port (nt_csr.c, "not yet,
  0200"), and `nt_request_wait_reply_port` sends only 64-bit callers to nt_port.c's LPC.

The way: route those calls through notext's Wow64SystemServiceEx to NtWow64Call, as the CSR client ones, and make
nt_port.c read and write PORT_MESSAGE, PORT_VIEW and REMOTE_PORT_VIEW in i386's layouts when `c->wow` (CLIENT_ID 8
bytes, ClientViewSize 4).

Why low: few programs use LPC directly; rpcrt4's ncalrpc in ReactOS (Wine's) goes over named pipes.

Done when: rulswtest's x86 ntpipe prints 'lpc port right' and it is out of x86gaps.

## Log

- 2026-12-26: opened.
- 2026-12-26: 12-26: done: notext's NtWow64Call 8-16 for the server calls, nt_port.c's i386 PORT_MESSAGE (msg_read32/msg_write, put_ptr), read_oa_name's i386 OBJECT_ATTRIBUTES. x86 ntpipe: 'lpc port right' (job b83d); out of x86gaps: the 32-bit suite has no known gaps left.
- 2026-12-26: open -> done. x86 ntpipe lpc right
