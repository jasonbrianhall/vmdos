// A battery for a QEMU guest (which has none, nor an embedded controller):
//   iasl -p /tmp/bat qemu.dsl; qemu-system-i386 ... -acpitable file=/tmp/bat.aml
DefinitionBlock ("", "SSDT", 2, "VMDOS", "QEMUBAT", 1)
{
    Scope (\_SB)
    {
        Device (BAT0)
        {
            Name (_HID, EisaId ("PNP0C0A"))
            Method (_STA) { Return (0x1F) }
            Method (_BIF) { Return (Package () { 0, 57000, 47500, 1, 11400, 0, 0, 1, 1, "Virtual", "1", "LION", "QEMU" }) }
            Method (_BST) { Sleep (20) Return (Package () { 1, 12300, 41325, 11912 }) }
        }
        Device (AC) { Name (_HID, "ACPI0003") Method (_PSR) { Return (0) } }
    }
}
