/* Rainyday mips: the device tree of MIPS's Malta board (and QEMU's), as its
   firmware gives none: written out as the blob of the Devicetree
   Specification, chapter 5 (big-endian, as the CPU here). setup.c puts
   in how much RAM there is. */

        .macro  WORDS w:vararg
        .irp    x, \w
        .4byte  \x
        .endr
        .endm
        .macro  NODE name
        WORDS   1
        .asciz  "\name"
        .balign 4
        .endm
        .macro  ENDNODE
        WORDS   2
        .endm
        .macro  CELLS name, w:vararg
        WORDS   3, (8f - 7f), (n_\name - strings)
7:      WORDS   \w
8:
        .endm
        .macro  TEXT name, s
        WORDS   3, (8f - 7f), (n_\name - strings)
7:      .asciz  "\s"
8:      .balign 4
        .endm
        .macro  EMPTY name
        WORDS   3, 0, (n_\name - strings)
        .endm

        .section .data
        .balign 8
        .globl  malta_dtb, malta_ram
malta_dtb:
        WORDS   0xD00DFEED, (dtb_end - malta_dtb), (structs - malta_dtb), (strings - malta_dtb), (rsv - malta_dtb)
        WORDS   17, 16, 0, (dtb_end - strings), (strings - structs)
rsv:    WORDS   0, 0, 0, 0
structs:
        NODE    ""
        CELLS   address_cells, 1
        CELLS   size_cells, 1
        TEXT    compatible, "mti,malta"
        TEXT    model, "MIPS Malta"
        NODE    "chosen"
        ENDNODE
        NODE    "memory@0"
        TEXT    device_type, "memory"
        WORDS   3, 8, (n_reg - strings)
        WORDS   0
malta_ram:
        WORDS   0x04000000
        ENDNODE
        NODE    "cpu-interrupts"
        TEXT    compatible, "mti,cpu-interrupt-controller"
        EMPTY   interrupt_controller
        CELLS   interrupt_cells, 1
        CELLS   phandle, 1
        ENDNODE
        NODE    "interrupt-controller@18000020"
        TEXT    compatible, "intel,i8259"
        CELLS   reg, 0x18000020, 2
        EMPTY   interrupt_controller
        CELLS   interrupt_cells, 1
        CELLS   phandle, 2
        ENDNODE
        NODE    "serial@180003f8"
        TEXT    compatible, "ns16550a"
        CELLS   reg, 0x180003F8, 8
        CELLS   interrupt_parent, 2
        CELLS   interrupts, 4
        ENDNODE
        NODE    "serial@180002f8"
        TEXT    compatible, "ns16550a"
        CELLS   reg, 0x180002F8, 8
        CELLS   interrupt_parent, 2
        CELLS   interrupts, 3
        ENDNODE
        NODE    "pci@1be00000"
        TEXT    compatible, "galileo,gt64120"
        TEXT    device_type, "pci"
        CELLS   reg, 0x1BE00000, 0x1000
        CELLS   address_cells, 3
        CELLS   size_cells, 2
        CELLS   interrupt_cells, 1
        /* the I/O ports; 128 MiB for devices' memory */
        CELLS   ranges, 0x01000000, 0, 0, 0x18000000, 0, 0x10000, 0x02000000, 0, 0x10000000, 0x10000000, 0, 0x08000000
        /* the board's wiring: the slot of the PIIX4's own functions (10), the
           network chip's (11) and the sound's (12), the four real ones (18 on),
           QEMU's others (by their pin alone); lines A, B at 10, C, D at 11 (malta.c routes them) */
        CELLS   interrupt_map_mask, 0xF800, 0, 0, 7
        WORDS   3, (8f - 7f), (n_interrupt_map - strings)
7:
        .set    .Ldev, 0
        .rept   32
        .set    .Lpin, 0
        .rept   4
        .if     .Ldev == 10
        .set    .Lline, 3
        .elseif .Ldev == 11
        .set    .Lline, 1
        .elseif .Ldev == 12
        .set    .Lline, 2
        .elseif .Ldev >= 18 && .Ldev <= 21
        .set    .Lline, (.Ldev - 18 + .Lpin) & 3
        .else
        .set    .Lline, .Lpin
        .endif
        WORDS   (.Ldev << 11), 0, 0, (.Lpin + 1), 2, (10 + (.Lline >> 1))
        .set    .Lpin, .Lpin + 1
        .endr
        .set    .Ldev, .Ldev + 1
        .endr
8:
        ENDNODE
        ENDNODE
        WORDS   9
strings:
n_address_cells:        .asciz "#address-cells"
n_size_cells:           .asciz "#size-cells"
n_interrupt_cells:      .asciz "#interrupt-cells"
n_compatible:           .asciz "compatible"
n_model:                .asciz "model"
n_device_type:          .asciz "device_type"
n_reg:                  .asciz "reg"
n_ranges:               .asciz "ranges"
n_phandle:              .asciz "phandle"
n_interrupt_controller: .asciz "interrupt-controller"
n_interrupt_parent:     .asciz "interrupt-parent"
n_interrupts:           .asciz "interrupts"
n_interrupt_map:        .asciz "interrupt-map"
n_interrupt_map_mask:   .asciz "interrupt-map-mask"
        .balign 4
dtb_end:
