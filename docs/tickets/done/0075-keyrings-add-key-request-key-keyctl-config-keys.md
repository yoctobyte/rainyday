---
id: 0075
type: feature
area: security
prio: 50
parent: 0070
blocked-by:
owner:
created: 2026-12-04
summary: Linux keyrings (add_key, request_key, keyctl) as the build option CONFIG_KEYS: systemd's per-service session keyrings, cryptsetup, logins; owner's decision 2026-12-04
---

# 0075 Keyrings: add_key, request_key, keyctl (CONFIG_KEYS)

What and why.

Done when: 

## Log

- 2026-12-04: opened.
- 2026-12-04: Owner's decision (2026-12-04, relayed by poke): implement keyrings, as a build-time option so a smaller core stays buildable; supporting systemd is a goal. Done: kernel/keys.c, the unit CONFIG_KEYS (on in pc; off: ENOSYS, as a Linux without CONFIG_KEYS). Types keyring, user, logon; the thread, process, session, user and user-session keyrings with Linux's lifetimes (session inherited by fork and kept across exec; thread and process keyrings neither); possession and the four permission bytes; add_key (an existing key of that description updated), request_key and KEYCTL_SEARCH (no upcall: ENOKEY), GET_KEYRING_ID, JOIN_SESSION_KEYRING, UPDATE, REVOKE, CHOWN, SETPERM, DESCRIBE, CLEAR, LINK (cycles EDEADLK), UNLINK, READ, SET_REQKEY_KEYRING, SET_TIMEOUT, GET_SECURITY (empty), SESSION_TO_PARENT, INVALIDATE, CAPABILITIES; quotas as Linux's defaults (200 keys, 20000 bytes a uid but root's; 8192 in all). Not here: the request-key upcall, instantiation, asymmetric/encrypted/trusted/big_key types, persistent and group keyrings, /proc/keys, watches, restrictions. user/keystest (passes on Linux too). In the GNOME boot systemd gives the session its _ses keyring (keyctl show @s). The microvm profile builds without it.
- 2026-12-04: open -> done. What was asked is in (keyrings as a build option; systemd uses them in the GNOME boot). Left for when something needs them: the request-key upcall, key instantiation, the asymmetric/encrypted/trusted/big_key types, persistent keyrings, /proc/keys.
- 2026-12-05: Extras: /proc/keys and /proc/key-users in Linux's formats (only keys the reader may view, as Linux; only with the unit on); KEYCTL_GET_PERSISTENT (_persistent.UID, one per uid, kept by the kernel three days past its last get, linked where asked; another uid's needs CAP_SETUID; KEYCTL_CAPABILITIES says so). keystest. Found on the way: kprintf's %5d put a negative number's sign before the padding ('-   1'); fixed ('   -1'). Still left: the request-key upcall, instantiation, the asymmetric/encrypted/trusted/big_key types.
