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

via runs VMs (webvm, through libvirt). The owner (12-21) wants Rainyday to
do it too. Linux's ABI (/dev/kvm) is the target, so QEMU, libvirt,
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
