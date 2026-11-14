# 0001 Arch boundary: portable code includes only `asm/`

State: open

Twenty portable files include `arch/x86_64/*.h` directly (trap, layout,
tsc, irq, x86, pci, fpu, smp, io, screen, apic). Each arch gets
`arch/<arch>/include/asm/`, found with `-I`; the portable code includes
`asm/<name>.h` and only interfaces meant to be shared (trap frame, memory
layout, clock, interrupt registration, CPU helpers). What is really PC
hardware (PCI, the screen, the APIC) moves behind generic interfaces or
into units of its own.

Done when: no file outside `arch/` names `arch/x86_64`; both kernels
(gcc, pxx) pass the regression.
