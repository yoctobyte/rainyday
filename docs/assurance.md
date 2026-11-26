# What is checked, how, and what is not

Rainyday's promise is isolation, not the absence of bugs (ticket 0051): a
process, and a driver in user space above all, reaches only what it was
given. What that rests on is small (the memory core, the device gate,
user access and system call entry: a few thousand lines), and gets more
than tests. Four checks, the most rigorous first. Each says what it
covers and where it stops.

## 1. Contracts on small functions (tools/prove.sh, ticket 0052)

CBMC (bounded model checking of the C as it is) checks a function against
a contract stated in a harness beside it (`tools/prove/NAME.c`): for every
input, the promise holds, and no arithmetic overflows, no access leaves its
object, no pointer is bad. `tools/prove.sh --plant` puts known bugs into a
copy of the source (`tools/prove/plants`) and requires each to be found: a
harness that cannot fail proves nothing.

| function | contract | verdict |
|---|---|---|
| `user_range` (uaccess.c) | 1 exactly when every byte of [va, va+n) is below USER_TOP | all inputs |
| `user_range` (syscall.c) | the memory calls' range: on a page, rounded up to pages, within the user half, no wrap; refused ranges leave `*end` alone | all inputs |
| `bar_region` (dev/vfio.c) | an mmap offset accepted is a present, mappable BAR's pages; the range stays in them; write-combining only for a prefetchable BAR's alias | all inputs (BARs power-of-two sized, aligned, below 2^52) |

Tried and not yet in (past 15 minutes each): `do_select`'s sets for
every nfds (its loops run 1088 times from a symbolic start), and
`bar_rw`'s register accesses (in the BAR and the buffer, the MSI-X bytes
untouched), even for BARs of 8 bytes. Not covered:
everything not in the table. The functions called from a
harness's function are taken as they are where the harness includes them,
and as "anything" where they are only declared (CBMC's undefined
functions): a contract is about the function, not its callees.

CBMC needs one rewrite of valid C: `c ? array : 0` becomes
`c ? &array[0] : 0` on the lines it rejects, in a copy (8 in syscall.c).

## 2. A model of the gate (docs/assurance/gate-model.py, ticket 0053)

The device gate's rules (kernel/dev/vfio.c) as a small state machine,
with a hostile driver that does anything the system calls allow in any
order, and devices that do anything their driver makes them (and, with an
IOMMU, more). Every reachable state is explored and checked against the
promise: an untrusted driver's device reaches only memory its driver owns
and raises only interrupts it registered; a device no one holds reaches
nothing. Two worlds (two drivers; one device whose node two untrusted
users share), five hardware modes. `--plant`: eight known bugs, each
found. 34 s; in tools/regress.sh.

Not covered: that the C follows the model (the model follows the C, step
for step, by reading); timing; more than two processes and two devices.

## 3. Invariants at run time (invariants=N, ticket 0054)

A debug unit (mm/invariants.c): every Nth return to user mode the whole
core is looked at, under the big lock, and a broken invariant panics with
what broke: the allocator's free list against frames without users; each
address space's regions (list and tree agree, sorted, apart, in the user
half); each mapped user page inside a region, writable only where it may
be, executable only where it is, out of reach in a PROT_NONE region; each
frame's users at least the entries pointing at it; with an IOMMU, each
gated device blocked or on its own container's domain, each page a domain
maps pinned; each descriptor's file alive and counted. At every return,
the returning process's own regions and descriptors. The fuzzer runs with
it on, and some unit runs do.

Not covered: what the invariants do not state; states that come and go
between two checks.

## 4. Fuzzing (tools/fuzz.sh, ticket 0055)

`tools/fuzz.sh SEED MINUTES [KERNEL]`: random system calls from a user
with small limits, with arguments from a table of shapes (pointers good,
read-only, unmapped, kernel, wrapping, at a guard page; lengths 0, a page,
huge; every kind of descriptor a user can open; paths), under
invariants=64, kmalloc.poison and strict user access. A panic, a broken
invariant or a hang is a finding, with the generation that replays it.
Both compilers' kernels. `DIFF=1` with a Linux kernel and
`tools/fuzzdiff.py`: the same calls on Linux, the first different result
of each generation.

Found so far (each fixed, each with a test that failed before):
- messages a process can cause were printed unthrottled (a serial
  console: any process kept the kernel writing); now rate-limited;
- read or write of a file with no inode (pidfd, vfio container, fence,
  dma-buf): a NULL dereference;
- shmat at an address checked the range page by page: a big segment was
  a hang of the whole system;
- a PROT_NONE MAP_HUGETLB mapping's pages were reachable from user mode
  (the invariants caught it);
- RLIMIT_AS, DATA, FSIZE and NPROC were never enforced: a user could take
  all memory (and with no OOM killer, a root process's page fault then
  failed) or fill the process table (ticket 0066);
- link and rename made "." and ".." as names (a file named "." that no one
  could remove), and renameat2 ignored its flags (RENAME_NOREPLACE
  replaced what it must not);
- a system call runs with interrupts off throughout, so a long one (a
  gigabyte of getrandom) took no timer interrupt: no signal ended it and
  nothing else ran. The long loops now do the timer's work themselves,
  yield, and stop at a signal; other long calls still hold interrupts off.

Not covered: calls with structure deeper than the shapes (a valid
`struct` with one bad field is luck); root's calls; more than one user.

## Also checking

Every unit test runs on Linux first. Two compilers (gcc and pxx) build
the same kernel and run the same tests: a difference is a bug in one of
them.
