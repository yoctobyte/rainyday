---
id: 0042
type: chore
area: docs
prio: 70
parent: 
blocked-by:
owner:
created: 2026-11-18
summary: Publish Rainyday on GitHub (yoctobyte) as a second remote, as pxx is: a cleared name, a clean tree and history, a README for strangers, and the owner's go.
---

# 0042 Rainyday on GitHub

Rainyday is private today (`githome:rainyday.git` only). The owner wants
it public on GitHub, 2026-11-18. Everything is alpha: nothing is
shipped, so known bugs (the security umbrella 0015 included) are no
reason to wait; they are listed in the open.

Steps, each a line in this log when done:

1. **The name.** The README says: trademark and domain check before
   anything goes public. "Rainyday" (and "The Rainyday Kernel"): search
   trademarks (EUIPO, USPTO) in software, GitHub/GitLab projects, the
   domain. RainOS is noted as unrelated. **Owner's decision.**
2. **Provenance and licences.** `PROVENANCE.md`, `NOTICE`, `LICENSE`
   (MIT), `CONTRIBUTING.md` (DCO, relicensing grant) read once more as a
   stranger would; every third-party file listed (the ESP-IDF PSRAM part,
   NetBSD's notices in rumpnic); `docs/rump-pxx/repros` are NetBSD-derived
   snippets: their licence noted.
3. **What the tree says about the owner's machines.** 10 files name home
   paths (`/home/neo`, `~/rainyday-payload`, `~/gibix`), 9 name hosts
   (plexus, borg). Paths become variables or "the payload directory";
   host names are harmless but say nothing to a stranger, so they go
   from user-facing docs. No secrets found (a scan for keys and tokens
   before the push, too).
4. **History.** Published whole (it is the project's story: Gibix, Gibux,
   Nilix) or squashed: **owner's decision**. Commits carry the owner's
   e-mail address; GitHub's noreply address instead is a rewrite, also
   the owner's call. The pack is 25 MB, no large blobs.
5. **README for strangers.** What it is, what runs, how to build (pxx:
   where to get it; gcc), how to test, status (alpha), the security
   audit and the tickets, the credit to NetBSD and Ginux.
6. **The remote.** `github` as the second remote (as for other repos in
   `~/fleet-notes/GIT.md`); `githome:` stays primary. Auto-sync is not
   built yet: push both by hand.

Blocked on the owner for 1 and 4; 2, 3 and 5 can be done before.

Done when: https://github.com/yoctobyte/<name> is public with the tree as above, and the README there reads well to someone who has never heard of pxx.

## Log

- 2026-11-18: opened.
- 2026-11-21: 2026-11-21: private repo https://github.com/yoctobyte/rainyday made by the owner's request, for review before it goes public; remote 'github' (githome: stays primary; push both by hand). Full history pushed (d0f9a20); history scanned for keys and tokens first: none. Steps 1 (the name) and 4 (history, e-mail in commits) still the owner's before it is made public.
- 2026-11-27: the owner: keep it private for now (the GitHub repo stays private; the steps below go on without a deadline). Step 3 done for the docs and tools: the payload directory is RAINYDAY_PAYLOAD (default ~/rainyday-payload; Makefile and every script), the dropbear bundle DROPBEAR (default in it), no home paths or host names left outside docs/tickets and prototype/. Still naming them: the tickets' logs (12 files) and prototype/NOTES.md (an ssh login with a user name): the owner's call before it is public, with the history and the name.
- 2026-12-22: public-readiness audit of every commit on every branch: no keys, passwords or tokens. NOTICE now lists every third-party file, LICENSES/ has the texts, README no longer says private, the gateway's details out of 0163/0164/0166 (still in the history). Left for the owner: history as it is or rewritten, the e-mail in commits, the name (no trademark registry searched), the old branches, the go.
- 2026-12-23: after the release, rehearsed on a scratch branch: 8fec0a5, then the kernel session's 35 commits (to 6caec39a), then branch iso9660's (to 3f09a82e): no conflict in code, only in tools/units.sh's list and 0158's log. The result on seven: units 145/146 (sleeptest, under a load of 40: the release and both branches miss some there too; then 15 of 15 rounds clean for the release and for the merged kernel in turn), the pxx, gcc and ESP32-S3 builds, a shell, fatfs, isofs, usb-storage, sd names, disk hotplug pass.
- 2026-12-23: open -> done. Public since 2026-12-23 at b183a01: https://github.com/yoctobyte/rainyday , history whole, checked without a login. The first pushes after it: the kernel session's 39 commits (dc022eb1), then the getdents fix and branch iso9660 (c917e63a; units 146/146, gcc). Not done: a search of the trademark registries for the name.
