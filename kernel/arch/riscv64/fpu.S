/* Rainyday riscv64: the F and D registers to and from a struct fpstate, the
   vector ones to and from a struct vstate (asm/fpu.h). */
        .option arch, rv64gc
        .text
        .globl fpu_save, fpu_restore
fpu_save:
        .irp    n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        fsd     f\n, (8 * \n)(a0)
        .endr
        frcsr   t0
        sw      t0, 256(a0)
        ret
fpu_restore:
        .irp    n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        fld     f\n, (8 * \n)(a0)
        .endr
        lw      t0, 256(a0)
        fscsr   t0
        ret

        .option arch, rv64gcv
        .globl vector_save, vector_restore, vector_length
vector_save:
        csrr    t0, vstart
        csrr    t1, vl
        csrr    t2, vtype
        csrr    t3, vcsr
        csrr    t4, vlenb
        sd      t0, 0(a0)
        sd      t1, 8(a0)
        sd      t2, 16(a0)
        sd      t3, 24(a0)
        sd      t4, 32(a0)
        csrw    vstart, zero
        addi    a0, a0, 40
        slli    t4, t4, 3               /* eight registers */
        vs8r.v  v0, (a0)
        add     a0, a0, t4
        vs8r.v  v8, (a0)
        add     a0, a0, t4
        vs8r.v  v16, (a0)
        add     a0, a0, t4
        vs8r.v  v24, (a0)
        ret
vector_restore:
        csrw    vstart, zero
        csrr    t4, vlenb
        slli    t4, t4, 3
        addi    a1, a0, 40
        vl8re8.v v0, (a1)
        add     a1, a1, t4
        vl8re8.v v8, (a1)
        add     a1, a1, t4
        vl8re8.v v16, (a1)
        add     a1, a1, t4
        vl8re8.v v24, (a1)
        ld      t1, 8(a0)
        ld      t2, 16(a0)
        vsetvl  zero, t1, t2            /* (a vtype no CPU has: vill, vl 0) */
        ld      t3, 24(a0)
        csrw    vcsr, t3
        ld      t0, 0(a0)
        csrw    vstart, t0
        ret
vector_length:
        csrr    a0, vlenb
        ret
