# Ginux / Gibix notes

## 2026-11-02 — first run on plexus

- **plexus can't run Ginux under KVM: no SMAP.** plexus's Xeon E5-2620 v2
  (Ivy Bridge) lacks SMAP, and Ginux panics at boot (`ginux: SMAP unavailable
  or inactive` → `GINUX_KERNEL_PANIC`). KVM can only expose what the host CPU
  has. Workaround: `QEMU_ACCEL=tcg` (software emulation, `-cpu max` emulates
  SMAP), which works but is slow. borg's CPU might have SMAP (Broadwell or
  later); not checked.
- Ginux pins Rust 1.99.0 + `x86_64-unknown-uefi`, but the build also needs
  `rustup target add x86_64-unknown-none`, which rust-toolchain.toml doesn't list.
- The pxx repo hook refuses `make test-*` by name, Ginux's too; prefix
  `PXX_ALLOW_FULL_SUITE=1`.
- Stock `make test-alpine` under TCG: every interactive step passes; only the
  final `GINUX_KERNEL_OK` after shutdown is missing (likely TCG timing).
- A domain defaults to 128 MiB memory and 1 CPU; pxx self-host needs ~807 MB peak RSS.

Layout: `~/gibix/ginux` (clone), `~/gibix/run-pxx-on-ginux.sh` (driver),
`~/gibix/payload-pxx` (served over HTTP to the guest), rustup in `~/.rustup`
and `~/.cargo`.

## 2026-11-02 — first pxx run on Ginux (TCG): no pxx binary can exec

Every pxx binary, even the 12 KB `hello`, is rejected: `exec plan rejection
code: 2` (ExecutableNotFound) -> ENOEXEC. Not a pxx fault. Two Ginux walls:

1. **Exec only from the published (OCI) rootfs.** `published_rootfs::process_plan`
   looks the path up in the image only, so files written at runtime (`/tmp`,
   downloads, compiler output) can never be executed. This blocks the MVP even
   after wall 2 is fixed: pxx could compile on Ginux, but nothing it produces could run.
2. **Static ET_EXEC is a toy profile** (specs/kernel/linux-elf-v0.md:132-140,
   kernel/src/linux_elf.rs:30-32): one header page, 1-5 RX pages, 1-2 RW pages,
   at most 8 pages in total, at most 8 argv strings. Only dynamically interpreted ET_DYN
   gets the general loader. Static PIE is explicitly unsupported.
   pascal26 = 7.7 MB code + 90 MB bss; busybox --pxx-link is also far beyond the cap.

pxx's syscall surface for a full self-host (strace on host): 14 distinct calls:
open lseek close read getdents64 write mmap sigaltstack rt_sigaction fchmod
gettid getrlimit exit_group arch_prctl. All implemented in Ginux; gettid and
getrlimit "Complete", the rest "Partial". mmap: 6 x 256 MB anonymous reservations;
Ginux demand-pages, so probably OK. Peak RSS ~807 MB, so set `memory-mib=2048`
(the domain default is 128).

Side bug (Ginux): after the failed exec, Alpine's busybox `time` takes a #GP
(vector 13), then spins on `Linux runtime invalid syscall context: 13 ...`
(rt_sigaction) forever.

Conclusion: without code changes the MVP is 0%. With a general static ET_EXEC
loader and exec-from-overlay patched into a Gibix fork of Ginux, it's likely:
the syscall surface is small and covered.

## 2026-11-02 — pxx side: 394-applet --pxx-link busybox is RED (regression)

`busybox_diff.sh --targets x86_64 --pxx-link --keep` (394-applet list), compiler
latest b368bf15 (commit 51fdc7bb; crtl from ~/pxx at ce8d732): 5 of 521 TUs fail,
so the link fails. Was GREEN on 2026-09-19 with compiler d43f5c29 (done/feature-a-pxx-cannot-link-...).
Failing: coreutils/stat.c (no st_atim), libbb/udp_io.c (sizeof incomplete),
networking/tls_sp_c32.c (no member x), networking/wget.c ("kept OPAQUE and
dropped its layout"), util-linux/ipcs.c (no member key). One family: struct
layout lost. Work dir: ~/gibix/tmp/bbdiff-xhvEUF. Needs a bisect d43f5c29..51fdc7bb.
- 2026-11-10: the other pxx session [3dc6d9] took this regression (reduce, bisect, ticket, fix) and will message when latest has the fix. Keep ~/gibix/tmp/bbdiff-xhvEUF until then.
- 2026-11-10: FIXED by [3dc6d9]: latest d039ce9334 (compiler b469ff66d89d) is GREEN, 394 applets,
  521 objects, byte-identical over 938 cases. Causes: `__aligned__(N)` parsed as alignment 0 (struct went
  opaque), plus missing crtl members/structs (st_atim, ipc_perm.key, msg_cbytes, in_pktinfo).
  Ticket: done/bug-c-busybox-pxx-link-went-red-on-five-refused-member-accesses.md.
  For the Gibix payload, rebuild against an export of d039ce9334 (compiler + lib + tools together),
  not ~/pxx, whose checkout may lag latest.

## 2026-11-12 — upstream pivoted: the bootable kernel is frozen

`git pull` brought in 578 commits. Ginux is now a *userspace* kernel (an ordinary process on host
Linux, mediating syscalls in the style of gVisor). The standalone kernel is frozen at the `bootable-kernel` branch /
`bootable-kernel-final` tag (4d4a53bb, 2026-11-04), "for research and historical reference".
Our tested build (ecbb3142) is an ancestor of the final tag, 217 commits back. Both walls are
still present at the final tag. So: no upstream PRs for kernel patches. Gibix = our own fork of
bootable-kernel-final (Apache-2.0), which we maintain.

## 2026-11-12 — fork created; patch A is not small

- Fork: githome:gibix-kernel.git, main = bootable-kernel-final + fork notice (8d6b21de, pushed).
  Remote `upstream` push-disabled. Upstream README: no standalone-kernel PRs or issues after 2026-11-04.
- Patch D (toolchain target) was already fixed upstream before the freeze; dropped.
- Patch C committed locally (869e6361): fall back to TCG without SMEP/SMAP; doctor reports it.
- **Exec is a fixed small window**, not a general loader (address_space.rs ~300-370):
  page directory slot 2 = main image (0x400000-0x5FFFFF, one page table), slot 3 = interpreter,
  slot 4 = runtime. The image is materialized eagerly from LINUX_RUNTIME_FRAME_CAPACITY = 440 frames;
  LINUX_ACTIVE_IMAGE_MAPPING_LIMIT = 640 pages. Big libraries come in via mmap (demand-paged,
  65535 mappings). So: pxx hello fits (after accepting ET_EXEC with bias 0 and no PT_DYNAMIC);
  pascal26 (7.7 MB code + 91 MB bss) and pxx-linked busybox do not.
- More bounded limits: LINUX_EXEC_VECTOR_LIMIT = 32, LINUX_EXEC_STACK_SIZE = PAGE_SIZE/2 (2 KB
  for argv+env).
- Options put to owner: (1) rework exec to use VMAs/demand paging, ~1.5-3k lines;
  (2) userspace launcher (needs a pxx image-base option + fixed-address mmap with PROT_EXEC; unverified);
  (3) shelve.

## 2026-11-12 — measuring option 2 (no launcher needed: Alpine's musl ld.so is the launcher)

- Ginux runs an ET_DYN without PT_INTERP as a "Static" plan at 0x400000 (published_rootfs.rs:969).
  Alpine's /lib/ld-musl-x86_64.so.1 is exactly that (4 LOADs, one X, one W, PT_DYNAMIC, GNU_STACK),
  so `/lib/ld-musl-x86_64.so.1 /tmp/prog args` is a legal exec. Since musl then loads /tmp/prog
  itself with mmap, the "exec only from rootfs" wall is bypassed for anything musl can load.
- musl's ld.so loads ET_EXEC: hint mmap at the lowest vaddr, EBUSY unless it lands there.
  It needs a PT_DYNAMIC with a valid DT_HASH (it divides by nbucket), DT_SYMTAB and DT_STRTAB.
  Without one: "Not a valid dynamic program". With an empty dynamic it segfaults in the hash lookup.
  ~/gibix/probe/add_dynamic.py appends one page with a new phdr table + a minimal dynamic section
  (nbucket=1, null symbol, empty strtab). Works on the host for hello and the full compiler.
- Ginux's user mmap window is [2^39, 2^40) (cpu.rs:78, LINUX_RUNTIME_DYNAMIC_MMAP_BASE);
  everything below 512 GB is the kernel's shared mapping, and ld-musl itself sits at 0x400000.
  So pxx images must link at >= 0x80_0000_0000. Non-fixed hints inside the window are honoured
  (linux_runtime_select_mapping). Overlay (runtime-written) files may be mmapped PROT_EXEC; pages
  are copied eagerly.
- pxx at 512 GB: variant tree ~/gibix/pxx-hi (export of 25c2b42394) with LOAD_ADDR=$8000000000
  (defs.inc) plus ONE fix: `bssBase := AlignTo(...)` truncated to 32 bits (AlignTo takes Integer);
  replaced with 64-bit `(x+7) and not 7` in elfwriter.inc. Result on host: hello runs; the 512 GB
  compiler self-hosts byte-identically (p-hi1 = p-hi2 = 51056eeef312...), and also when started
  through musl ld.so (p-hi3 identical). x86-64 codegen is effectively all rip-relative.
- pxx changes for option 2 therefore: (a) an image-base option (or a Gibix target flavour) + the
  AlignTo fix + audit; (b) emit the minimal dynamic segment. Zero Ginux changes so far.

## Option 1 measured (kernel exec rework)
The fixed exec window (slots 2/3/4, 440 eager frames, 640-entry image-mapping list) is referenced
by 51 kernel functions, ~10k lines: ~5.3k are boot-time self-verification probes asserting the
layout (verify_linux_elf_entry alone 3066 lines, verify_interpreted_elf_mapping 1425,
verify_linux_elf_mapping 838); the live path is linux_execve_at (795), linux_rootfs_execve_source
(611), run_linux_init (439), fork/clone snapshot + commit (~600). Rework diff estimate stays
1.5-3k lines, but it would touch ~10k lines of transactional code we don't know.

## 2026-11-12 — option 2 on real Ginux: hello + compile work; self-host hit the stack size
- borg (i7-6700, Skylake, SMEP+SMAP, /dev/kvm rw for rene) runs Ginux under KVM. ssh is `rene@borg`.
  Copied ginux (no target/.git) + payload + driver to ~/gibix there; no Rust needed on borg.
- Under KVM the 9 MB wget failed once: "ginux: socket receive timeout" + EAGAIN. Under TCG it was fine.
  The driver now retries the fetch.
- With ZERO kernel changes, via /lib/ld-musl-x86_64.so.1: pxx hello runs, and pxx compiles hello.pas on
  Ginux (both TCG on plexus and KVM on borg). musl's mmaps landed at 0x8000000000 as planned.
- Self-host: user page fault (write, not-present) at 0x810BE8, rsp 0x810BE0, stack-low 0x811000.
  The Ginux stack is fixed at about 448 KB (top STACK_ADDRESS=0x88_0000, grows down to the 64 KB heap end
  0x810000). On host, the self-host needs between 512 and 640 KB (ulimit -s 512 segfaults, 640 passes).
- Ginux bug: after that fault the process wasn't torn down; QEMU spun at 100% for 30+ min.
- Patch E (fork 031afa1e): STACK_ADDRESS 0x88_0000 -> 0x8F_0000 (about 890 KB), under the init mmap
  window at 0x900000.
- **MVP 1 DONE (2026-11-12, borg KVM):** with patch E (fork 031afa1e), pxx self-hosts on Gibix via ld-musl.
  /tmp/p2 sha 51056eeef3124fad... = host build. 2m27s vs 32s native. The child exit logged
  "live registry refresh snapshot failed at stage 8 / child exit using last validated process snapshot"
  (snapshot capacity hierarchy/mappings 272/65535), but the exit was clean.
- Kernel patches so far: C (TCG fallback, tooling only) + E (1 line). Option 1's exec rework isn't needed for MVP 1.

## 2026-11-12 — pxx ELF output fixed for Gibix (landed)
- pxx master b2d14ba771, latest published (latest-b2d14ba771, compiler 809fdcb8aa6e): `--image-base=<n>`,
  `--ldso-runnable`, `--gibix` (= base 0x8000000000 + ldso block), plus the bssBase 64-bit fix. Covers writeELF
  and the --link writer. Default output is byte-identical to fd876a1891; gate quick is GREEN.
- So ~/gibix/probe/add_dynamic.py and the ~/gibix/pxx-hi scratch tree are obsolete; build payloads with latest + --gibix.
- Fork pushed: githome:gibix-kernel.git main = 031afa1e (patches C + E).
- Next: busybox --pxx-link with --gibix (host first, harness via a BB_COMPILER wrapper adding --gibix), when
  plexus load allows; then the on-target build script (MVP 2/3).
- PUSHED (2026-11-12): pxx origin + github master = 5d0a7059c2 (rebased 3x over xtensa/FreeBSD commits; elfwriter
  merged with the FreeBSD PT_NOTE: headers, ldso block, note, code). latest-5d0a7059c2, compiler 038ce93b1aaf.
