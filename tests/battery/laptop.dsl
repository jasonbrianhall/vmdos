// A made-up laptop's DSDT, the way real ones do it: the batteries' figures in
// the embedded controller, whose _REG says when it can be read; _INI asks the
// OS's name; a second battery in mAh with the old _BIF; one bay this model
// doesn't have; the AC adapter.
DefinitionBlock ("", "DSDT", 2, "VMDOS", "LAPTOP", 1)
{
    Name (OSYS, 0)
    Scope (\_SB)
    {
        Method (_INI) { If (_OSI ("Windows 2015")) { OSYS = 2015 } }
        Device (PCI0)
        {
            Name (_HID, EisaId ("PNP0A08"))
            Name (_CID, EisaId ("PNP0A03"))
            Name (_ADR, 0)
            OperationRegion (XCFG, PCI_Config, 0, 0x100)
            Field (XCFG, DWordAcc, NoLock, Preserve) { VDID, 32 }
            Device (LPCB)
            {
                Name (_ADR, 0x001F0000)
                Device (EC0)
                {
                    Name (_HID, EisaId ("PNP0C09"))
                    Name (_GPE, 0x17)
                    Name (_GLK, GLKV)
                    Name (_CRS, ResourceTemplate ()
                    {
                        IO (Decode16, 0x62, 0x62, 0, 1)
                        IO (Decode16, 0x66, 0x66, 0, 1)
                    })
                    Name (ECOK, 0)
                    Mutex (ECMX, 0)
                    Method (_REG, 2) { If (Arg0 == 3) { ECOK = Arg1 } }
                    OperationRegion (ERAM, EmbeddedControl, 0, 0xFF)
                    Field (ERAM, ByteAcc, Lock, Preserve)
                    {
                        Offset (0x30),
                        ACIN, 1, B0IN, 1, B1IN, 1, , 5,
                        B0ST, 8, B0RT, 16, B0RM, 16, B0FC, 16, B0DC, 16, B0VT, 16, B0CY, 16,
                        Offset (0x50),
                        B1ST, 8, B1RT, 16, B1RM, 16, B1FC, 16, B1DC, 16, B1VT, 16
                    }
                    Device (BAT0)
                    {
                        Name (_HID, EisaId ("PNP0C0A"))
                        Name (_UID, 0)
                        Name (PBIX, Package () { 0, 0, 0, 0, 1, 11400, 0, 0, 0, 100000, 0, 0, 0, 0, 1, 1, "DELL 1VX1H88", " 1234", "LION ", "SMP" })
                        Name (PBST, Package () { 0, 0, 0, 0 })
                        Method (_STA) { If (ECOK) { If (B0IN) { Return (0x1F) } } Return (0x0F) }
                        Method (_BIX)
                        {
                            Acquire (ECMX, 0xFFFF)
                            PBIX [2] = B0DC * 10
                            PBIX [3] = B0FC * 10
                            PBIX [8] = B0CY
                            Release (ECMX)
                            Return (PBIX)
                        }
                        Method (_BST)
                        {
                            PBST [0] = B0ST
                            PBST [1] = B0RT * 10
                            PBST [2] = B0RM * 10
                            PBST [3] = B0VT
                            Sleep (2)
                            Return (PBST)
                        }
                    }
                }
            }
        }
        Device (BAT1)       // outside the EC's scope; _BIF only, mAh
        {
            Name (_HID, EisaId ("PNP0C0A"))
            Name (_UID, 1)
            Method (_STA) { If (\_SB.PCI0.LPCB.EC0.B1IN && OSYS == 2015) { Return (0x1F) } Return (0x0F) }
            Name (DVOL, 7400)
            Name (PBIF, Package () { 1, 0, 0, 1, DVOL, 0, 0, 1, 1, "45N1767", "77", "LiP", "LGC" })
            Name (PBST, Package (4) {})
            Method (_BIF)
            {
                Store (\_SB.PCI0.LPCB.EC0.B1DC, Index (PBIF, 1))
                Store (\_SB.PCI0.LPCB.EC0.B1FC, Index (PBIF, 2))
                Return (PBIF)
            }
            Method (_BST)
            {
                PBST [0] = \_SB.PCI0.LPCB.EC0.B1ST
                PBST [1] = \_SB.PCI0.LPCB.EC0.B1RT
                PBST [2] = \_SB.PCI0.LPCB.EC0.B1RM
                PBST [3] = \_SB.PCI0.LPCB.EC0.B1VT
                Return (PBST)
            }
        }
        Device (BAT2) { Name (_HID, EisaId ("PNP0C0A")) Name (_UID, 2) Method (_STA) { Return (0) } }
        Device (ADP1) { Name (_HID, "ACPI0003") Method (_PSR) { Return (\_SB.PCI0.LPCB.EC0.ACIN) } }
    }
}
