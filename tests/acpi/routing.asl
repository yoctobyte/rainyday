/* Nilix AML tests: PCI interrupt routing (kernel/acpi/acpi_ns.c). A root
   bridge whose _PRT names a link device the firmware left unset (its _CRS
   gives no interrupt until _SRS) and gives a GSI directly; _PIC chooses
   the table. amltest prints the routes: slot 1 INTA by the link (from
   _PRS: IRQ 5 after _SRS), slot 2 INTB GSI 18. \MAIN: _PIC(1) was seen. */
DefinitionBlock ("", "DSDT", 2, "NILIX", "PRTTEST", 1)
{
    Name (PICM, 0)
    Method (\_PIC, 1) { PICM = Arg0 }
    Scope (\_SB)
    {
        Device (LNKA)
        {
            Name (_HID, EisaId ("PNP0C0F"))
            Name (_UID, 1)
            Name (CUR, 0)
            Name (_PRS, ResourceTemplate () { IRQ (Level, ActiveLow, Shared) { 5, 10, 11 } })
            Method (_CRS, 0, Serialized)
            {
                Name (RT, ResourceTemplate () { IRQ (Level, ActiveLow, Shared, IRQX) { } })
                CreateWordField (RT, IRQX._INT, MSK)
                If (CUR) { MSK = 1 << CUR }
                Return (RT)
            }
            Method (_SRS, 1, Serialized)
            {
                CreateWordField (Arg0, 1, MSK)
                CUR = FindSetRightBit (MSK) - 1
            }
        }
        Device (PCI0)
        {
            Name (_HID, EisaId ("PNP0A08"))
            Name (_CID, EisaId ("PNP0A03"))
            Name (_BBN, 0)
            Name (_ADR, 0)
            Name (PR00, Package () {
                Package () { 0x0001FFFF, 0, LNKA, 0 },
            })
            Name (AR00, Package () {
                Package () { 0x0001FFFF, 0, LNKA, 0 },
                Package () { 0x0002FFFF, 1, 0, 18 },
            })
            Method (_PRT) { If (PICM) { Return (AR00) } Return (PR00) }
        }
    }
    Method (MAIN) { If (PICM != 1) { Return (1) } Return (0) }
}
