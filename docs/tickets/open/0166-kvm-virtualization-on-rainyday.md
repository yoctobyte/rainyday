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
