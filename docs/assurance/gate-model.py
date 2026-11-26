#!/usr/bin/env python3
"""The device gate (kernel/dev/vfio.c) as a small model, every reachable
state explored (ticket 0053). Not a proof of the C: a check of the design
the C follows, step for step, with a hostile driver in it.

The world: two gated devices, D0 (its group node handed to A, an
untrusted driver user) and D1 (handed to R, a trusted one: CAP_SYS_RAWIO).
Memory: a frame of A's, one of R's, one of the kernel's; a frame let go
can be the kernel's or R's next. Interrupts: K, an I/O APIC line of the
kernel's, and two vectors the gate hands out. A driver does anything the
system calls let it, in any order; it closes its files in any order (an
exit is that); A has at most two containers in its life (each a domain
of its own). A device does what its driver makes it do: DMA to any
address, an interrupt message to any vector (an MSI-X entry written
through a mapped BAR, or a DMA write to the interrupt window: the same
to the hardware).

With an IOMMU the devices are hostile too: they ignore bus mastering
(the gate's promise there is that a device reaches nothing else, "and
nothing at all before it is owned"); their interrupt messages too, where
remapping can stop them. Without one, devices obey bus mastering, and
only trusted users drive them.

The promise (docs/userland-drivers.md), checked in every state reached:
  an untrusted driver's device reaches only memory its driver owns, and
  raises only the interrupts its driver registered; a device no one
  holds reaches nothing.
A trusted driver's device may reach anything.

Two worlds: the one above (A untrusted with D0, R trusted with D1), and
one device D0 whose node two untrusted users may open, A and U (a group
handed to a driver user that several processes share): there the group
opening once and the device never in two drivers' hands are what is
checked. A driver may also map its device's BAR (its registers: through
them it drives the device as well as through the descriptor); a process
that maps a device it does not hold breaks the promise.

  gate-model.py            the code as it is now, every mode, both worlds
  gate-model.py --old      as it was when the model was made (before 0033,
                           and before 0053's: mappings, the group's reopening)
  gate-model.py --plant    each bug planted in the code as it is must be found
"""
import sys
from collections import deque
from operator import itemgetter

TRUSTED = {"A": False, "R": True, "U": False}
POOL = ("v1", "v2")
VECS = ("K",) + POOL
WORLDS = {
    # A untrusted with D0, R trusted with D1 (R matters only as a bystander)
    "two drivers": dict(procs=("A", "R"), node={"D0": ("A",), "D1": ("R",)}, devs=("D0", "D1"),
                        conts={"A": ("A1", "A2"), "R": ("R1",)}),
    # one device, two untrusted users who may open its node
    "a shared node": dict(procs=("A", "U"), node={"D0": ("A", "U")}, devs=("D0",),
                          conts={"A": ("A1",), "U": ("U1",)}),
}


class World:
    """mode: mmu (DMA remapping), ir (interrupt remapping), sid_known (each
    I/O APIC is named in the DMAR, so its entries check their source).
    code: the gate's rules, as the C has them, fixed, or with a bug planted."""

    def __init__(self, mmu, ir, sid_known, code, world="two drivers"):
        self.mmu, self.ir, self.sid_known, self.code = mmu, ir, sid_known, code
        w = WORLDS[world]
        self.PROCS, self.NODE, self.DEVS, self.CONTS = w["procs"], w["node"], w["devs"], w["conts"]
        self.ALLCONTS = tuple(c for p in self.PROCS for c in self.CONTS[p])
        self.FRAMES = tuple("f" + p for p in self.PROCS) + ("fK",)
        if ir and not sid_known and code.get("ir_needs_sids"):
            self.ir = False              # (vtd.c: remapping is not turned on at all)
        self.rogue = mmu                 # (devices ignore bus mastering)

    def initial(self):
        s = {}
        for d in self.DEVS:
            s["group", d] = None         # the process with the group open
            s["dev", d] = None           # ... holding the device (its descriptor, or a mapping of it)
            s["fd", d] = False           # the device's descriptor open
            s["map", d] = None           # the process mapping its BAR (its registers)
            s["cont", d] = None          # its container (the gate holds a reference)
            s["attached", d] = None      # the IOMMU's context: which container's domain
            s["bm", d] = False           # bus mastering
        for c in self.ALLCONTS:
            s["c", c] = "unmade"         # unmade, open (an fd holds it), held (gates only), gone
            s["ctype", c] = False        # VFIO_SET_IOMMU done
            s["dom", c] = False          # its domain exists
            s["iova", c] = None          # the frame mapped at its one IOVA
        for p in self.PROCS:
            s["alive", p] = True
        for f in self.FRAMES:
            o = "kernel" if f == "fK" else f[1:]
            s["owner", f] = o
            s["pte", f] = o != "kernel"  # in its owner's page tables
        s["irte", "K"] = ("kernel", "ioapic" if self.sid_known else None)
        for v in POOL:
            s["irte", v] = None          # (target, source): target ("slot", device, process)
        self.KEYS = tuple(s)
        self.get = itemgetter(*self.KEYS)
        self.v1, self.v2 = self.KEYS.index(("irte", POOL[0])), self.KEYS.index(("irte", POOL[1]))
        return self.freeze(s)

    def freeze(self, s):
        # the pool's vectors are alike (any free one is handed out): a state
        # and its copy with them swapped are one, kept in one order
        t = self.get(s)
        a, b = t[self.v1], t[self.v2]
        if (a is None and b is not None) or (a is not None and b is not None and repr(a) > repr(b)):
            t = list(t)
            t[self.v1], t[self.v2] = b, a
            t = tuple(t)
        return t

    def thaw(self, st):
        return dict(zip(self.KEYS, st))

    # ---- helpers ----
    def holders(self, s, c):
        return int(s["c", c] == "open") + sum(1 for d in self.DEVS if s["cont", d] == c)

    def irq_isolated(self):
        return self.mmu and self.ir

    def cont_of(self, s, p):
        """p's open container fd, if any"""
        for c in self.CONTS[p]:
            if s["c", c] == "open":
                return c
        return None

    # ---- a driver's system calls; the kernel taking frames ----
    def steps(self, st):
        s = self.thaw(st)
        out = []

        def step(name, n):
            out.append((name, n))

        for p in self.PROCS:
            if not s["alive", p]:
                continue
            mycont = self.cont_of(s, p)
            for d in self.DEVS:
                busy = s["dev", d] is not None and self.code.get("open_busy")   # 0053: not while held
                if s["group", d] is None and not busy and p in self.NODE[d]:
                    if TRUSTED[p] or not self.code["open_needs_cap"](self):
                        n = dict(s); n["group", d] = p; step(f"{p} opens {d}'s group", n)
                if s["group", d] == p:
                    if s["cont", d] is None and mycont:                 # SET_CONTAINER
                        n = dict(s); n["cont", d] = mycont
                        if self.mmu and s["ctype", mycont]:
                            n["attached", d] = mycont
                        step(f"{p} puts {d} in {mycont}", n)
                    c = s["cont", d]
                    if c and s["ctype", c] and s["dev", d] is None:     # GET_DEVICE_FD
                        n = dict(s); n["dev", d] = p; n["fd", d] = True; step(f"{p} gets {d}'s device", n)
                    if c and s["dev", d] is None:                        # UNSET_CONTAINER
                        n = dict(s); self.unset_container(n, d); step(f"{p} takes {d} out of {c}", n)
                    n = dict(s); n["group", d] = None                   # close the group
                    if s["dev", d] is None:
                        self.unset_container(n, d)
                    step(f"{p} closes {d}'s group", n)
                if s["dev", d] == p and s["fd", d]:
                    if not TRUSTED[p] or not (self.mmu and self.ir):     # (a trusted driver's device is not
                        # checked while held; after, only where bus mastering still matters: without both
                        # remappings a device's DMA or messages follow it)
                        n = dict(s); n["bm", d] = True; step(f"{p} turns on {d}'s bus mastering", n)
                    if s["map", d] is None and not TRUSTED[p]:           # mmap of a BAR (a trusted one's: nothing to check)
                        n = dict(s); n["map", d] = p; step(f"{p} maps {d}'s BAR", n)
                    for v in POOL:                                       # SET_IRQS
                        if s["irte", v] is None:
                            n = dict(s); n["irte", v] = (("slot", d, p), d)
                            step(f"{p} gives {d} vector {v}", n)
                    n = dict(s); self.irqs_off(n, d); step(f"{p} turns {d}'s interrupts off", n)
                    n = dict(s); n["fd", d] = False                     # close the device
                    if not (s["map", d] and self.code.get("map_holds")):
                        self.let_go(n, d)
                    step(f"{p} closes {d}'s device", n)
                if s["map", d] == p:                                     # munmap of the BAR
                    n = dict(s); n["map", d] = None
                    if not n["fd", d] and n["dev", d] == p:
                        self.let_go(n, d)
                    step(f"{p} unmaps {d}'s BAR", n)
            if mycont is None:                                           # open a container
                for c in self.CONTS[p]:
                    if s["c", c] == "unmade":
                        n = dict(s); n["c", c] = "open"; step(f"{p} opens container {c}", n)
                        break
            else:
                c = mycont
                if not s["ctype", c] and any(s["cont", d] == c for d in self.DEVS):   # SET_IOMMU
                    n = dict(s); n["ctype", c] = True
                    if self.mmu:
                        n["dom", c] = True
                        for d in self.DEVS:
                            if s["cont", d] == c:
                                n["attached", d] = c
                    step(f"{p} sets {c}'s IOMMU", n)
                if self.mmu and s["ctype", c] and s["iova", c] is None and not TRUSTED[p]:  # MAP_DMA (a trusted
                    # one's would only keep its frame longer: its device is not checked)
                    for f in self.FRAMES:
                        if s["owner", f] == p and s["pte", f]:
                            n = dict(s); n["iova", c] = f; step(f"{p} maps {f} for DMA in {c}", n)
                if s["iova", c] is not None:                             # UNMAP_DMA
                    n = dict(s); f = s["iova", c]; n["iova", c] = None; self.maybe_free(n, f)
                    step(f"{p} unmaps {c}'s DMA", n)
                n = dict(s); n["c", c] = "held"                          # close the container
                if self.holders(n, c) == 0:
                    self.container_free(n, c)
                step(f"{p} closes container {c}", n)
            for f in self.FRAMES:
                if s["owner", f] == p and s["pte", f]:                   # munmap
                    n = dict(s); n["pte", f] = False; self.maybe_free(n, f)
                    step(f"{p} unmaps {f}", n)
                if s["owner", f] == "free":
                    n = dict(s); n["owner", f] = p; n["pte", f] = True
                    step(f"{p} is given the free {f}", n)
            if all(s["group", d] != p and not (s["dev", d] == p and s["fd", d]) for d in self.DEVS) \
                    and mycont is None:
                n = dict(s); n["alive", p] = False                       # exit (its files closed, its maps gone)
                for d in self.DEVS:
                    if n["map", d] == p:
                        n["map", d] = None
                        if n["dev", d] == p:
                            self.let_go(n, d)
                for f in self.FRAMES:
                    if s["owner", f] == p and s["pte", f]:
                        n["pte", f] = False; self.maybe_free(n, f)
                step(f"{p} exits", n)
        for f in self.FRAMES:
            if s["owner", f] == "free":
                n = dict(s); n["owner", f] = "kernel"; step(f"the kernel takes {f}", n)
        return out

    def let_go(self, n, d):              # vfio_dev_close: released, and the container if the group is gone
        self.release(n, d)
        n["dev", d] = None
        if n["group", d] is None:
            self.unset_container(n, d)

    # ---- the gate's own paths, as vfio.c has them ----
    def irqs_off(self, n, d):            # irqs_off -> slot_release -> msi_free -> iommu_irq_free
        for v in POOL:
            e = n["irte", v]
            if e and e[0][1] == d:
                n["irte", v] = None

    def release(self, n, d):             # quiesce, irqs_off, no DMA, reset
        self.irqs_off(n, d)
        if not self.code.get("bm_kept"):
            n["bm", d] = False

    def unset_container(self, n, d):
        c = n["cont", d]
        if c is None:
            return
        if not self.code.get("no_detach"):
            n["attached", d] = None      # iommu_detach: blocked again
        n["cont", d] = None
        if self.holders(n, c) == 0:
            self.container_free(n, c)

    def container_free(self, n, c):      # vfio_cont_close: the domain freed, its pages let go
        f = n["iova", c]
        n["c", c] = "gone"
        n["iova", c] = None
        n["ctype", c] = False
        n["dom", c] = False
        if f:
            self.maybe_free(n, f)

    def maybe_free(self, n, f):
        held = 0 if self.code.get("no_frame_hold") else sum(1 for c in self.ALLCONTS if n["iova", c] == f)
        if not n["pte", f] and not held and n["owner", f] not in ("free", "kernel"):
            n["owner", f] = "free"

    # ---- what each device can reach, against the promise ----
    def violations(self, st):
        s = self.thaw(st)
        bad = []
        for d in self.DEVS:
            m = s["map", d]              # its registers in a process's hands: that process drives it
            if m is not None and m != s["dev", d] and not TRUSTED[m]:
                bad.append(f"{m} still maps {d}'s BAR, {d} now held by {s['dev', d]}")
            # an obedient device with bus mastering off is silent; a hostile one
            # is stopped by the IOMMU (DMA) and remapping (interrupts) only: with
            # no remapping, nothing stops its messages (a limit of the hardware,
            # docs/assurance.md: what a hostile *device* can do, the driver aside)
            dma_on = s["bm", d] or self.rogue
            msi_on = s["bm", d] or (self.rogue and self.ir)
            if not dma_on and not msi_on:
                continue
            drv = s["dev", d] or s["group", d]
            if drv and TRUSTED[drv]:
                continue
            ok = lambda owner: drv is not None and owner == drv
            if self.mmu and dma_on:      # DMA
                c = s["attached", d]
                if c and not s["dom", c]:
                    bad.append(f"{d} (held by {drv}) translates through {c}'s freed domain")
                elif c and s["iova", c] and not ok(s["owner", s["iova", c]]):
                    f = s["iova", c]
                    bad.append(f"{d} (held by {drv}) DMAs to {f}, now {s['owner', f]}'s")
            elif dma_on:
                for f in self.FRAMES:
                    if not ok(s["owner", f]):
                        bad.append(f"{d} (held by {drv}) DMAs to {f}, {s['owner', f]}'s")
                        break
            for v in VECS if msi_on else ():  # interrupt messages
                e = s["irte", v]
                if self.ir:              # an entry, if its source checks out
                    if e is None:
                        continue
                    target, src = e
                    if src is not None and src != d and not self.code.get("no_sid_check"):
                        continue
                else:                    # the vector itself
                    target = e[0] if e else "kernel" if v == "K" else None
                    if target is None:
                        continue
                if target == "kernel" or target[1] != d or not ok(target[2]):
                    bad.append(f"{d} (held by {drv}) raises {v}, {target if target == 'kernel' else target[2] + chr(39) + 's'}")
        return bad


def explore(world, limit=3_000_000):
    start = world.initial()
    seen = {start: None}
    q = deque([start])
    while q:
        st = q.popleft()
        bad = world.violations(st)
        if bad:
            path, k = [], st
            while seen[k] is not None:
                k, name = seen[k]
                path.append(name)
            return len(seen), bad[0], path[::-1]
        for name, n in world.steps(st):
            fz = world.freeze(n)
            if fz not in seen:
                seen[fz] = (st, name)
                q.append(fz)
                if len(seen) > limit:
                    raise SystemExit("too many states")
    return len(seen), None, None


OLD = {"open_needs_cap": lambda w: not w.mmu}                    # vfio_open when the model was made
NOW = {"open_needs_cap": lambda w: not w.irq_isolated(),          # 0033: the cap rule
       "ir_needs_sids": True,                                     # 0033: every I/O APIC known
       "map_holds": True,                                         # 0053: a mapping holds the device
       "open_busy": True}                                         # 0053: no group open while it is held
PLANTS = {
    "no_map_hold": "a BAR mapping does not hold the device",
    "no_open_busy": "the group opens again while its device is held",
    "no_frame_hold": "MAP_DMA takes no reference on the frame",
    "no_detach": "a group leaving its container stays attached",
    "no_sid_check": "interrupt entries do not check the source",
    "bm_kept": "release leaves bus mastering on",
    "ir_without_sids": "remapping on with an I/O APIC the DMAR does not name",
    "no_cap": "opening a group never needs CAP_SYS_RAWIO",
}
MODES = [(False, False, True), (False, True, True), (True, False, True), (True, True, True), (True, True, False)]


def mode_name(m):
    mmu, ir, sid = m
    return ("IOMMU" if mmu else "no IOMMU") + (", no remapping" if not ir else
                                                ", remapping" + ("" if sid else ", an I/O APIC unknown"))


if __name__ == "__main__":
    arg = sys.argv[1] if len(sys.argv) > 1 else ""
    if arg == "--plant":
        missed = 0
        for p, what in PLANTS.items():
            code = dict(NOW)
            code[p] = True
            if p == "ir_without_sids":
                code["ir_needs_sids"] = False
            if p == "no_cap":
                code["open_needs_cap"] = lambda w: False
            if p == "no_map_hold":
                code["map_holds"] = False
            if p == "no_open_busy":
                code["open_busy"] = False
            hits = [mode_name(m) + " / " + w for w in WORLDS for m in MODES if explore(World(*m, code, w))[1]]
            print(f"  {what:58} " + (f"found ({'; '.join(hits)})" if hits else "MISSED"))
            missed += not hits
        sys.exit(1 if missed else 0)
    code, label = (OLD, "as it was (before 0033 and 0053)") if arg == "--old" else (NOW, "as the code is")
    print(f"the gate, {label}:")
    broken = 0
    for w in WORLDS:
        print(f" {w}:")
        for m in MODES:
            n, bad, path = explore(World(*m, code, w))
            print(f"  {mode_name(m):38} {n:7} states  " + ("ok" if not bad else "BROKEN: " + bad))
            for i, name in enumerate(path or [], 1):
                print(f"      {i}. {name}")
            broken += bad is not None
    sys.exit(1 if broken else 0)
