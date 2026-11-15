/* Gibux AML tests: fields, against tools/amltest's emulated hardware (RAM
   at 0x10000, an index/data pair at ports 0x500/0x501, a bank register at
   0x510 over ports 0x520..), and Alias, Load, Notify, Serialized methods.
   \MAIN returns 0, or (test << 8 | check). (acpiexec, with plain memory
   behind every region, passes all but TIF0: its ports are not a real
   index/data pair.) */
DefinitionBlock ("", "DSDT", 2, "GIBUX", "FLDTEST", 1)
{
    OperationRegion (MEM0, SystemMemory, 0x10000, 0x100)
    Field (MEM0, ByteAcc, NoLock, Preserve) {
        B0, 8, B1, 8, B2, 8, B3, 8,
    }
    Field (MEM0, DWordAcc, NoLock, Preserve) {
        Offset (4), D0, 32,
        Offset (8), , 4, NIB, 4, , 3, BIT3, 1,       /* inside one dword */
    }
    Field (MEM0, AnyAcc, NoLock, WriteAsOnes) {
        Offset (0x10), WO, 4,
    }
    Field (MEM0, ByteAcc, NoLock, WriteAsZeros) {
        Offset (0x11), WZ, 4,
    }
    Field (MEM0, ByteAcc, NoLock, Preserve) {
        Offset (0x20), WIDE, 96,                    /* past 64 bits: a buffer */
        Offset (0x30), ODD, 12,                     /* across a byte boundary */
    }
    Field (MEM0, QWordAcc, NoLock, Preserve) {
        Offset (0x40), Q0, 64,
    }

    OperationRegion (IDXP, SystemIO, 0x500, 2)
    Field (IDXP, ByteAcc, NoLock, Preserve) { IDX, 8, DAT, 8 }
    IndexField (IDX, DAT, ByteAcc, NoLock, Preserve) {
        Offset (0x10), IF0, 8, IF1, 16,
        Offset (0x20), , 2, IFB, 3,
    }

    OperationRegion (BSEL, SystemIO, 0x510, 1)
    Field (BSEL, ByteAcc, NoLock, Preserve) { BNK, 8 }
    OperationRegion (BREG, SystemIO, 0x520, 16)
    BankField (BREG, BNK, 1, ByteAcc, NoLock, Preserve) { BF1, 8 }
    BankField (BREG, BNK, 2, ByteAcc, NoLock, Preserve) { BF2, 8 }

    Method (TMF0, 0)        /* memory fields */
    {
        B0 = 0x11
        B1 = 0x22
        If (B0 != 0x11) { Return (1) }
        If (D0 != 0) { Return (2) }
        D0 = 0xAABBCCDD
        If (D0 != 0xAABBCCDD) { Return (3) }
        NIB = 0xF
        BIT3 = 1
        OperationRegion (CHK, SystemMemory, 0x10008, 4)
        Field (CHK, ByteAcc, NoLock, Preserve) { C8, 8, C9, 8 }
        If (C8 != 0xF0) { Return (4) }
        If (C9 != 0x08) { Return (5) }
        NIB = 0x3                       /* Preserve: BIT3 stays */
        If (BIT3 != 1) { Return (6) }
        If (C8 != 0x30) { Return (7) }
        WO = 0
        OperationRegion (CHK2, SystemMemory, 0x10010, 2)
        Field (CHK2, ByteAcc, NoLock, Preserve) { C10, 8, C11, 8 }
        If (C10 != 0xF0) { Return (8) }  /* the other bits written as ones */
        C11 = 0xFF
        WZ = 0x5
        If (C11 != 0x05) { Return (9) }  /* ... and as zeros */
        Return (0)
    }
    Method (TMF1, 0)        /* wide and odd fields, QWord */
    {
        WIDE = Buffer () { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 }
        Local0 = WIDE
        If (ObjectType (Local0) != 3) { Return (1) }
        If (SizeOf (Local0) != 12) { Return (2) }
        If (DerefOf (Local0 [11]) != 12) { Return (3) }
        ODD = 0xABC
        If (ODD != 0xABC) { Return (4) }
        Q0 = 0x0123456789ABCDEF
        If (Q0 != 0x0123456789ABCDEF) { Return (5) }
        Return (0)
    }
    Method (TIF0, 0)        /* index and bank fields */
    {
        IF0 = 0x12
        IF1 = 0x3456
        If (IF0 != 0x12) { Return (1) }
        If (IF1 != 0x3456) { Return (2) }
        IFB = 5
        If (IFB != 5) { Return (3) }
        BF1 = 0x11
        BF2 = 0x22
        If (BF1 != 0x11) { Return (4) }
        If (BF2 != 0x22) { Return (5) }
        Return (0)
    }

    /* Alias, Notify, Serialized, Load from a buffer */
    Name (VAL1, 7)
    Alias (VAL1, VALA)
    Device (DEV1) { Name (_HID, "GBX0001") }
    External (\LDOK, IntObj)
    Method (SER1, 1, Serialized)
    {
        Local0 = Arg0 + 1
        If (Arg0 < 3) { Return (SER1 (Arg0 + 1)) }
        Return (Local0)
    }
    Method (SER2, 0, Serialized)
    {
        Name (TMP, 5)
        Return (TMP)
    }
    /* an SSDT in a buffer: DefinitionBlock ("", "SSDT", 2, "GIBUX", "LOADED", 1)
       { Name (\LDOK, 0x99) } */
    Name (SSDT, Buffer () {
        0x53, 0x53, 0x44, 0x54, 0x2C, 0x00, 0x00, 0x00, 0x02, 0x84, 0x47, 0x49,
        0x42, 0x55, 0x58, 0x00, 0x4C, 0x4F, 0x41, 0x44, 0x45, 0x44, 0x00, 0x00,
        0x01, 0x00, 0x00, 0x00, 0x49, 0x4E, 0x54, 0x4C, 0x30, 0x09, 0x26, 0x20,
        0x08, 0x5C, 0x4C, 0x44, 0x4F, 0x4B, 0x0A, 0x99
    })
    Method (TMI0, 0)
    {
        If (VALA != 7) { Return (1) }
        VALA = 8
        If (VAL1 != 8) { Return (2) }
        Notify (DEV1, 0x80)
        If (SER1 (0) != 4) { Return (3) }
        If (SER2 () + SER2 () != 10) { Return (6) }
        Load (SSDT, Local0)
        If (!CondRefOf (\LDOK)) { Return (4) }
        If (\LDOK != 0x99) { Return (5) }
        Return (0)
    }

    Method (MAIN, 0)
    {
        Local0 = TMF0 ()
        If (Local0) { Return (0x100 | Local0) }
        Local0 = TMF1 ()
        If (Local0) { Return (0x200 | Local0) }
        Local0 = TIF0 ()
        If (Local0) { Return (0x300 | Local0) }
        Local0 = TMI0 ()
        If (Local0) { Return (0x400 | Local0) }
        Return (0)
    }
}
