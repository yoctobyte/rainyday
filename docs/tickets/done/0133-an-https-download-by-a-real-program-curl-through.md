---
id: 0133
type: feature
area: proc
prio: 50
parent: 0131
blocked-by:
owner:
created: 2026-12-12
summary: HTTPS downloads by real programs against rulswtest's https-srv: aria2 through Schannel (its own certificate check), curl (LibreSSL) through crypt32's root store; a rogue CA's server refused by both
---

# 0133 An HTTPS download by a real program: aria2 through Schannel, curl through crypt32's store

What and why. The app round's (0131) download: a real program fetching over HTTPS on NOT, the server's certificate
from the test CA NOT trusts (NOT_CA_FILE), and a rogue CA's server refused.

Done when: tools/apps-check.sh's curl and aria2 pass: the body fetched, the rogue refused (curl 60; aria2 an error,
no request sent), the https-srv GET seen.

## Log

- 2026-12-12: opened.
- 2026-12-12: curl (8.24.0 from curl.se, mingw): its build has LibreSSL, not Schannel; it trusts the Windows store
  (crypt32's Root, NOT's CA). Missing imports first (0xc0000139): ws2_32's inet_pton/InetNtopW... (0025: their
  Vista gate lifted), iphlpapi's if_nametoindex (0026). Then PASS: body right, rogue exit 60, TLS 1.3 GET.
- 2026-12-12: aria2 1.37.0 (WinTLS: Schannel). Imports: iphlpapi's FreeMibTable, GetBestRoute2,
  GetUnicastIpAddressTable (0026, from c-ares), msvcrt's _difftime64 (0027; msvcrt now built: ros-build's core set).
  Then, one at a time:
  - GetAdaptersAddresses gave a broken unicast list (aria2's fault at +0x570d5): a DNS server name that fails to
    convert (the empty NameServer) had its structure written but not taken, so the next adapter was laid over it,
    its FirstUnicastAddress the stale iSockaddrLength 0x10. 0028: converted first, nothing written on failure.
  - schannel gave back only ISC_RET_ALLOCATED_MEMORY; aria2 checks it got all it asked (0x819c). 0029: the
    stream, sequence, replay and confidentiality bits always, the rest as asked (newer Wine's).
  - SECPKG_ATTR_CIPHER_INFO unsupported: aria2 takes its protocol from it (assert(0) otherwise). 0029: from the
    connection info and mbedtls' suite (0x303 for TLS 1.2, the suite's id and name).
  - Then it downloaded, and so did the rogue: ReactOS's schannel checks no certificate (mbedtls VERIFY_NONE) and
    ignored SCH_CRED_AUTO_CRED_VALIDATION. 0029: after the handshake, unless the credential or the request asks
    for manual validation, crypt32's chain and SSL policy with the target name (SCH_CRED_NO_SERVERNAME_CHECK
    honoured; revocation not checked): CERT_E_UNTRUSTEDROOT -> SEC_E_UNTRUSTED_ROOT, CN -> WRONG_PRINCIPAL...
  - crypt32 (0030, 56ca095's only: crypt32 now built): the SSL policy matched no iPAddress name (a server named
    127.0.0.1 refused), and took a partial chain (an issuer in no store) as trusted: so the rogue was taken. Both
    fixed: an IPv4 iPAddress entry matched, a partial chain CERT_E_UNTRUSTEDROOT (as Windows).
  Found on the way: wininet's and winhttp's rogue refusal in nthttps-check (12057) was a revocation failure, not
  the CA: with a partial chain taken they did not check trust either. Fixed by 0030 for them too.
  aria2 PASS: TLS 1.2 ECDHE-RSA-AES256-GCM-SHA384, body right; the rogue refused (800b0109) before any request.
- 2026-12-12: ntcon stalled once in the suite run with these (0127's signature): its cause found in the kernel,
  0136 (a pty slave's write drops what the master's ring has no room for); not from this work.

2026-12-12: done. With crypt32, schannel and msvcrt built from 56ca095 by ros-build: the suite PASSES, nthttps-check PASSES (untrusted codes unchanged: 12057 and 12157), and apps-check PASSES all ten apps (putty, 7zip, notepadpp, sumatrapdf, jpegview, 7zipmsi, winforms, mpg123, curl, aria2).
