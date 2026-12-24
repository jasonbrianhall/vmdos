/* BCM43XX.VMD: the Broadcom wireless cards this driver doesn't drive: which
   chip, its cores and radio, and what it would take. Only looks: the one
   thing written is the window onto the chip's registers. Register layouts
   from Linux ssb, bcma and b43. See bcm.h. */
#include "bcm.h"

enum { D_B43, D_SMAC, D_WL, D_APPLE, D_NEWER, D_UNKNOWN };
static const struct { u16 device; u8 drv; const char *name; } cards[] = {
    { 0x4301, D_B43, "BCM4301" }, { 0x4306, D_B43, "BCM4306" }, { 0x4307, D_B43, "BCM4307" }, { 0x4311, D_B43, "BCM4311" },
    { 0x4312, D_B43, "BCM4311" }, { 0x4315, D_B43, "BCM4312" }, { 0x4318, D_B43, "BCM4318" }, { 0x4319, D_B43, "BCM4318" },
    { 0x4320, D_B43, "BCM4306" }, { 0x4321, D_B43, "BCM4306" }, { 0x4322, D_B43, "BCM4322" }, { 0x4324, D_B43, "BCM4309" },
    { 0x4325, D_B43, "BCM4306" }, { 0x4328, D_B43, "BCM4321" }, { 0x4329, D_B43, "BCM4321" }, { 0x432B, D_B43, "BCM4322" },
    { 0x432C, D_B43, "BCM4322" }, { 43222, D_B43, "BCM43222" }, { 0x4350, D_B43, "BCM43222" }, { 0x4351, D_B43, "BCM43222" },
    { 0x4331, D_B43, "BCM4331" }, { 0x4358, D_B43, "BCM43227" }, { 0x4359, D_B43, "BCM43228" }, { 43227, D_B43, "BCM43217" },
    { 43228, D_B43, "BCM43228" }, { 0x43A9, D_B43, "BCM43217" }, { 0x43AA, D_B43, "BCM43131" },
    { 0x4727, D_SMAC, "BCM4313" }, { 0x4313, D_SMAC, "BCM4313" }, { 0x4353, D_SMAC, "BCM43224" }, { 0x0576, D_SMAC, "BCM43224" },
    { 43224, D_SMAC, "BCM43224" }, { 0x4357, D_SMAC, "BCM43225" },
    { 0x4360, D_WL, "BCM4360" }, { 0x43A0, D_WL, "BCM4360" }, { 0x43B1, D_WL, "BCM4352" }, { 0x4365, D_WL, "BCM43142" },
    { 0x43DC, D_APPLE, "BCM4355" }, { 0x4464, D_APPLE, "BCM4364" }, { 0x4488, D_APPLE, "BCM4377" }, { 0x4425, D_APPLE, "BCM4378" },
    { 0x4433, D_APPLE, "BCM4387" }, { 0x4434, D_APPLE, "BCM4388" },
    { 0x4415, D_NEWER, "BCM43596" }, { 0x449D, D_NEWER, "BCM43752" }, { 0x4417, D_NEWER, "CYW54591" },
};
static const char *const needs[] = {
    "Linux drives it with b43: vmdos has no driver for that kind yet.",
    "Linux drives it with brcmsmac: vmdos has no driver for that kind yet.",
    "No open driver works with it (Linux needs Broadcom's closed \"wl\"):\r\n  a USB or wired network adapter is the way.",
    "An Apple card (its firmware is only in macOS): not supported.",
    "Linux drives it with brcmfmac, but it's newer than this driver knows.",
    "Not a card this driver knows.",
};
static const char *phy_name(unsigned t)
{
    static const char *const n[] = { "A", "B", "G", "?", "N", "LP", "SSLPN", "HT", "LCN", "N", "LCN40", "AC" };
    return t < ARRAY_LEN(n) ? n[t] : "?";
}

/* the 802.11 core's number, revision and radio (PHY) */
static int radio(struct bcm *b, u32 id, char *o, unsigned room)
{
    u32 base = 0, v;
    int rev = -1, n, on = 0;
    if (id >> 28 == 0) {                                /* the older backplane (ssb) */
        unsigned cores = id >> 24 & 0xF;
        if (!cores || cores > 16) cores = 6;            /* (chips too old to say) */
        for (unsigned i = 0; i < cores && !base; i++) {
            u32 at = 0x18000000 + 0x1000 * i;
            v = bcm_bp_read(b, at + 0xFFC);             /* SSB_IDHIGH */
            if (v == 0xFFFFFFFF || (v & 0x8FF0) >> 4 != CORE_80211) continue;
            base = at;
            rev = (int)((v & 0xF) | (v & 0x7000) >> 8);
            v = bcm_bp_read(b, at + 0xF98);             /* SSB_TMSLOW: clock on, not in reset or reject */
            on = (v & 0x10007) == 0x10000;
        }
    } else if (id >> 28 == 1) {
        /* (bcma: the table of cores, as in bcm_chip.c but only for this one) */
        u32 at = bcm_bp_read(b, 0x180000FC);
        for (int i = 0; i < 1024 && !base; i++) {
            v = bcm_bp_read(b, at + 4 * i);
            if ((v & 0xF) == 0xF || v == 0xFFFFFFFF) break;
            if ((v & 0xF) != 1 || (v >> 8 & 0xFFF) != CORE_80211) continue;
            v = bcm_bp_read(b, at + 4 * ++i);
            rev = (int)(v >> 24);
            for (int k = 0; k < 8; k++) {               /* its first 4 KB region, then its wrapper */
                v = bcm_bp_read(b, at + 4 * (i + 1 + k));
                if ((v & 0xF) == 1 || (v & 0xF) == 0xF) break;
                if ((v & 7) != 5 || (v & 8) || (v >> 4 & 3)) continue;
                if ((v >> 6 & 3) == 0 && !base) base = v & ~0xFFFu;
                if ((v >> 6 & 3) == 3) {
                    u32 w = v & ~0xFFFu;
                    on = (bcm_bp_read(b, w + 0x408) & 3) == 1 && !(bcm_bp_read(b, w + 0x800) & 1);
                    break;
                }
            }
        }
    }
    if (rev < 0) return snprintf(o, room, "  802.11 core not found\r\n");
    n = snprintf(o, room, "  802.11 core rev %d", rev);
    if (n >= (int)room) return (int)room - 1;
    /* its registers only answer when it's running (the PC's firmware may have left it off) */
    if (on && base) {
        u16 p = bcm_bp_read16(b, base + 0x3E0);         /* B43_MMIO_PHY_VER */
        n += snprintf(o + n, room - n, ", %s-PHY rev %u", phy_name(p >> 8 & 0xF), p & 0xFF);
    } else n += snprintf(o + n, room - n, " (off)");
    if (n < (int)room) n += snprintf(o + n, room - n, "\r\n");
    return n < (int)room ? n : (int)room - 1;
}

static int one(const struct vmd_pci *p, u32 id, char *o, unsigned room)
{
    static struct bcm t;
    u32 sub = K->pci_read(p, 0x2C), v = 0xFFFFFFFF, cmd = K->pci_read(p, 4) & 0xFFFF, win = K->pci_read(p, 0x80);
    u16 dev = id >> 16;
    const char *name = "Broadcom WiFi";
    int drv = D_UNKNOWN, n;
    for (unsigned i = 0; i < ARRAY_LEN(cards); i++) if (cards[i].device == dev) { drv = cards[i].drv; name = cards[i].name; }
    n = snprintf(o, room, "%s [14e4:%04x] rev %02x, board %04x:%04x\r\n", name, dev, K->pci_read(p, 8) & 0xFF, sub & 0xFFFF, sub >> 16);
    if (n >= (int)room) return (int)room - 1;
    if (drv != D_APPLE && drv != D_NEWER) {
        memset(&t, 0, sizeof t);
        t.pci = *p;
        if (!bcm_map(&t)) v = bcm_bp_read(&t, 0x18000000);
        if (v == 0xFFFFFFFF) n += snprintf(o + n, room - n, "  the chip doesn't answer\r\n");
        else {
            u16 c = v & 0xFFFF;
            n += snprintf(o + n, room - n, c > 0xA000 || c < 0x4000 ? "  chip %d rev %u, %s\r\n" : "  chip %x rev %u, %s\r\n",
                          c, v >> 16 & 0xF, v >> 28 == 0 ? "ssb" : v >> 28 == 1 ? "bcma" : "?");
            if (n < (int)room) n += radio(&t, v, o + n, room - n);
        }
        K->pci_write(p, 0x80, win);
        K->pci_write(p, 4, cmd);
    }
    if (n < (int)room) n += snprintf(o + n, room - n, "  %s\r\n", needs[drv]);
    return n < (int)room ? n : (int)room - 1;
}

int bcm_identify(char *out, unsigned room)
{
    int found = 0;
    unsigned n = 0;
    out[0] = 0;
    for (int bus = 0; bus < 256; bus++)
        for (int dev = 0; dev < 32; dev++)
            for (int fn = 0; fn < 8; fn++) {
                struct vmd_pci p = { (u8)bus, (u8)dev, (u8)fn };
                u32 id = K->pci_read(&p, 0);
                if ((id & 0xFFFF) == 0xFFFF) { if (!fn) break; continue; }
                /* wireless: class 02, "other" */
                if ((id & 0xFFFF) == 0x14E4 && K->pci_read(&p, 8) >> 16 == 0x0280 && !bcm_is_fullmac(id >> 16)) {
                    found++;
                    if (n + 80 < room) n += one(&p, id, out + n, room - n);
                }
                if (!fn && !(K->pci_read(&p, 0x0C) & 0x800000)) break;      /* one function */
            }
    return found;
}
