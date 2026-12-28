---
id: 0015
type: umbrella
area: security
prio: 90
parent: 
blocked-by:
owner:
created: 2026-11-18
summary: Rainyday as safe as its design promises: no local root, no panic from user mode, no remote kill, drivers that stay in their walls.
---

# 0015 Security

The first audit (docs/security-audit-2026-11-18.md, 2026-11-18) found that any local user can
become root several ways, any user can panic the kernel, and one spoofed
packet hangs the machine. Most findings come from three missing
disciplines (the audit's "root causes"), so the tickets below are grouped
by fix, not one per finding.

**Threat model** (from `docs/design.md`): unattended network devices.
In order: remote attackers; local users after root; sandboxed processes
(seccomp, containers, and above all **driver processes**) after a way out;
hostile disks and devices.

**Why driver isolation is its own umbrella (0016).** Drivers as
processes, NetBSD's drivers through rump among them, is the selling
point: the code with the most bugs and the least review runs outside the
kernel. That claim holds only as far as two walls hold: the kernel's
process isolation (every ticket here) and the device gate's (0016's
tickets). Both are tested, not asserted.

**Order of work.** First the small, mechanical fixes for the critical
findings (prio 95: 0017-0022); then the two structural ones (0023 object
lifetimes, 0024 copy-in/out), which close whole classes; then the rest by
prio.

**Every fix comes with a test** in `user/` that shows the hole on the
old kernel and is closed on the new one: run on Linux first, then the gcc
and pxx kernels, and added to `tools/units.sh`. The audit's three proofs
(scratch, 2026-11-18) are the start: mprotect writing a read-only file,
NT then syscall, a self-addressed SYN.

Done when: every child is done or rejected, and a second audit (a fresh read, not this one's checklist) finds no critical or high issue.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
- 2026-11-29: the second audit (docs/security-audit-2026-11-29.md): four independent fresh reads. 3 critical and 5 high, all fixed with tests but one (gate H4, a design question: what a DRM driver may reach in its clients). About 20 medium and some low still open there. Not done: H4 and the mediums.
- 2026-11-29: Second audit (docs/security-audit-2026-11-29.md): every critical, high, medium and low fixed, each with a test failing on the old kernel where QEMU can show it; the one left is H4, a design decision for the owner (what a DRM driver process may reach of its clients' memory and descriptors).
- 2026-12-13: Owner on H4: leave it as it is (a DRM driver reaches its clients' memory, pins and fences only while their call is open, but anywhere in them) until a stricter mode is wanted. Then a build option: strict (per-driver tables of each call's pointers and descriptors, the rest refused; i915 first), with the generic part (TAKEFD and USERPTR to what a call names) possible in both modes.
- 2026-12-23: a fresh read of /dev/kvm (0166's, the largest surface added since the second audit; the node is 0666, so any user reaches it). Checked and holding: memory slots (page alignment, wrap and USER_TOP bounds, overlaps EEXIST, a moved or resized slot unmapped first); EPT faults (a writable EPT entry only over memory the VMM may write, and then after a write fault that broke any copy-on-write, so never a file's cached page it may only read, a page shared with another process or the zero page; device memory and non-RAM refused; the slot looked up again after the fault's sleep; frames pinned until their entry goes, so a munmap leaves the guest an orphaned page of the VMM's, never a freed one); fork (0056's copy of pinned private pages covers KVM's pins: a guest's writes never reach the child); a VM's or vCPU's ioctls from another mm EIO; KVM_GET/SET_MSRS bounded (4096), SET_CPUID2 bounded (KVM_CPUID_MAX); GET/SET_IRQCHIP and routing per-call buffers (fixed 12-22). From tonight's review: IA32_APIC_BASE refused bases above bit 36 (b0cadc6, now 52). Open, a distro question rather than a bug: /dev/kvm 0666 (Fedora's udev rule) or 0660 root:kvm (Debian, Ubuntu); the kernel makes it 0666.
- 2026-12-23: decided (the owner let me decide this one, directly): /dev/kvm is made 0600 root, as Linux's kernel makes it (it was 0666: any user could run guests and reach the KVM code, the largest surface added this month). udev's static_node=kvm rule gives it to group kvm, 0660, as on any Linux; with mdev only root has it.
- 2026-12-25: found while reviewing core dumps (0213): a program a user may run and not read (mode 0711) could be read all the same, through ptrace, /proc/PID/mem, process_vm_readv, and since 0213 its core. An exec of one now leaves the process not dumpable, as Linux's would_dump does, and PTRACE_PEEK and POKE refuse a tracee that became so while traced (EIO without CAP_SYS_PTRACE). Not covered: an ELF interpreter that cannot be read. In core_pattern a program's or host's name cannot be "." or "..". Both in user/coretest.c, which fails on the kernel before.
- 2026-12-25: found in the same place: elf_exec took the dynamic linker a program names (PT_INTERP) with no check but Landlock's, so a user could name a file only root may read (an ELF one), run it as one and read its text from their own process; a noexec mount did not count there either. Old, not from this month. Now it is looked up as the program itself is (find_exec: a regular file, executable by the caller, no noexec mount, Landlock), ETXTBSY when open for writing, a relative name from the current directory, and one that may be run and not read leaves the process not dumpable. While an exec with such a file loads, ptrace, /proc/PID/mem and process_vm_* are refused (exec_gains), as for set-id programs. user/interptest.c: ok on Linux 6.18; 7 checks fail on the kernel before.
- 2026-12-27: tcpfuzztest: a peer that sends anything (segments past gaps, overlapping, old; FINs early; ACKs beyond what was sent; SACK blocks false or upside down; options cut short) against TCP, after today's changes there (SACK, the probe, FINs past a gap, delayed ACKs): every byte read and every byte sent checked. Three runs of 80 s with different seeds, kmalloc.poison=1, big lock and fine locks: 327 000 segments, 78 MiB read, no fault, no wrong byte; the same on Linux. Planted bugs it finds on the first connection: a gap noted a byte too long, a resend a byte off, an early FIN given at once (its first version found none: its peer seldom filled a gap). In the quick list, 5 s. Not covered: IPv6, connections made from here, memory running out
- 2026-12-27: tcpfuzztest: IPv6 too, and connections made by the program (junk answers to its SYN before the true one). Three more runs of 80 s with new seeds, both lockings: 548 000 segments, 2390 connections in all four ways, nothing found; the same on Linux. Still not covered: memory running out, a simultaneous open
- 2026-12-28: tcpfuzztest: a third of the connections the program makes meet the peer's SYN crossing theirs. Found reading for it: simultaneous open was not there (a bare SYN answering ours was noted, never answered: the connection timed out; a program connecting to its own port too). Now SYN_RCVD and a SYN-ACK; the peer's own SYN-ACK or ACK completes it; a SYN-ACK that acknowledges our number counts whatever SYN came before it. tcplosstest crossing(), the same on Linux. Left: memory running out
- 2026-12-28: Memory running out, by fuzzing: with selftest.probe=1, 'kmalloc N' to /proc/sys/debug/probe has one allocation in N fail. tcpfuzztest runs half its time so (850,000 segments, no fault); nomemtest (new) has children use files, pipes, sockets, epoll, memory, processes and namespaces, IPC, /proc and mounts with it, and counts the blocks left. It found a panic: mkgen (procfs.c) used an uninitialised pointer when a /proc entry could not be made, so any fork or new namespace at such a moment could take the machine down. fork now fails with ENOMEM if its child's /proc entries are not whole. Same pattern fixed in sysfs.c. Also found: blocks left behind with no failure at all by mounts, namespaces and removed RAM directories (being fixed; until then nomemtest reports them and is not in the quick list).
- 2026-12-28: What is removed or unmounted now goes, with its memory, once nothing uses it. Before, a tmpfs's contents stayed for good after its last umount (20 MiB written: 20 MiB fewer free, each time), as did every removed RAM directory, every unmounted struct mount and a namespace's mounts: services and containers coming and going filled the memory. RAM directories count the inodes that name them, mounts their open files and programs (mount_hold, mount_drop: a new place that sets file->mnt must use them); working directories, roots and path walks under way are found by looking through the processes (procs_at), the rest wait on lists (fs_sweep). Also: no new names in a removed directory (ENOENT, RAM and ext2), getcwd there ENOENT and its /proc links '(deleted)'; a rename over a file no longer loses the target when memory is short, nor a symlink stays without its text. goneplacetest (Linux too), nomemtest: no kind leaves blocks; both in the quick list.
- 2026-12-28: Longer runs of nomemtest (60 rounds of nine rates a kind, about 540 runs each, 11 kinds; 8 kinds with fine locks too): no panic. Three calls left something behind when memory ran out halfway: memfd_create and shmget their file, mq_open the new queue with its name. Fixed; every kind leaves 0 blocks.
