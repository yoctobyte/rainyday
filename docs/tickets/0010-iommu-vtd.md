# 0010 IOMMU: Intel VT-d, optional

State: open

Find the DMAR table (ACPI), set up remapping per device (domain per
driver process), fault reporting; one interface with a backend per arch
and a "none" backend. QEMU emulates it (`-device intel-iommu`). Interrupt
remapping can come later.

Done when: with QEMU's intel-iommu, a gated device can DMA only into its
owner's buffers (a test that points it elsewhere gets a fault logged, no
memory changed); without it, the gate falls back per the policy.
