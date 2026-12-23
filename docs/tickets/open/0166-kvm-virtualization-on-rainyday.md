---
id: 0166
type: feature
area: virt
prio: 40
parent: 0164
blocked-by:
owner:
created: 2026-12-21
summary: Virtualization: libvirt and QEMU on Rainyday, then /dev/kvm (Linux's ABI) on Intel VT-x, later AMD-V
---
# Virtualization on Rainyday

The owner (12-21) wants Rainyday to run VMs through libvirt. Linux's ABI (/dev/kvm) is the target, so QEMU, libvirt,
cloud-hypervisor and Firecracker run unchanged.

## Steps

1. **libvirt and QEMU without KVM (TCG):** user space only. See what
   libvirtd needs from the kernel (cgroups, namespaces, bridges, tap).
2. **/dev/kvm on VT-x, QEMU first:** VMXON per CPU, a VMCS per vCPU, EPT
   built from the VMM's memory slots (faulted in from its address space),
   KVM_RUN with the shared kvm_run page; exits to user space for port
   I/O, MMIO, HLT, shutdown. QEMU's kernel_irqchip=off keeps the PIC,
   APIC and IOAPIC in QEMU, so the kernel only injects interrupts
   (KVM_INTERRUPT, the interrupt window). CPUID, MSRs, XSAVE, the FPU.
3. **In-kernel irqchip, irqfd, ioeventfd:** what cloud-hypervisor and
   Firecracker need, and fast virtio for QEMU.
4. **AMD-V (SVM)** for ford's Ryzen.

## Security

This is core kernel code (umbrella 0051's few thousand lines to check
twice). Keep the kernel's part small: devices stay in user space. Two
risks to design for:
- A guest must never reach memory its VMM did not give it. EPT is built
  only from the VMM's own pages, and freed when they go.
- KVM's ABI expects the kernel to decode an MMIO access's instruction.
  That is an x86 decoder in the kernel. Keep it to the moves MMIO uses,
  refuse the rest (the vCPU exits with an error), and fuzz it.

## Testing

plexus's Xeon (VT-x, EPT) runs nested VMX: Rainyday in QEMU with
-cpu host, and a guest inside it. Then the NUC (Intel) on hardware.

## Log
- 2026-12-22: step 1 (no kernel change): Alpine on Rainyday runs libvirt 12.3 (virtqemud, the modular daemon; monolithic libvirtd stops: its cloud-hypervisor driver wants /dev/kvm) and QEMU 11.0 under TCG: virsh define/start, cgroup2, QEMU's seccomp sandbox; a Rainyday kernel boots as the guest, serial to a file. Needs /sys mounted (libvirt reads devices/system/cpu/online; without it 'cause unknown'). Missing: bridges (ip link add type bridge: EOPNOTSUPP, so no virbr0/NAT network; tap works), io_uring (QEMU falls back), /dev/mem (dmidecode; DMI from sysfs is enough).
- 2026-12-22: bridges (net/bridge.c): ip link add NAME type bridge, ip link set PORT master NAME / nomaster, ip link del, brctl's SIOCBRADDBR/DELBR/ADDIF/DELIF; MAC learning (128 entries, 300 s), flooding of group and unknown destinations, never back out the port a frame came in by, IEEE link-local groups not forwarded; the bridge its own interface (address, ARP, IPv6). /sys/class/net/BR/bridge/{forward_delay,stp_state,...} kept (no STP). Links report IFLA_MASTER and IFLA_LINKINFO kind. NLM_F_EXCL on an existing name: EEXIST. 16 interfaces (was 8). nft: an empty nat base chain is taken (libvirt makes guest_nat for every network), a rule in it or a drop policy EOPNOTSUPP. brtest (new, quick list), nfttest. libvirt's isolated network now gets past bridge and firewall setup, and stops at `tc qdisc add dev virbr0 root handle 1: htb` (no tc here). NAT networks also need IPv4 forwarding and masquerade, neither here yet.
- 2026-12-22: libvirt's network starts (an isolated one, virbr1 with dnsmasq) and a guest with an interface on it runs. Two more pieces: tc (netlink.c): a root qdisc that shapes nothing (htb without classes, noqueue, pfifo_fast, fq_codel; shown in a dump and IFLA_QDISC) and a u32 filter whose actions are csum alone (libvirt's DHCP checksum fix; our checksums are always whole), a class, another qdisc or action EOPNOTSUPP. A pipe read woken by its last writer's exit gave EINTR when the writer's SIGCHLD came with it (dnsmasq: 'failed to read lease file: Interrupted system call', its lease helper's output); now as Linux's wait_event: EINTR only if nothing came (read, write, splice's wait); pipesztest checks it (failed before). brtest checks tc. Next for NAT networks (libvirt's default): IPv4 forwarding and masquerade.
- 2026-12-22: NAT networks (libvirt's default): IPv4 forwarding and NAT. net.c: /proc/sys/net/ipv4/ip_forward (and conf/all|default|lo/forwarding, one switch) takes 1; a packet to another host is routed on: TTL down by one (time exceeded from our address at the end), no route: network unreachable, too big with DF: fragmentation needed with the next hop's MTU, else fragmented out; the filter's forward and postrouting hooks between; a forwarded fragment goes as it is unless NAT is on (then put together first, as Linux's conntrack). Output routes again when output's NAT changed the destination. nft.c: NAT bindings on conntrack (4096, hashed both ways; the timeouts conntrack's): nat chains of ip tables run for a connection's first packet; masq (with a port range), nat snat/dnat (address and port ranges), redir, and iptables-nft's MASQUERADE, SNAT, DNAT (revisions 0-2) and REDIRECT. Destination changed at prerouting/output, source at postrouting/input, as Linux's; ports kept unless taken (then another, from the range); an echo's identifier likewise; checksums adjusted (RFC 1624); an ICMP error about a connection changed with its quoted packet; conntrack's state looks answers up as without NAT (ct state established through masquerade). Refused (EOPNOTSUPP): NAT in an ip6 or inet table, in a filter chain or where its hook cannot do it (dnat at postrouting), netmap and port offsets. nfttest: two TUN interfaces as guest network and world: forwarding off/on, TTL, masquerade (a clash moved to another port), answers, a related ICMP error, an echo, dnat and its answer, a libvirt-like forward filter. Alpine: libvirt's default network (virbr0, NAT) autostarts: its guest_nat rules taken, ip_forward 1; a guest on it runs. Not checked: a guest's own traffic through it (the guest kernel has no userland).
- 2026-12-22: step 2, /dev/kvm on VT-x (arch/x86_64/kvm.c, kvm_emul.c, vmx_entry.S; the unit CONFIG_KVM, on in pc). Linux's ABI (API 12): KVM_CREATE_VM/VCPU, memory slots (read-only ones too: writes are MMIO; dirty logging taken, every page said dirty), KVM_RUN with the kvm_run page and the port I/O page, regs/sregs/FPU/XSAVE/XCRs/MSRs/CPUID2/vcpu events/debug registers/MP state, KVM_INTERRUPT, KVM_NMI, ioeventfds, KVM_GET/SET_CLOCK, MCE banks, immediate_exit. VMX: controls from the TRUE MSRs, EPT (4 KiB pages faulted in from the VMM's memory, each frame pinned until its entry goes; entries removed with every vCPU kicked out and an INVEPT before its next entry, all CPUs after a VM goes), unrestricted guest; all MSRs exit (a table, the rest #GP), CR0/CR4/CR8 exit (CR8: else the guest sets the host's TPR), #AC and #DB intercepted (CVE-2015-5307/8104), the host's interrupts and NMIs taken at exits, guest FPU/XCR0/syscall MSRs switched around the run loop; exits that touch guest memory (EPT faults, MMIO decoding, string I/O, PAE PDPTEs) handled with the vCPU off the CPU, as they may sleep. MMIO decoder: MOV forms and MOVZX/MOVSX, the rest an emulation error. kvmtest (new): a real-mode guest through the raw API: OUT, IN, MMIO write/read, rep outsb, an ioeventfd, a read-only slot, CPUID, HLT, a looping guest stopped by a signal; gcc and pxx. QEMU 11 inside Alpine on Rainyday passes its capability checks and stops at "KVM does not support userspace APIC": upstream QEMU needs an in-kernel local APIC (kernel-irqchip=split at least): step 3 next.
- 2026-12-22: step 3 done: kernel-irqchip=split. kvm_lapic.c is each vCPU's local APIC (registers by in-kernel MMIO, priorities, IPIs, INIT/SIPI, timer by the VMX-preemption timer and HLT's timed sleep, CR8 as TPR, EOI of a level vector exits KVM_EXIT_IOAPIC_EOI). MSIs by KVM_SIGNAL_MSI, KVM_IRQ_LINE and irqfds over GSI routes (eventfd hook). kvmclock (SeaBIOS and guests read the TSC rate from it). EPT faults map a 16-page block. Upstream QEMU 11 with -machine pc,accel=kvm,kernel-irqchip=split inside Alpine on Rainyday on seven boots a Rainyday guest with 1 and 2 vCPUs (cpus right, 2 s sleep 2.004 s, wall clock right). Not yet: the full in-kernel irqchip (PIC, IOAPIC, PIT: libvirt's default), x2APIC, AMD-V.
- 2026-12-22: step 3, the full in-kernel irqchip (kvm_irqchip.c): KVM_CREATE_IRQCHIP (the two 8259s as QEMU's i8259, ELCR; the IOAPIC at 0xFEC00000, version 0x11, 24 pins, remote IRR cleared by the APIC's EOI), KVM_CREATE_PIT2 (the 8254's three channels, read-back, port 0x61; channel 0 an edge on GSI 0 per period, no catch-up burst, not faster than 10 kHz), GET/SET_IRQCHIP, GET/SET_PIT2, KVM_IRQ_LINE_STATUS, GSI routes with several entries per GSI (PIC, IOAPIC, MSI). The PIC's output is vCPU 0's ExtINT (the BSP's LINT0 ExtINT at reset, as KVM's); KVM_INTERRUPT refused in this mode. The irqfd hook no longer touches the VM from an interrupt handler, and the eventfd count is atomic (a signal on another CPU was lost, or delivered twice). kvmtest: a real-mode guest programs PIC and PIT and takes five 100 Hz ticks, all in the kernel. QEMU 11 with the default kernel-irqchip=on and with split, 1 and 2 vCPUs, inside Alpine on Rainyday on seven: the guest boots, sleeps 2 s right, powers off. A triple fault is now logged (rip, IDT info). The interrupt window is asked for when an APIC or PIC interrupt waits behind a re-injected event (it waited for the next exit). GET/SET_IRQCHIP and the routing table use a buffer per call: a static one, across a copy that sleeps, could hand one VM another's chip state (0163). Split and on, 1 and 2 vCPUs, twice each: 8 of 8. Not yet: x2APIC, AMD-V (step 4).
- 2026-12-23: x2APIC: IA32_APIC_BASE's EXTD bit taken with the APIC in the kernel (split or full), with the SDM's moves (x2APIC to xAPIC and disabled to x2APIC only through the other state, never EXTD without EN; the VMM may set any). In x2APIC mode the registers are MSRs 0x800-0x8FF (ID the vCPU's, LDR the cluster form, ICR one MSR with a 32-bit destination, SELF IPI, #GP for the reserved and the read-only ones written) and the MMIO window is gone. A level vector's EOI by MSR goes to the IOAPIC (full) or exits KVM_EXIT_IOAPIC_EOI (split), as the MMIO one does. x2APIC no longer cut from KVM_GET_SUPPORTED_CPUID. kvmtest: a real-mode guest enters x2APIC, reads ID and LDR, takes a SELF IPI and EOIs it by MSR: ok on gcc and pxx kernels. Not yet: a QEMU guest with x2APIC (Linux uses it when CPUID says so), AMD-V.
- 2026-12-23: x2APIC in a real guest: QEMU 11 (-cpu host, -smp 2) inside Alpine on Rainyday on seven boots Alpine's Linux 6.18 virt kernel with kernel-irqchip on and split: 'x2apic enabled', 'Switched APIC routing to: physical x2apic', both CPUs up, to its root-mount panic (no disk given) on CPU 1; with -x2apic the same. A Rainyday guest boots as before.
- 2026-12-23: found by 0191's nested check, not fixed: the gcc-built Rainyday (bb7c1ac4) as a guest of Rainyday's own KVM (QEMU 11, -kernel, -cpu host or qemu64) stops before its first line: 'KVM internal error. Suberror: 1' at 0xB8000, the instruction rep stosw in real mode (f3 ab: the boot code clearing the text screen), which kvm_emul.c does not do. Under TCG the same guest boots.
