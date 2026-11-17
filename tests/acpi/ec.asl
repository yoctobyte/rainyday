/* Nilix AML tests: the embedded controller (kernel/acpi/ec.c) against
   tools/amltest's emulated one (ports 0x62/0x66). \MAIN returns 0 when
   the EC's RAM reads back what was written; after amltest -Q 0x42 the
   query method has run (\QCHK is 0x42). */
DefinitionBlock ("", "DSDT", 2, "NILIX", "ECTEST", 1)
{
    Scope (\_SB)
    {
        Device (EC0)
        {
            Name (_HID, EisaId ("PNP0C09"))
            Name (_GPE, 0x17)
            Name (_CRS, ResourceTemplate () {
                IO (Decode16, 0x62, 0x62, 0, 1)
                IO (Decode16, 0x66, 0x66, 0, 1)
            })
            Name (ECOK, 0)
            Method (_REG, 2) { If (Arg0 == 3) { ECOK = Arg1 } }
            OperationRegion (ERAM, EmbeddedControl, 0, 0xFF)
            Field (ERAM, ByteAcc, Lock, Preserve) {
                Offset (0x10), BAT0, 8, TMP0, 16,
                Offset (0x20), FLG0, 1, FLG1, 1,
            }
            Name (QHIT, 0)
            Method (_Q42) { QHIT = 0x42 }
        }
    }
    Method (MAIN)
    {
        If (\_SB.EC0.ECOK != 1) { Return (1) }
        \_SB.EC0.BAT0 = 0x5A
        If (\_SB.EC0.BAT0 != 0x5A) { Return (2) }
        \_SB.EC0.TMP0 = 0x1234
        If (\_SB.EC0.TMP0 != 0x1234) { Return (3) }
        \_SB.EC0.FLG1 = 1
        If (\_SB.EC0.FLG0 != 0) { Return (4) }
        If (\_SB.EC0.FLG1 != 1) { Return (5) }
        If (\_SB.EC0.BAT0 != 0x5A) { Return (6) }
        Return (0)
    }
    Method (QCHK) { Return (\_SB.EC0.QHIT) }
}
