# Gibix: the prototype on Ginux (2026-11-02 .. 11-12)

pxx-built programs on Ginux's bootable kernel, our fork of tag
`bootable-kernel-final` (`githome:gibix-kernel`, two small patches: TCG
fallback without SMEP/SMAP, user stack top raised to ~890 KB).
Full log of findings: `NOTES.md`.

Runs on borg (KVM; plexus has no SMAP and only runs it under TCG, very slowly).
Programs written at runtime are started through Alpine's musl loader
(`/lib/ld-musl-x86_64.so.1 prog args`), because Ginux execs only files from
its published root filesystem. pxx's `--gibix` output (`--image-base=0x8000000000`
plus a minimal PT_DYNAMIC) is what makes that work.

| Script | What |
|---|---|
| `run-demo-on-ginux.sh` | The screenshot run: hello, pxx self-host, busybox |
| `run-musl-on-ginux.sh` | The MVP-1 run: pxx self-host, byte-identical |
| `run-ssh-on-ginux.sh` | Alpine dropbear: fails, Ginux has no incoming TCP for programs |
| `run-pxx-on-ginux.sh` | The first attempt (direct exec), rejected by Ginux |
| `render-transcript.py` | Console transcript to terminal-style PNG |
| `probe/add_dynamic.py` | Early hack before pxx had `--ldso-runnable` |

Payloads (not in git): `pxx.tgz` (a `--gibix` compiler, its sources and lib,
hello.pas) and `bb.tgz` (busybox from `tools/busybox_diff.sh --pxx-link --keep`,
objects relinked with `pascal26 --gibix --link`), served over HTTP from
`PAYLOAD_DIR`.

Screenshots in `shots/`: Ginux kernel diagnostics (`ginux: ...` lines) and its
boot self-test lines are left out; everything else is the raw console.
