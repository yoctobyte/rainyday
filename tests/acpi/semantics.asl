/* Gibux AML interpreter tests: each method returns 0 when it passes, else
   the number of the first check that failed. \MAIN runs them all and
   returns the first failure as (test << 8 | check). Checked against ACPICA's
   acpiexec too, so the expectations are what firmware sees elsewhere. */
DefinitionBlock ("", "DSDT", 2, "GIBUX", "AMLTEST", 1)
{
    Name (INT1, 0x1234)
    Name (STR1, "Hello")
    Name (BUF1, Buffer (4) { 1, 2, 3, 4 })
    Name (PKG1, Package () { 1, "two", Buffer () { 3 }, Package () { 4, 5 } })

    /* integers and arithmetic */
    Method (TAR0, 0)
    {
        If (Add (2, 3) != 5) { Return (1) }
        If (Subtract (2, 3) != 0xFFFFFFFFFFFFFFFF) { Return (2) }
        If (Multiply (6, 7) != 42) { Return (3) }
        Divide (17, 5, Local1, Local0)
        If (Local0 != 3) { Return (4) }
        If (Local1 != 2) { Return (5) }
        If (Mod (17, 5) != 2) { Return (6) }
        If (ShiftLeft (1, 63) != 0x8000000000000000) { Return (7) }
        If (ShiftRight (0x80, 7) != 1) { Return (8) }
        If (And (0xF0, 0x3C) != 0x30) { Return (9) }
        If (Or (0xF0, 0x0F) != 0xFF) { Return (10) }
        If (XOr (0xFF, 0x0F) != 0xF0) { Return (11) }
        If (Not (0) != Ones) { Return (12) }
        If (NAnd (0xFF, 0x0F) != 0xFFFFFFFFFFFFFFF0) { Return (13) }
        If (NOr (0, 0) != Ones) { Return (14) }
        If (FindSetLeftBit (0x100) != 9) { Return (15) }
        If (FindSetRightBit (0x100) != 9) { Return (16) }
        If (FindSetLeftBit (0) != 0) { Return (17) }
        Local0 = 5
        Local0++
        Local0 += 4
        If (Local0 != 10) { Return (18) }
        Local0--
        If (Local0 != 9) { Return (19) }
        If (FromBCD (0x1234) != 1234) { Return (20) }
        If (ToBCD (1234) != 0x1234) { Return (21) }
        Store (0x10, INT1)
        If (INT1 != 0x10) { Return (22) }
        INT1 = "1F"                     /* implicit: hex */
        If (INT1 != 0x1F) { Return (23) }
        Return (0)
    }

    /* logic and comparisons */
    Method (TLG0, 0)
    {
        If (LEqual (1, 1) != Ones) { Return (1) }
        If (LNot (0) != Ones) { Return (2) }
        If (LAnd (1, 0)) { Return (3) }
        If (!LOr (1, 0)) { Return (4) }
        If (!("abc" == "abc")) { Return (5) }
        If ("abc" == "abd") { Return (6) }
        If (!("abc" < "abd")) { Return (7) }
        If (!("ab" < "abc")) { Return (8) }
        If (!(Buffer () { 1, 2 } == Buffer () { 1, 2 })) { Return (9) }
        If (!(2 >= 2)) { Return (10) }
        If (!(1 <= 2)) { Return (11) }
        If (!(3 != 2)) { Return (12) }
        Return (0)
    }

    /* strings, buffers and conversions */
    Method (TSB0, 0)
    {
        If (SizeOf (STR1) != 5) { Return (1) }
        If (SizeOf (BUF1) != 4) { Return (2) }
        Local0 = Concatenate ("ab", "cd")
        If (Local0 != "abcd") { Return (3) }
        Local0 = Concatenate (BUF1, Buffer () { 5 })
        If (SizeOf (Local0) != 5) { Return (4) }
        If (DerefOf (Local0 [4]) != 5) { Return (5) }
        Local0 = Mid ("abcdef", 2, 3)
        If (Local0 != "cde") { Return (6) }
        If (ToInteger ("0x1F") != 0x1F) { Return (7) }
        If (ToInteger ("31") != 31) { Return (8) }
        Local0 = ToBuffer (0x0102)
        If (SizeOf (Local0) != 8) { Return (9) }
        If (DerefOf (Local0 [1]) != 1) { Return (10) }
        If (ToDecimalString (123) != "123") { Return (11) }
        Local0 = ToString (Buffer () { 0x41, 0x42, 0, 0x43 }, Ones)
        If (Local0 != "AB") { Return (12) }
        Local1 = Buffer (8) {}
        CreateDWordField (Local1, 2, DW)
        DW = 0x11223344
        If (DerefOf (Local1 [2]) != 0x44) { Return (13) }
        If (DerefOf (Local1 [5]) != 0x11) { Return (14) }
        CreateBitField (Local1, 0, B0)
        B0 = 1
        If (DerefOf (Local1 [0]) != 1) { Return (15) }
        CreateField (Local1, 4, 8, F8)
        F8 = 0xFF
        If (DerefOf (Local1 [0]) != 0xF1) { Return (16) }
        If (DerefOf (Local1 [1]) != 0x0F) { Return (17) }
        BUF1 [1] = 9
        If (DerefOf (BUF1 [1]) != 9) { Return (18) }
        Local0 = ToHexString (0x1A)
        If (SizeOf (Local0) < 2) { Return (19) }
        If (Mid ("abc", 5, 2) != "") { Return (20) }
        BUF1 = Buffer () { 7 }          /* the length stays */
        If (SizeOf (BUF1) != 4) { Return (21) }
        If (DerefOf (BUF1 [0]) != 7) { Return (22) }
        If (DerefOf (BUF1 [1]) != 0) { Return (23) }
        Return (0)
    }

    /* packages, references */
    Method (TPK0, 0)
    {
        If (SizeOf (PKG1) != 4) { Return (1) }
        If (DerefOf (PKG1 [0]) != 1) { Return (2) }
        If (DerefOf (PKG1 [1]) != "two") { Return (3) }
        If (DerefOf (DerefOf (PKG1 [3]) [1]) != 5) { Return (4) }
        PKG1 [0] = 10
        If (DerefOf (PKG1 [0]) != 10) { Return (5) }
        Local0 = Package (3) { 1 }
        If (SizeOf (Local0) != 3) { Return (6) }
        If (ObjectType (PKG1) != 4) { Return (7) }
        If (ObjectType (STR1) != 2) { Return (8) }
        If (ObjectType (\_SB) != 6) { Return (9) }
        Local1 = RefOf (INT1)
        INT1 = 0x55
        If (DerefOf (Local1) != 0x55) { Return (10) }
        If (CondRefOf (\NOPE)) { Return (11) }
        If (!CondRefOf (\INT1, Local2)) { Return (12) }
        If (DerefOf (Local2) != 0x55) { Return (13) }
        If (Match (Package () { 1, 5, 9 }, MEQ, 5, MTR, 0, 0) != 1) { Return (14) }
        If (Match (Package () { 1, 5, 9 }, MGT, 5, MTR, 0, 0) != 2) { Return (15) }
        If (Match (Package () { 1, 5, 9 }, MEQ, 7, MTR, 0, 0) != Ones) { Return (16) }
        Local3 = 3
        Local4 = Package (Local3) { 1, 2, 3 }
        If (SizeOf (Local4) != 3) { Return (17) }
        Return (0)
    }

    /* control flow, methods, arguments */
    Method (ADD2, 2) { Return (Arg0 + Arg1) }
    Method (SETA, 1) { Arg0 = 0x77 }
    Method (FIB, 1)
    {
        If (Arg0 < 2) { Return (Arg0) }
        Return (FIB (Arg0 - 1) + FIB (Arg0 - 2))
    }
    Method (TCF0, 0)
    {
        Local0 = 0
        Local1 = 0
        While (Local0 < 10) {
            Local0++
            If (Local0 == 3) { Continue }
            If (Local0 == 8) { Break }
            Local1 += Local0
        }
        If (Local1 != 25) { Return (1) }            /* 1+2+4+5+6+7 */
        If (ADD2 (40, 2) != 42) { Return (2) }
        If (FIB (10) != 55) { Return (3) }
        Local2 = 0
        SETA (RefOf (Local2))
        If (Local2 != 0x77) { Return (4) }
        If (1) { Local3 = 1 } Else { Local3 = 2 }
        If (0) { Local4 = 1 } ElseIf (1) { Local4 = 2 } Else { Local4 = 3 }
        If (Local3 != 1 || Local4 != 2) { Return (5) }
        Switch (ToInteger (2)) {
            Case (1) { Local5 = 10 }
            Case (Package () { 2, 3 }) { Local5 = 20 }
            Default { Local5 = 30 }
        }
        If (Local5 != 20) { Return (6) }
        Switch ("b") {
            Case ("a") { Local5 = 1 }
            Case ("b") { Local5 = 2 }
        }
        If (Local5 != 2) { Return (7) }
        Return (0)
    }

    /* names made by a method are gone when it returns */
    Method (MKNM, 0)
    {
        Name (TMP1, 5)
        Return (TMP1)
    }
    Method (TNS0, 0)
    {
        If (MKNM () != 5) { Return (1) }
        If (MKNM () != 5) { Return (2) }                /* (made again: no clash) */
        If (CondRefOf (\MKNM.TMP1)) { Return (3) }   /* (iasl: -f) */
        Return (0)
    }

    /* fields over a region in memory (the harness reads memory as zeros) */
    OperationRegion (OPR1, SystemMemory, 0x1000, 0x10)
    Field (OPR1, DWordAcc, NoLock, Preserve) {
        FLD1, 8,
        , 4,
        FLD2, 4,
        Offset (4),
        FLD3, 32,
    }
    Method (TFD0, 0)
    {
        If (FLD1 != 0) { Return (1) }
        If (ObjectType (FLD1) != 5) { Return (2) }
        Local0 = Buffer (FLD3) {}
        If (SizeOf (Local0) != 0) { Return (3) }
        Return (0)
    }

    Name (RESU, 0)
    Method (MAIN, 0)
    {
        Local0 = TAR0 ()
        If (Local0) { Return (0x100 | Local0) }
        Local0 = TLG0 ()
        If (Local0) { Return (0x200 | Local0) }
        Local0 = TSB0 ()
        If (Local0) { Return (0x300 | Local0) }
        Local0 = TPK0 ()
        If (Local0) { Return (0x400 | Local0) }
        Local0 = TCF0 ()
        If (Local0) { Return (0x500 | Local0) }
        Local0 = TNS0 ()
        If (Local0) { Return (0x600 | Local0) }
        Local0 = TFD0 ()
        If (Local0) { Return (0x700 | Local0) }
        Return (0)
    }
}
