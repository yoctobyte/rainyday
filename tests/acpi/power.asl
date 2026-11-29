/* Rainyday ACPI test: a laptop's power devices, loaded into QEMU as an
   extra SSDT (-acpitable, tools/acpitest.sh POWER=1): a battery (BAT0,
   _BIF in mWh: 50000 design, 48000 full, Li-ion, 11100 mV; _BST:
   discharging at 12000 mW, 36000 left, 11400 mV), the AC adapter (AC,
   off line) and a lid, shut (_LID 0). Linux's sysfs shows them as
   power_supply BAT0 (capacity 75, energy_now 36000000) and AC (online
   0), and the "Lid Switch" with SW_LID on. */
DefinitionBlock ("", "SSDT", 2, "RAINDY", "POWERTST", 1)
{
    Scope (\_SB)
    {
        Device (BAT0)
        {
            Name (_HID, EisaId ("PNP0C0A"))
            Name (_UID, 1)
            Method (_STA, 0) { Return (0x1F) }
            Method (_BIF, 0)
            {
                Return (Package (13) { 0, 50000, 48000, 1, 11100, 2400, 1200, 10, 10,
                                       "RD-TEST", "0042", "LION", "Rainyday" })
            }
            Method (_BST, 0) { Return (Package (4) { 1, 12000, 36000, 11400 }) }
        }
        Device (AC)
        {
            Name (_HID, "ACPI0003")
            Method (_PSR, 0) { Return (0) }
            Method (_STA, 0) { Return (0x0F) }
        }
        Device (LID0)
        {
            Name (_HID, EisaId ("PNP0C0D"))
            Method (_LID, 0) { Return (0) }
            Method (_STA, 0) { Return (0x0F) }
        }
    }
}
