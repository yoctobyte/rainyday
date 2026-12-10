---
id: 0102
type: feature
area: proc
prio: 45
parent:
blocked-by:
owner:
created: 2026-12-10
summary: HTTPS for wininet/winhttp: schannel's TLS (Wine's over a host TLS library through NOT or a helper), certificates from the host's store; rapps' downloads, urlmon
---

# 0102 M5: HTTPS: wininet, winhttp and schannel

Part of 0083's M5 (Wine's higher DLLs, everyday apps). From the M5 survey of
2026-12-10 (13 ReactOS programs in rulswtest's APP mode; see 0083's log).

wininet and winhttp (rapps' downloads, urlmon) need TLS: schannel's SSPI. Wine's schannel uses GnuTLS; here through NOT or a helper, the host's certificate store as the trusted roots.

Done when: an HTTPS GET through wininet and winhttp succeeds against a local test server with a test CA.

## Log

- 2026-12-10: opened.
