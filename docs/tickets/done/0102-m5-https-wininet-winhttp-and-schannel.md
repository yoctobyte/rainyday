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
- 2026-12-11: done.
  - **TLS:** no host library or helper needed. ReactOS's schannel carries mbedTLS 2.16 (TLS 1.2), which
    worked once the rest was in place.
  - **Trusted roots, the host's** (not/nt_certs.c, nt_reg.c):
    - At start NOT reads the host's PEM bundle: `$NOT_CA_FILE`, else the Debian, Fedora, Alpine or
      openSUSE path. Parsing and SHA-1 were checked against openssl: all 112 of the host's bundle match.
    - Each root goes into the registry Root stores, machine and user (the live CD's crypt32, older Wine
      code, reads only the user one; newer ones read the machine one). The keys are volatile and rebuilt
      at every start, so a root the host drops is gone; a root a program adds lasts until NOT stops.
  - **DNS Client** (Dnscache: dnsrslvr in svchost) added to machine.reg as nettcpip.inf has it, but run as
    LocalSystem: NOT logs no NetworkService on, and as that account it never started (1077). Every name,
    localhost included, is resolved by RPC to it, so names need NOT's services (not-start). rasadhlp.dll
    (Winsock loads it by name) is now staged and bundled.
  - **NOT fixes:**
    - NtDuplicateObject of registry key handles (crypt32's registry stores duplicate theirs).
    - FileCompletionNotificationInformation on sockets: flag 1 means no completion packet for an
      operation that succeeds at once.
  - **Bundle:** schannel and rsaenh added (loaded by name). rsaenh must be registered (not-register does
    it) and lsass running (its random numbers) before crypt32 can hash certificates.
  - **Check: tools/nthttps-check.sh** (APP mode with services, as at a real start). user/nthttps.c GETs
    https://localhost through wininet and winhttp from user/https-srv.c: a static OpenSSL server, with
    certificates from tools/https-test-certs.sh made fresh each run. Results:
    - The test CA's certificate: "200, rainyday https ok" through both.
    - The rogue CA's: refused by both (wininet 12057: its chain is partial, Windows' code for that;
      winhttp 12157), with no request sent.
    - TLS 1.2, ECDHE-RSA-AES256-GCM-SHA384.
  - **Why not in the plain suite:** its services don't come up there (lsass has already run and been
    killed; Dnscache never answers), so names don't resolve and nthttps hangs. The server, certificates and
    NOT_CA_FILE are in every rulswtest run; the APP-mode filter now also prints /tmp/bg-*.out (APPBG's,
    APPPRE's).
  - **Not covered:** rapps' downloads and urlmon (they sit on wininet; untried); the host's real bundle
    against a real site (the VM has no outside network).
  - **Seen:** plain `timeout` (SIGTERM) did not end two hung NT programs (ntaudio with the old winmm,
    nthttps waiting on a name); `timeout -s KILL` did. Not looked into yet.
