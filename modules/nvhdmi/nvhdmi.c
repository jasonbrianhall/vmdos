/* NVHDMI.VMD: HDMI on NVIDIA graphics cards: the picture and its sound.

   The card's firmware (UEFI GOP) lights the monitor and vmdos draws in its
   framebuffer, but nobody tells the card's HD Audio half that there is a
   monitor, nor puts the link in HDMI mode (with DVI signaling there is no
   room for sound). This module does what Linux's nouveau does after its own
   mode set, on the mode the firmware set, for every HDMI monitor lit:

     link       which SORs (output resources) are on with TMDS, the head
                each shows and its timings, from the display engine's armed
                state: the picture itself is not touched
     DDC        the connector's DDC port, from the VBIOS (DCB, in the
                card's PROM); without it, every port is tried
     EDID       is the monitor HDMI (not DVI), its sound formats: the ELD
     HDMI       the link in HDMI mode: General Control packet, audio clock
                regeneration, AVI InfoFrame (the firmware's, if it sent one)
     audio      the ELD and "monitor present" to the HD Audio codec; then
                vmdos's HD Audio code looks again (vmd_kapi.audio_rescan)
                and the monitor is one more output (Ctrl+Shift+F2, or
                audio=hdmi to go straight to it)

   It doesn't light a port the firmware left dark: that takes a whole mode
   set (the VBIOS's scripts, PLLs, the display channels). It says so when a
   monitor answers on one.

     GF119                  GeForce GT 520, 610       (class 907D)
     GK104 .. GP108         GeForce 600 .. 10 series  (917D .. 987D)
     GV100, TU10x, GA10x    GTX 16, RTX 20, RTX 30    (C37D, C57D, C67D)
     AD10x                  RTX 40: the same registers in nouveau

   VMMOD LOAD nvhdmi        load it: sound on every HDMI monitor lit
   VMMOD nvhdmi             what it found and did
   VMMOD nvhdmi on [port=N] [force] [auto]
                            again: with the EDID from DDC port N; force:
                            stereo sound without an EDID; auto forgets both
   VMMOD nvhdmi off         sound off, the link as the firmware left it
   VMMOD nvhdmi regs        the registers it uses, as they read now
   VMMOD nvhdmi planes      the heads' viewports and the core channel
   VMMOD nvhdmi report      both into the kernel log (DMESG > file)

   VMMOD nvhdmi modes       the monitor's own mode for each DOS mode, or the
                            nearest it has with the scaler's help
                            (GTX 16, RTX 20, RTX 30; with GPU scaling on)
   VMMOD nvhdmi modes off   the firmware's mode for all of them

   scale=gpu (Ctrl+Shift+F8's "GPU scaling") uses the card's scaler, on
   GTX 16, RTX 20 and RTX 30 cards.

   Registers and sequences: Linux v6 nouveau, nvkm/engine/disp (gf119.c,
   gk104.c, gm200.c, gv100.c, tu102.c, ga102.c), nvkm/subdev/i2c and bios,
   dispnv50/disp.c; NVIDIA's open-gpu-doc class headers. Every step goes to
   the kernel log (DMESG). */
#include "../vmdlib.h"
#include "../modes.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

/* ------------------------------------------------------------ registers */
#define PMC_BOOT_0              0x000000
#define PCI_ROM_SHADOW          0x088050            /* config space mirror: 050h bit 0 */
#define PCI_HDA                 0x088488            /* 488h bit 25: the audio function shows */
#define  PCI_HDA_ENABLE         (1u << 25)
#define PROM                    0x300000            /* 1 MiB */
#define HDA_ELD(sor, head)      (0x10EC00u + 0x30u * (sor) + 4u * (head))
#define HDA_CTL(sor, head)      (0x10EC10u + 0x30u * (sor) + 4u * (head))
#define  HDA_CTL_TRIGGER        (1u << 31)
#define  HDA_CTL_ELDV           (1u << 1)
#define  HDA_CTL_PRESENT        (1u << 0)
#define HDA_SORS                0x08A15C            /* SORs that can carry sound, a bit each */
#define DDC(port)               (0x00D014u + 0x20u * (port))
#define  DDC_SCL                (1u << 0)
#define  DDC_SDA                (1u << 1)
#define  DDC_SW                 (1u << 2)
#define  DDC_SCL_IN             (1u << 4)
#define  DDC_SDA_IN             (1u << 5)
#define DDC_PORTS               10
#define SOR_ROUTE(m)            (0x612308u + 0x80u * (m))   /* GM200 on: which SOR feeds a pad link */
#define  HDMI_ENABLE            (1u << 30)
#define  HDMI_CTRL_MASK         0x401F007Fu
#define  HDMI_REKEY             56                  /* NVIDIA's own driver's constant */

/* A generation of the display engine: where the same things are. */
struct family {
    const char *name;
    u16 first, last;                                /* chip ids (PMC_BOOT_0 bits 28:20) */
    u32 units;                                      /* heads and SORs there: bits 0.., 8.. */
    u32 sor;                                        /* armed SOR_SET_CONTROL, 20h apart */
    u32 head, head_stride;                          /* armed head state */
    u8 h_total, h_blanke, h_blanks, h_hz;           /* offsets in it */
    u32 avi, gcp, gcp_data, acr, sf_stride;         /* packets, per head; acr 0: none */
    u32 ctrl;                                       /* HDMI_CTRL, per head, 800h apart */
    u32 hda_entry;                                  /* the codec's device entry, per head, 800h apart */
    u32 pad;                                        /* pads shared by DDC and DP AUX, 50h apart */
};
static const struct family families[] = {
    { "GF119", 0x0D9, 0x0D9, 0x612004, 0x640200, 0x640400, 0x300, 0x14, 0x1C, 0x20, 0x50,
      0x616714, 0x6167A4, 0x6167AC, 0, 0x800, 0x616798, 0x616548, 0xE500 },
    { "Kepler/Maxwell", 0x0E0, 0x11F, 0x612004, 0x640200, 0x640400, 0x300, 0x14, 0x1C, 0x20, 0x50,
      0x690000, 0x6900C0, 0x6900CC, 0x690080, 0x400, 0x616798, 0x616548, 0xE500 },
    { "Maxwell 2/Pascal", 0x120, 0x13F, 0x612004, 0x640200, 0x640400, 0x300, 0x14, 0x1C, 0x20, 0x50,
      0x690000, 0x6900C0, 0x6900CC, 0x690080, 0x400, 0x616798, 0x616548, 0xD970 },
    { "Volta/Turing", 0x140, 0x16F, 0x610060, 0x688300, 0x68A000, 0x400, 0x64, 0x6C, 0x70, 0x0C,
      0x6F0000, 0x6F00C0, 0x6F00CC, 0x6F0080, 0x400, 0x6165C0, 0x616528, 0xD970 },
    { "Ampere", 0x170, 0x17F, 0x610060, 0x688300, 0x68A000, 0x400, 0x64, 0x6C, 0x70, 0x0C,
      0x6F0000, 0x6F00C0, 0x6F00CC, 0x6F0080, 0x400, 0x6165C0, 0x616528, 0xD970 },
    { "Ada", 0x190, 0x19F, 0x610060, 0x688300, 0x68A000, 0x400, 0x64, 0x6C, 0x70, 0x0C,
      0x6F0000, 0x6F00C0, 0x6F00CC, 0x6F0080, 0x400, 0x6165C0, 0x616528, 0xD970 },
};
#define SOR_CTL(s)              (F->sor + 0x20u * (s))
#define HEAD(h, off)            (F->head + F->head_stride * (h) + (off))
#define AVI(h)                  (F->avi + F->sf_stride * (h))
#define GCP(h)                  (F->gcp + F->sf_stride * (h))
#define GCP_DATA(h)             (F->gcp_data + F->sf_stride * (h))
#define ACR(h)                  (F->acr + F->sf_stride * (h))
#define HDMI_CTRL(h)            (F->ctrl + 0x800u * (h))
#define HDA_ENTRY(h)            (F->hda_entry + 0x800u * (h))

/* --------------------------------------------------------------- state */
static volatile u8 *mmio;
static struct vmd_pci gpu;
static u16 gpu_dev, chip;
static const struct family *F;

struct mode { u32 clock; u16 hdisp, htot, vdisp, vtot; u8 vic; };   /* clock: kHz */
struct sink {
    int hdmi, audio, qs;
    char name[14];
    struct mode pref;
    u8 eld[96];
    int eld_len;
};
struct link {                                       /* a SOR lit with TMDS */
    int sor, head, proto;
    struct mode m;
    int port;                                       /* its DDC port, -1: not found */
    struct sink s;
    int on;                                         /* sound on, by us */
    int fw_hdmi, fw_avi;                            /* the firmware had HDMI mode / an AVI InfoFrame on */
    u32 fw_ctrl;
    int own;                                        /* in a mode of ours: the InfoFrame too */
};
static struct link links[8];
static int nlinks;

static int want_port = -1, want_force;

/* the log, for VMMOD nvhdmi (and the kernel log) */
static char logbuf[1800];
static unsigned loglen;

static void say(const char *fmt, ...)
{
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    printf("nvhdmi: %s\n", line);
    unsigned l = strlen(line);
    while (loglen + l + 2 > sizeof logbuf) {        /* drop the oldest lines */
        char *nl = strchr(logbuf, '\n');
        if (!nl) { loglen = 0; break; }
        unsigned cut = (unsigned)(nl + 1 - logbuf);
        memmove(logbuf, logbuf + cut, loglen - cut);
        loglen -= cut;
    }
    memcpy(logbuf + loglen, line, l);
    loglen += l;
    logbuf[loglen++] = '\n';
    logbuf[loglen] = 0;
}

#ifdef NVHDMI_TEST                     /* tests/nvhdmi: a fake card */
u32 test_rd(u32 r);
void test_wr(u32 r, u32 v);
static inline u32 rd(u32 r) { return test_rd(r); }
static inline void wr(u32 r, u32 v) { test_wr(r, v); }
#else
static inline u32 rd(u32 r) { return *(volatile u32 *)(mmio + r); }
static inline void wr(u32 r, u32 v) { *(volatile u32 *)(mmio + r) = v; }
#endif
static inline void mask(u32 r, u32 m, u32 v) { wr(r, (rd(r) & ~m) | v); }
/* What the card answers for a register that isn't there or isn't ours to read */
static int bad(u32 v) { return v == 0xFFFFFFFF || (v & 0xFFF00000) == 0xBAD00000; }

#define KAPI_HAS(field) (K->size >= offsetof(struct vmd_kapi, field) + sizeof(void *))

/* a refusal: the log, and the note on the screen */
static void no(const char *why)
{
    say("GPU scaling: %s", why);
    if (KAPI_HAS(scaler_why)) K->scaler_why(why);
}
/* text with line ends (regs, planes) to the kernel log */
static void log_text(char *t)
{
    while (*t) {
        char *e = t;
        while (*e && *e != '\r' && *e != '\n') e++;
        char c = *e;
        *e = 0;
        if (*t) printf("nvhdmi: " "%s\n", t);
        if (!c) return;
        t = e + 1;
    }
}

/* --------------------------------------------------- the VBIOS (PROM) */
static u32 rom_base, rom_size0, rom_uefi;           /* the PCI ROM in PROM; its first image's size; the E0h image */

static u32 rom_at = 1, rom_val;                     /* the last dword read (rom_at = 1: none) */

static u8 rom8_raw(u32 off)
{
    off += rom_base;
    if (off >= 0x100000) return 0;
    if ((off & ~3u) != rom_at) { rom_at = off & ~3u; rom_val = rd(PROM + rom_at); }
    return (u8)(rom_val >> (8 * (off & 3)));
}
static u32 rom_raw(u32 off, int n) { u32 v = 0; for (int i = 0; i < n; i++) v |= (u32)rom8_raw(off + (u32)i) << (8 * i); return v; }
/* Linux: nvbios_addr: pointers past the first image go on in the E0h one */
static u32 rom(u32 off, int n)
{
    if (rom_uefi && off >= rom_size0) off = off - rom_size0 + rom_uefi;
    return rom_raw(off, n);
}

/* Linux: nvbios_prom_init (the IFR header before the ROM), nvbios_image */
static int rom_open(void)
{
    rom_base = rom_size0 = rom_uefi = 0;
    rom_at = 1;
    u32 sig = rd(PROM);
    if (sig == 0x4947564E) {                        /* "NVGI" */
        u32 f1 = rd(PROM + 4), ver = (f1 >> 8) & 0xFF, off = 0;
        if (ver == 1 || ver == 2) {
            off = rd(PROM + ((f1 >> 16) & 0x7FFC) + 4);
        } else if (ver == 3) {
            u32 size = rd(PROM + 8) & 0xFFFFC, dir = rd(PROM + size) + 4096;
            if (dir < 0xFFFF0 && !(dir & 3) && rd(PROM + dir) == 0x44524652) off = rd(PROM + dir + 8);   /* "RFRD" */
        }
        if (!off || off >= 0x100000) { say("VBIOS: can't follow its IFR header (version %u)", ver); return -1; }
        rom_base = off;
    }
    if (rom_raw(0, 2) != 0xAA55) { say("VBIOS: none readable in the PROM (%08x)", sig); return -1; }
    u32 base = 0;
    for (int i = 0; i < 8; i++) {
        u32 s = rom_raw(base, 2);
        if (s != 0xAA55 && s != 0xBB77 && s != 0x4E56) break;
        u32 p = base + rom_raw(base + 0x18, 2), ps = rom_raw(p, 4);
        if (ps != 0x52494350 && ps != 0x53494752 && ps != 0x5344504E) break;   /* PCIR, RGIS, NPDS */
        u32 size = rom_raw(p + 0x10, 2) * 512, type = rom_raw(p + 0x14, 1), last = rom_raw(p + 0x15, 1) & 0x80;
        u32 e = (p + rom_raw(p + 0x0A, 2) + 15) & ~15u;
        if (type != 0x70 && rom_raw(e, 4) == 0x4544504E) {                      /* "NPDE" */
            size = rom_raw(e + 8, 2) * 512;
            last = rom_raw(e + 0x0A, 1) & 0x80;
        }
        if (!i) rom_size0 = size;
        else if (type == 0xE0) { rom_uefi = base; break; }
        if (last || !size) break;
        base += size;
    }
    return 0;
}

/* The DCB's TMDS outputs on the chip, with their DDC ports */
struct outp { u8 or, sublinks, port, shared; };     /* or: mask; port FFh: none; shared: DP AUX pad or FFh */
static struct outp outps[16];
static int noutps;

/* The limits of the heads' pixel PLLs, kHz. Linux: bit_entry,
   pll_limits_table, nvbios_pll_parse, tables 4.0 and 5.0 */
static struct pll_lim { u32 ref, max, in_min, in_max; u8 min_m, max_m, min_n, max_n, min_p, max_p; } vpll[4];
static void read_plls(void)
{
    memset(vpll, 0, sizeof vpll);
    u32 bit = 0, tab = 0;
    for (u32 o = 0; o + 5 < rom_size0 && !bit; o++)
        if (rom8_raw(o) == 0xFF && rom8_raw(o + 1) == 0xB8 && rom_raw(o + 2, 3) == 0x544942) bit = o;      /* "BIT" */
    if (!bit) return;
    for (u32 i = 0, e = bit + 12; i < rom(bit + 10, 1); i++, e += rom(bit + 9, 1)) {
        if (rom(e, 1) != 'C') continue;
        u32 v = rom(e + 1, 1), len = rom(e + 2, 2), at = rom(e + 4, 2);
        tab = v == 1 && len >= 10 ? rom(at + 8, 2) : v == 2 && len >= 4 ? rom(at, 4) : 0;
        break;
    }
    u32 ver = tab ? rom(tab, 1) : 0, hdr = rom(tab + 1, 1), len = rom(tab + 2, 1), cnt = rom(tab + 3, 1);
    if (ver != 0x40 && ver != 0x50) return;
    for (u32 i = 0, e = tab + hdr; i < cnt; i++, e += len) {
        u32 t = rom(e, 1), d;
        if (t < 0x80 || t > 0x83) continue;                                     /* VPLL 0 .. 3 */
        struct pll_lim *l = &vpll[t - 0x80];
        if (ver == 0x40) { l->ref = rom(e + 9, 2) * 1000; d = rom(e + 1, 2); }
        else             { l->ref = rom(e + 1, 2) * 1000; d = e + 5; }
        l->max = rom(d + 2, 2) * 1000; l->in_min = rom(d + 4, 2) * 1000; l->in_max = rom(d + 6, 2) * 1000;
        l->min_m = (u8)rom(d + 8, 1); l->max_m = (u8)rom(d + 9, 1); l->min_n = (u8)rom(d + 10, 1); l->max_n = (u8)rom(d + 11, 1);
        l->min_p = (u8)rom(d + 12, 1); l->max_p = (u8)rom(d + 13, 1);
        if (!l->ref) l->ref = 27000;                                            /* the crystal */
    }
}

/* Linux: dcb_table, dcb_outp_parse, dcb_i2c_table, dcb_i2c_parse */
static void read_dcb(void)
{
    noutps = 0;
    u32 shadow = rd(PCI_ROM_SHADOW);
    wr(PCI_ROM_SHADOW, shadow & ~1u);               /* the PROM itself, not its copy */
    if (rom_open()) goto out;
    if (chip >= 0x160) read_plls();
    u32 dcb = rom(0x36, 2), ver = dcb ? rom(dcb, 1) : 0;
    if (ver < 0x30 || ver >= 0x42 || rom(dcb + 6, 4) != 0x4EDCBDCB) { say("VBIOS: no DCB it knows (at %04x, version %02x)", dcb, ver); goto out; }
    u32 hdr = rom(dcb + 1, 1), cnt = rom(dcb + 2, 1), len = rom(dcb + 3, 1), ccb = rom(dcb + 4, 2);
    u32 cver = ccb ? rom(ccb, 1) : 0, chdr = ccb ? rom(ccb + 1, 1) : 0, ccnt = ccb ? rom(ccb + 2, 1) : 0, clen = ccb ? rom(ccb + 3, 1) : 0;
    for (u32 i = 0; i < cnt && noutps < 16; i++) {
        u32 e = dcb + hdr + i * len, conn = rom(e, 4), conf = rom(e + 4, 4), type = conn & 15;
        if (!conn || conn == 0xFFFFFFFF || type == 14) break;                   /* the end */
        if (type != 2 || (conn >> 20) & 3) continue;                            /* TMDS, on the chip */
        struct outp *o = &outps[noutps++];
        u32 idx = (conn >> 4) & 15;
        o->or = (u8)((conn >> 24) & 15);
        o->sublinks = (u8)((conf >> 4) & 3);
        o->port = o->shared = 0xFF;
        if (idx < ccnt) {
            u32 c = rom(ccb + chdr + idx * clen, 4), t = c >> 24;
            if (cver >= 0x41 || t == 6) {                                       /* PMGR: DDC and AUX in one entry */
                if ((c & 31) != 31) o->port = (u8)(c & 31);
                if (((c >> 5) & 31) != 31) o->shared = (u8)((c >> 5) & 31);
            } else if (t == 5) {                                                /* NVIO */
                o->port = (u8)(c & 15);
                if (c & 0x100) o->shared = (u8)((c >> 9) & 0x7F);
            }
            if (o->port != 0xFF && o->port >= DDC_PORTS) o->port = 0xFF;
            if (o->shared != 0xFF && o->shared >= 16) o->shared = 0xFF;
        }
    }
    say("VBIOS: DCB %u.%u, %d TMDS output%s", ver >> 4, ver & 15, noutps, noutps == 1 ? "" : "s");
out:
    wr(PCI_ROM_SHADOW, shadow);
}

/* The SOR that feeds output o now, -1: none. Linux: gm200_sor_route_get;
   before GM200 an output is wired to its own SOR. */
static int outp_feeds(const struct outp *o, int sor, int proto)
{
    int mac = 0;
    while (mac < 4 && !(o->or & (1 << mac))) mac++;
    if (chip >= 0x120) {
        for (int s = 0; s < 2; s++)
            if ((o->sublinks & (1 << s)) && (int)(rd(SOR_ROUTE(mac * 2 + s)) & 15) == sor + 1) return 1;
        return 0;
    }
    int l = proto == 1 ? 1 : proto == 2 ? 2 : 3;    /* the SOR's link A, B, both */
    return (o->or & (1 << sor)) && (!o->sublinks || (o->sublinks & l));
}

/* ----------------------------------------------------------- DDC (I2C) */
/* Linux: nvkm_i2c_bit_xfer on gf119_i2c_bus: the pins, bit by bit */
static u32 ddc_reg;

static int scl_up(void)
{
    mask(ddc_reg, DDC_SCL, DDC_SCL);
    for (int i = 0; i < 2200; i++) {                /* the monitor may hold it: at most 2.2 ms */
        udelay(1);
        if (rd(ddc_reg) & DDC_SCL_IN) return 0;
    }
    return -1;
}
static void sda(int v) { mask(ddc_reg, DDC_SDA, v ? DDC_SDA : 0); }
static void scl_down(void) { mask(ddc_reg, DDC_SCL, 0); }

static int i2c_start(void)
{
    int e = 0;
    if ((rd(ddc_reg) & (DDC_SCL_IN | DDC_SDA_IN)) != (DDC_SCL_IN | DDC_SDA_IN)) {   /* also a repeated start */
        scl_down();
        sda(1);
        e = scl_up();
        udelay(5);
    }
    sda(0); udelay(5);
    scl_down(); udelay(5);
    return e;
}
static void i2c_stop(void)
{
    scl_down(); sda(0); udelay(1);
    mask(ddc_reg, DDC_SCL, DDC_SCL); udelay(5);
    sda(1); udelay(5);
}
static int i2c_bit(int out)                         /* one clock: drive out (1 lets go), what the line was */
{
    sda(out); udelay(1);
    if (scl_up()) return -1;
    udelay(5);
    int v = !!(rd(ddc_reg) & DDC_SDA_IN);
    scl_down(); udelay(5);
    return v;
}
static int i2c_put(u8 b)
{
    for (int i = 7; i >= 0; i--) if (i2c_bit((b >> i) & 1) < 0) return -1;
    return i2c_bit(1) ? -1 : 0;                     /* acknowledged: low */
}
static int i2c_get(u8 *b, int last)
{
    *b = 0;
    for (int i = 7; i >= 0; i--) { int v = i2c_bit(1); if (v < 0) return -1; *b |= (u8)(v << i); }
    return i2c_bit(last) < 0 ? -1 : 0;
}
static int edid_block(int n, u8 *buf)
{
    for (int attempt = 0; attempt < 3; attempt++) {
        int e = 0;
        if (n >= 2) e = i2c_start() || i2c_put(0x60) || i2c_put((u8)(n >> 1));   /* E-DDC segment */
        if (!e) e = i2c_start() || i2c_put(0xA0) || i2c_put((u8)((n & 1) << 7)) || i2c_start() || i2c_put(0xA1);
        for (int i = 0; i < 128 && !e; i++) e = i2c_get(buf + i, i == 127);
        i2c_stop();
        u8 s = 0;
        for (int i = 0; i < 128; i++) s += buf[i];
        if (!e && !s) return 0;
    }
    return -1;
}

/* ---------------------------------------------------------------- EDID */
#define MAXBLK 4
static u8 edid[MAXBLK * 128];

/* The monitor on DDC port `port` into edid: its blocks, 0: none answers */
static int read_edid(int port, int shared)
{
    ddc_reg = DDC(port);
    u32 was = rd(ddc_reg), pad = F->pad + 0x50u * (u32)(shared & 15), p0 = 0, pc = 0;
    if (bad(was)) return 0;
    if (shared != 0xFF) {                           /* the pad to DDC, not DP AUX */
        p0 = rd(pad); pc = rd(pad + 0xC);
        mask(pad, 0xC003, 0xC001);
        mask(pad + 0xC, 1, 0);
        udelay(20);
    }
    wr(ddc_reg, DDC_SCL | DDC_SDA | DDC_SW);
    udelay(20);
    memset(edid, 0, sizeof edid);
    int n = 0;
    if (!edid_block(0, edid) && !memcmp(edid, "\x00\xFF\xFF\xFF\xFF\xFF\xFF\x00", 8)) {
        int all = edid[126] + 1;
        if (all > MAXBLK) all = MAXBLK;
        for (n = 1; n < all && !edid_block(n, edid + n * 128); n++) {}
    }
    wr(ddc_reg, was & (DDC_SCL | DDC_SDA | DDC_SW));
    if (shared != 0xFF) { wr(pad, p0); wr(pad + 0xC, pc); }
    return n;
}

/* Linux: drm_detect_hdmi_monitor, drm_detect_monitor_audio, drm_edid_to_eld */
static void parse_edid(int blocks, struct sink *s)
{
    const u8 *e = edid;
    u8 *eld = s->eld;
    memset(s, 0, sizeof *s);
    const u8 *d = e + 54;                           /* the preferred timing */
    if (d[0] | d[1]) {
        s->pref.clock = (u32)(d[0] | d[1] << 8) * 10;
        s->pref.hdisp = (u16)(d[2] | (d[4] & 0xF0) << 4);
        s->pref.htot = (u16)(s->pref.hdisp + (d[3] | (d[4] & 0x0F) << 8));
        s->pref.vdisp = (u16)(d[5] | (d[7] & 0xF0) << 4);
        s->pref.vtot = (u16)(s->pref.vdisp + (d[6] | (d[7] & 0x0F) << 8));
    }
    for (int k = 54; k <= 108; k += 18)             /* the monitor's name */
        if (!e[k] && !e[k + 1] && e[k + 3] == 0xFC) {
            int n = 0;
            for (int i = 0; i < 13 && e[k + 5 + i] != 0x0A; i++) s->name[n++] = (char)e[k + 5 + i];
            while (n && s->name[n - 1] == ' ') n--;
            s->name[n] = 0;
        }
    int mnl = (int)strlen(s->name), sads = 0, cver = 0;
    memcpy(eld + 20, s->name, (size_t)mnl);
    for (int b = 1; b < blocks; b++) {
        const u8 *c = e + b * 128;
        if (c[0] != 0x02) continue;                 /* CTA-861 */
        if (!cver) cver = c[1] & 7;
        if (c[3] & 0x40) s->audio = 1;              /* basic audio */
        if (c[1] < 3 || c[2] < 4 || c[2] > 127) continue;
        for (int i = 4; i < c[2]; i += (c[i] & 0x1F) + 1) {
            int tag = c[i] >> 5, len = c[i] & 0x1F;
            const u8 *db = c + i;
            if (i + len >= c[2]) break;
            if (tag == 1) {                         /* sound formats */
                int n = len / 3;
                if (n > 15 - sads) n = 15 - sads;
                memcpy(eld + 20 + mnl + sads * 3, db + 1, (size_t)n * 3);
                sads += n;
                if (n) s->audio = 1;
            } else if (tag == 3 && len >= 3) {      /* HDMI's (00-0C-03) or the HDMI Forum's (C4-5D-D8) */
                if ((db[1] == 0x03 && db[2] == 0x0C && db[3] == 0x00) || (db[1] == 0xD8 && db[2] == 0x5D && db[3] == 0xC4)) s->hdmi = 1;
            } else if (tag == 4 && len >= 1) {      /* speakers */
                eld[7] = db[1];
            } else if (tag == 7 && len >= 2 && db[1] == 0 && (db[2] & 0x40)) {
                s->qs = 1;                          /* RGB range selectable */
            }
        }
    }
    if (s->audio && !sads) {                        /* basic audio alone: stereo, 32/44.1/48 kHz, 16 bits */
        eld[20 + mnl] = 0x09; eld[21 + mnl] = 0x07; eld[22 + mnl] = 0x01;
        sads = 1;
    }
    eld[0] = 2 << 3;                                /* ELD version: CEA-861-D */
    eld[4] = (u8)((cver ? cver : 3) << 5 | mnl);
    eld[5] = (u8)(sads << 4);                       /* connection type 0: HDMI */
    memcpy(eld + 16, e + 8, 4);                     /* manufacturer, product */
    eld[2] = (u8)((16 + mnl + sads * 3 + 3) / 4);
    s->eld_len = 4 + eld[2] * 4;
}
static void basic_sink(struct sink *s)              /* no EDID: a monitor that plays plain stereo */
{
    memset(s, 0, sizeof *s);
    s->hdmi = s->audio = 1;
    strcpy(s->name, "HDMI");
    s->eld[0] = 2 << 3; s->eld[2] = 6; s->eld[4] = 3 << 5 | 4; s->eld[5] = 1 << 4; s->eld[7] = 1;
    memcpy(s->eld + 20, "HDMI\x09\x07\x01", 7);
    s->eld_len = 28;
}

/* ------------------------------------------------------------ the links */
static u32 refresh(const struct mode *m)
{
    u32 t = (u32)m->htot * m->vtot;
    return t ? (u32)(((uint64_t)m->clock * 1000 + t / 2) / t) : 0;
}
static const struct mode cea[] = {
    { 594000, 3840, 4400, 2160, 2250, 97 }, { 594000, 3840, 5280, 2160, 2250, 96 },
    { 148500, 1920, 2200, 1080, 1125, 16 }, { 148500, 1920, 2640, 1080, 1125, 31 },
    {  74250, 1280, 1650,  720,  750,  4 }, {  74250, 1280, 1980,  720,  750, 19 },
    {  27000,  720,  858,  480,  525,  2 }, {  27000,  720,  864,  576,  625, 17 },
    {  25175,  640,  800,  480,  525,  1 },
};
static int same_mode(const struct mode *a, const struct mode *b)
{
    u32 d = a->clock > b->clock ? a->clock - b->clock : b->clock - a->clock;
    return a->hdisp == b->hdisp && a->vdisp == b->vdisp && a->htot == b->htot && a->vtot == b->vtot && d <= b->clock / 500;
}

/* Every SOR on with TMDS, from the armed state. Linux: gf119/gv100_sor_state, _head_state */
static void find_links(void)
{
    nlinks = 0;
    u32 units = rd(F->units);
    if (bad(units)) { say("the display engine doesn't answer (%08x)", units); return; }
    u32 heads = units & (F->first >= 0x140 ? 0xFF : 0x0F), sors = (units >> 8) & 0xFF;
    for (int s = 0; s < 8 && nlinks < 8; s++) {
        if (!(sors & (1u << s))) continue;
        u32 c = rd(SOR_CTL(s)), owner = c & heads;
        int proto = (int)(c >> 8) & 15, h = 0;
        if (bad(c) || !owner) continue;
        while (!(owner & (1u << h))) h++;
        struct link *l = &links[nlinks];
        memset(l, 0, sizeof *l);
        l->sor = s; l->head = h; l->proto = proto; l->port = -1;
        u32 t = rd(HEAD(h, F->h_total)), be = rd(HEAD(h, F->h_blanke)), bs = rd(HEAD(h, F->h_blanks));
        l->m.htot = t & 0x7FFF; l->m.vtot = (t >> 16) & 0x7FFF;
        l->m.hdisp = (u16)((bs & 0x7FFF) - (be & 0x7FFF));
        l->m.vdisp = (u16)(((bs >> 16) & 0x7FFF) - ((be >> 16) & 0x7FFF));
        l->m.clock = (rd(HEAD(h, F->h_hz)) & 0x7FFFFFFF) / 1000;
        for (unsigned i = 0; i < sizeof cea / sizeof cea[0]; i++) if (same_mode(&l->m, &cea[i])) l->m.vic = cea[i].vic;
        int tmds = proto == 1 || proto == 2 || proto == 5;
        say("SOR %d: head %d, %s (protocol %x), %ux%u@%u, %u kHz", s, h, tmds ? "HDMI/DVI" : proto == 8 || proto == 9 ? "DisplayPort" :
            proto == 0 ? "LVDS" : proto == 12 ? "HDMI 2.1 FRL" : "other", proto, l->m.hdisp, l->m.vdisp, refresh(&l->m), l->m.clock);
        if (!tmds) continue;
        l->fw_ctrl = rd(HDMI_CTRL(h));
        l->fw_hdmi = !bad(l->fw_ctrl) && (l->fw_ctrl & HDMI_ENABLE);
        l->fw_avi = l->fw_hdmi && (rd(AVI(h)) & 1);
        nlinks++;
    }
}

/* The monitor on a link: the DDC port its connector has, else a look at all
   of them: the one monitor there is, or the one whose own mode is shown. */
static int find_sink(struct link *l)
{
    int n;
    if (want_port >= 0) {
        if ((n = read_edid(want_port, 0xFF))) { parse_edid(n, &l->s); l->port = want_port; return 0; }
        say("SOR %d: no monitor answers on DDC port %d", l->sor, want_port);
        return -1;
    }
    for (int i = 0; i < noutps; i++) {
        const struct outp *o = &outps[i];
        if (o->port == 0xFF || !outp_feeds(o, l->sor, l->proto)) continue;
        if ((n = read_edid(o->port, o->shared))) { parse_edid(n, &l->s); l->port = o->port; return 0; }
        say("SOR %d: no EDID on its connector's DDC port %d", l->sor, o->port);
    }
    struct sink s;
    int found = 0, exact = 0;
    for (int p = 0; p < DDC_PORTS; p++) {
        if (!(n = read_edid(p, 0xFF))) continue;
        parse_edid(n, &s);
        int same = same_mode(&l->m, &s.pref);
        say("DDC port %d: \"%s\"%s", p, s.name[0] ? s.name : "?", same ? ", this mode is its own" : "");
        found++; exact += same;
        if (found == 1 || (same && exact == 1)) { l->s = s; l->port = p; }
    }
    if (found == 1 || exact == 1) return 0;
    if (found) say("SOR %d: can't tell which of the %d monitors is on it: VMMOD nvhdmi on port=N", l->sor, found);
    l->port = -1;
    return -1;
}

/* ----------------------------------------------------------- HDMI mode */
/* Linux: nv50_hdmi_enable, gf119/gk104/gv100_sor_hdmi_ctrl. Not the
   scrambling above 340 MHz (HDMI 2.0): the firmware that set such a mode
   has done that, or there would be no picture. */
static void hdmi_mode(const struct link *l)
{
    int h = l->head, ac = ((int)l->m.htot - l->m.hdisp - HDMI_REKEY - 18) / 32;
    if (ac < 0) ac = 0;
    if (ac > 31) ac = 31;
    mask(GCP(h), 1, 0);                             /* General Control: AVMute off */
    wr(GCP_DATA(h), 0x10);
    mask(GCP(h), 1, 1);
    if (F->acr) wr(ACR(h), 0x82000000);             /* audio clock regeneration, CTS by the hardware */
    mask(HDMI_CTRL(h), HDMI_CTRL_MASK, HDMI_ENABLE | (u32)ac << 16 | HDMI_REKEY);
    if (l->fw_avi && !l->own) return;               /* the firmware's own InfoFrame is right for its picture */
    u8 f[17];                                       /* type, version, length, checksum, 13 bytes */
    memset(f, 0, sizeof f);
    f[0] = 0x82; f[1] = 2; f[2] = 13;
    f[4] = 0x10;                                    /* RGB, active format present */
    int wide = l->m.hdisp * 9 == l->m.vdisp * 16 || l->m.vic;
    if (l->m.vic == 1 || l->m.vic == 2 || l->m.vic == 17 || l->m.hdisp * 3 == l->m.vdisp * 4) wide = -1;
    f[5] = (u8)((wide < 0 ? 1 : wide ? 2 : 0) << 4 | 8);
    f[6] = l->s.qs ? 2 << 2 : 0;                    /* full range, where the monitor can be told */
    f[7] = l->m.vic;
    u8 sum = 0;
    for (int i = 0; i < 17; i++) sum += f[i];
    f[3] = (u8)(0x100 - sum);
    mask(AVI(h), 1, 0);
    wr(AVI(h) + 0x08, f[0] | (u32)f[1] << 8 | (u32)f[2] << 16);     /* Linux: pack_hdmi_infoframe */
    wr(AVI(h) + 0x0C, f[3] | (u32)f[4] << 8 | (u32)f[5] << 16 | (u32)f[6] << 24);
    wr(AVI(h) + 0x10, f[7] | (u32)f[8] << 8 | (u32)f[9] << 16);
    wr(AVI(h) + 0x14, f[10] | (u32)f[11] << 8 | (u32)f[12] << 16 | (u32)f[13] << 24);
    wr(AVI(h) + 0x18, f[14] | (u32)f[15] << 8 | (u32)f[16] << 16);
    mask(AVI(h), 1, 1);
}

/* --------------------------------------------------------------- audio */
/* The HD Audio function (the GPU's function 1). Some firmware hides it
   (Linux: quirk_nvidia_hda); config offset 488h is past what ports CF8h/
   CFCh reach, so through its mirror in the registers. */
static int audio_function(void)
{
    struct vmd_pci a = { gpu.bus, gpu.dev, 1 };
    u32 id = K->pci_read(&a, 0);
    if (id == 0xFFFFFFFF && !(rd(PCI_HDA) & PCI_HDA_ENABLE)) {
        mask(PCI_HDA, PCI_HDA_ENABLE, PCI_HDA_ENABLE);
        mdelay(20);
        id = K->pci_read(&a, 0);
        say("the HD Audio function was hidden: %s", id == 0xFFFFFFFF ? "it stays so" : "it shows now");
    }
    if (id == 0xFFFFFFFF || (K->pci_read(&a, 8) >> 16) != 0x0403) {
        say("no HD Audio function at %02x:%02x.1 (%08x): no HDMI sound", a.bus, a.dev, id);
        return -1;
    }
    if (!(K->pci_read(&a, 0x10) & ~15u)) {
        say("HD Audio %04x at %02x:%02x.1 has no address (the firmware gave it none): no HDMI sound", id >> 16, a.bus, a.dev);
        return -1;
    }
    say("HD Audio %04x at %02x:%02x.1", id >> 16, a.bus, a.dev);
    return 0;
}

/* Linux: gm200/gv100/tu102/ga102_sor_new: which SORs reach the audio codec */
static int sor_has_audio(int sor)
{
    if (chip < 0x120) return 1;
    u32 v = rd(HDA_SORS);
    if (chip < 0x160 && !(v & 0x40000000)) v = chip < 0x140 ? rd(0x101034) : rd(0x118FB0) >> 8;
    return bad(v) || (v >> sor & 1);
}

/* Linux: gf119_sor_hda_hpd, gf119_sor_hda_eld, _hda_device_entry */
static void audio_on(const struct link *l)
{
    u32 eld = HDA_ELD(l->sor, l->head), ctl = HDA_CTL(l->sor, l->head);
    mask(HDA_ENTRY(l->head), 0x70, (u32)l->head << 4);
    mask(ctl, HDA_CTL_TRIGGER | HDA_CTL_PRESENT, HDA_CTL_TRIGGER | HDA_CTL_PRESENT);
    for (int i = 0; i < 0x60; i++) wr(eld, (u32)i << 8 | (i < l->s.eld_len ? l->s.eld[i] : 0));
    mask(ctl, HDA_CTL_TRIGGER | HDA_CTL_ELDV, HDA_CTL_TRIGGER | HDA_CTL_ELDV);
}
static void audio_off(const struct link *l)
{
    mask(HDA_CTL(l->sor, l->head), HDA_CTL_TRIGGER | HDA_CTL_ELDV | HDA_CTL_PRESENT, HDA_CTL_TRIGGER);
}

/* ------------------------------------------------------------- on, off */
static void rescan(void)
{
    if (!KAPI_HAS(audio_rescan)) { say("sound: this vmdos can't be told to look again for the HDMI output"); return; }
    mdelay(20);                                     /* the codec takes the ELD in */
    K->audio_rescan();
}

static void link_off(struct link *l)                /* sound off, HDMI mode as the firmware had it */
{
    audio_off(l);
    if (l->fw_hdmi) {
        mask(HDMI_CTRL(l->head), HDMI_CTRL_MASK, l->fw_ctrl & HDMI_CTRL_MASK);
        if (!l->fw_avi) mask(AVI(l->head), 1, 0);
    } else {
        mask(HDMI_CTRL(l->head), HDMI_ENABLE, 0);
        mask(GCP(l->head), 1, 0);
        mask(AVI(l->head), 1, 0);
    }
    l->on = 0;
}

static void hdmi_off(void)
{
    int n = 0;
    for (int i = 0; i < nlinks; i++)
        if (links[i].on) {
            link_off(&links[i]);
            n++;
            say("SOR %d: HDMI sound off (the firmware's picture stays)", links[i].sor);
        }
    if (n) rescan();
}

/* Monitors on connectors nothing feeds: said, since their screens are dark */
static void dark_monitors(void)
{
    for (int i = 0; i < noutps; i++) {
        const struct outp *o = &outps[i];
        int fed = o->port == 0xFF, n;
        for (int k = 0; k < nlinks && !fed; k++) fed = outp_feeds(o, links[k].sor, links[k].proto) || links[k].port == o->port;
        if (fed || !(n = read_edid(o->port, o->shared))) continue;
        struct sink s;
        parse_edid(n, &s);
        say("DDC port %d: \"%s\" is connected but the firmware left it dark; lighting it isn't supported yet", o->port,
            s.name[0] ? s.name : "?");
    }
}

static int hdmi_on(void)
{
    hdmi_off();
    find_links();
    read_dcb();
    int n = 0, audio = -1;
    for (int i = 0; i < nlinks; i++) {
        struct link *l = &links[i];
        if (find_sink(l)) {
            if (!want_force && !l->fw_hdmi) {
                say("SOR %d: no EDID, so HDMI or DVI isn't known: left alone (VMMOD nvhdmi on force)", l->sor);
                continue;
            }
            say("SOR %d: no EDID: taken for an HDMI monitor with stereo sound%s", l->sor, want_force ? " (force)" : " (the firmware uses HDMI mode)");
            basic_sink(&l->s);
        } else {
            say("SOR %d: \"%s\" on DDC port %d: %s, %s", l->sor, l->s.name[0] ? l->s.name : "?", l->port,
                l->s.hdmi ? "HDMI" : "DVI", l->s.audio ? "takes sound" : "no sound");
            if (!l->s.hdmi || !l->s.audio) continue;
        }
        if (audio < 0 && (audio = audio_function() ? 0 : 1) == 0) break;
        if (!sor_has_audio(l->sor)) say("SOR %d: the card says this one has no way to the audio codec; trying anyway", l->sor);
        hdmi_mode(l);
        audio_on(l);
        l->on = 1;
        u32 c = rd(HDMI_CTRL(l->head)), a = rd(HDA_CTL(l->sor, l->head));
        if (bad(c) || !(c & HDMI_ENABLE) || bad(a) || (a & 3) != 3) {
            say("SOR %d: the card didn't take it (HDMI_CTRL %08x, HDA %08x)", l->sor, c, a);
            link_off(l);
            continue;
        }
        say("SOR %d: HDMI %ux%u@%u with sound (HDMI mode %s, AVI %s, ELD %d bytes)", l->sor, l->m.hdisp, l->m.vdisp, refresh(&l->m),
            l->fw_hdmi ? "was on" : "turned on", l->fw_avi ? "the firmware's" : "ours", l->s.eld_len);
        n++;
    }
    if (!nlinks) say("the firmware lit no HDMI/DVI output on this card");
    dark_monitors();
    if (!n) return -1;
    rescan();
    say("sound: vmdos looks for the HDMI output now (Ctrl+Shift+F2 switches to it; audio=hdmi does at once)");
    return 0;
}

/* --------------------------------------------------------- GPU scaling */
/* vmdos draws the picture at the VGA's size in the framebuffer's corner;
   the head shows just that corner (its input viewport) and its output
   scaler stretches it to the box (its output viewport). On Volta and later
   those are methods of the display's core channel, which the firmware ran:
   it is taken over the first time (Linux: tu102_disp_init,
   gv100_disp_core_init), with its state as it was, then each change is
   pushed as Linux's headc37d_view does. Nothing is touched before
   scale=gpu asks. Before Volta: not done, vmdos scales. */
#define CORE_CTL                0x6104E0            /* 0: allocated, 1: connected, 4: PUT writable */
#define CORE_STATUS             0x610630            /* 20:16 the state */
#define  CORE_IDLE              0x0B
#define CORE_PUSH_HI            0x610B20
#define CORE_PUSH_LO            0x610B24            /* address >> 8, 1:0 where: 3 coherent RAM */
#define CORE_PUSH_VALID         0x610B28
#define CORE_PUSH_LIMIT         0x610B2C
#define CORE_PUT                0x680000
#define CORE_GET                0x680004
#define ASSEMBLY(m)             (0x680000u + (m))   /* a method's value pushed last */
#define ARMED(m)                (0x688000u + (m))   /* and the one on the screen */
#define DISP_OWNER              0x6254E8            /* 0: the firmware's claim, 1: it has it */
#define EVT_CTRL                0x611860            /* 2:0 supervisors waiting */
#define SUPER_MAIN              0x6107A8
#define SUPER_HEAD(h)           (0x6107ACu + 4u * (h))
#define CORE_EXCEPTION          0x611020            /* then the data, the code */
#define HEAD_VLINE(h)           (0x616330u + 0x800u * (h))
/* core channel methods; a head's are 400h apart */
#define M_UPDATE                0x200
#define M_INTERLOCK             0x218
#define M_WINDOW_INTERLOCK      0x21C
#define HM(h, m)                ((m) + 0x400u * (h))
#define M_SCALER                0x2014              /* 2:0, 6:4: taps, down and across: 1: two */
#define M_BOUNDS                0x2030              /* 8: may scale up, 14:12 (Turing on): taps */
#define M_POINT_IN              0x2048
#define M_SIZE_IN               0x204C
#define M_SIZE_OUT              0x2058
#define M_POINT_OUT             0x205C              /* from the middle, signed */
static const u16 view_m[] = { M_SCALER, M_BOUNDS, M_POINT_IN, M_SIZE_IN, M_SIZE_OUT, M_POINT_OUT };
#define NVIEW ((int)(sizeof view_m / sizeof view_m[0]))
/* a head's other state (Linux: gv100_disp_core_mthd_head) */
static const u16 head_m[] = {
    0x2000, 0x2004, 0x2008, 0x200C, 0x2014, 0x2018, 0x201C, 0x2020, 0x2028, 0x202C, 0x2030, 0x2038, 0x203C, 0x2048, 0x204C, 0x2050, 0x2054,
    0x2058, 0x205C, 0x2060, 0x2064, 0x2068, 0x206C, 0x2070, 0x2074, 0x2078, 0x207C, 0x2080, 0x2088, 0x2090, 0x209C, 0x20A0, 0x20A4, 0x20A8,
    0x20AC, 0x2180, 0x2184, 0x218C, 0x2194, 0x2198, 0x219C, 0x21A0, 0x21A4, 0x2214, 0x2218 };

static u32 *push;                                   /* the channel's buffer: a page */
static u32 put;                                     /* bytes */
static int core_ours, core_failed, sc_on;
static struct { int head; u32 bx, by, bw, bh, w, h, was[NVIEW]; } schead[4];    /* the heads scaled, as they were */
static int nsc;
static u32 full_w, full_h;

static u32 core_state(void) { return rd(CORE_STATUS) >> 16 & 0x1F; }
static int core_idle(u32 us)
{
    for (u32 t = 0; t < us; t += 20) { if (core_state() == CORE_IDLE) return 0; udelay(20); }
    return -1;
}
static void method(u32 m, u32 v)
{
    push[put / 4] = 1u << 18 | m;
    push[put / 4 + 1] = v;
    put += 8;
}
/* the heads' pixel PLLs. Linux: tu102_devinit_pll_set, ga100_devinit_pll_set */
#define VPLL_CTL(h)             (0xEF00u + 0x40u * (h))
#define VPLL_COEF(h)            (0xEF04u + 0x40u * (h))     /* P 21:16, Turing N 15:8, M 7:0 */
#define VPLL_0C(h)              (0xEF0Cu + 0x40u * (h))
#define VPLL_FRAC(h)            (0xEF10u + 0x40u * (h))     /* Turing: fN 31:16 */
#define VPLL_NFRAC(h)           (0xEF18u + 0x40u * (h))     /* Ampere: N 31:16, fN 15:0 */
#define VPLL_GO(h)              (0xE9C0u + 4u * (h))
struct coef { u32 m, n, p, fn; };
static int pll_want = -1;                           /* the head whose PLL the next supervisor 2 sets */
static struct coef pll_new;
static void pll_get(u32 h, struct coef *c)
{
    u32 v = rd(VPLL_COEF(h)), f = rd(chip >= 0x170 ? VPLL_NFRAC(h) : VPLL_FRAC(h));
    c->m = v & 0xFF; c->p = v >> 16 & 0x3F;
    if (chip >= 0x170) { c->n = f >> 16; c->fn = f & 0xFFFF; }
    else { c->n = v >> 8 & 0xFF; c->fn = f >> 16; }
}
static void pll_put(u32 h, const struct coef *c)
{
    if (chip >= 0x170) {
        wr(VPLL_CTL(h), 0x02080004);
        wr(VPLL_NFRAC(h), c->n << 16 | c->fn);
        wr(VPLL_COEF(h), c->p << 16 | c->m);
        wr(VPLL_GO(h), 1);
    } else {
        wr(VPLL_FRAC(h), c->fn << 16);
        wr(VPLL_COEF(h), c->p << 16 | c->n << 8 | c->m);
        wr(VPLL_0C(h), 0x900);
        wr(VPLL_CTL(h), 0x02000014);
    }
}
/* kHz: ref * (N + (fN + 4096) / 8192) / (M * P), fN signed */
static u32 pll_khz(const struct pll_lim *l, const struct coef *c)
{
    u32 d = c->m * c->p;
    return d ? (u32)((uint64_t)l->ref * (c->n * 8192 + 4096 + (u32)(int)(int16_t)c->fn) / 8192 / d) : 0;
}
/* Linux: gt215_pll_calc */
static int pll_calc(const struct pll_lim *l, u32 khz, struct coef *c)
{
    if (!l->ref || !l->max || !l->in_min || !l->in_max || !l->max_p) return -1;
    c->p = l->max / khz;
    if (c->p > l->max_p) c->p = l->max_p;
    if (c->p < l->min_p) c->p = l->min_p;
    u32 lo = (l->ref + l->in_max) / l->in_max, hi = (l->ref + l->in_min) / l->in_min;
    if (lo < l->min_m) lo = l->min_m;
    if (hi > l->max_m) hi = l->max_m;
    if (lo > hi) lo = hi;
    for (c->m = lo; c->m && c->m <= hi; c->m++) {
        uint64_t t = (uint64_t)khz * c->p * c->m;
        u32 n = (u32)(t / l->ref), f = (u32)(t % l->ref);
        if (f < l->ref / 2) { n--; f += l->ref; }
        if (n < l->min_n) continue;
        if (n > l->max_n) return -1;
        c->n = n;
        c->fn = ((u32)((((uint64_t)f << 13) + l->ref / 2) / l->ref) - 4096) & 0xFFFF;
        return 0;
    }
    return -1;
}

/* What was pushed, done by the channel: 0; the display's supervisors (a
   mode's clocks, normally the driver's job) told to go on; at the second
   the head's pixel PLL is set, if its mode is changing (pll_want) */
static int core_kick(void)
{
    if (put > 4096 - 256) {                         /* go round, for the next time */
        push[put / 4] = 1u << 29;                   /* jump to 0 */
        put = 0;
    }
    __asm__ volatile("lock; addl $0, 0(%%esp)" ::: "memory", "cc");
    wr(CORE_PUT, put);
    int supers = 0;
    for (u32 t = 0; t < 500000; t += 20) {
        u32 e = rd(EVT_CTRL) & 7;
        if (e) {
            wr(EVT_CTRL, e);
            if ((e & 2) && pll_want >= 0 && (rd(SUPER_HEAD((u32)pll_want)) & 0x10000)) {   /* Linux: nv50_disp_super_2_1 */
                pll_put((u32)pll_want, &pll_new);
                pll_want = -1;
            }
            for (u32 h = 0; h < 8; h++) wr(SUPER_HEAD(h), 0);
            wr(SUPER_MAIN, 1u << 31);
            supers++;
        }
        u32 x = rd(CORE_EXCEPTION);
        if (!bad(x) && x >> 31) {
            say("GPU scaling: the card refuses method %04x = %08x (reason %u, code %x)", (x & 0xFFF) << 2, rd(CORE_EXCEPTION + 4), x >> 12 & 7, rd(CORE_EXCEPTION + 8));
            wr(CORE_EXCEPTION, 0x90000000u);
            return -1;
        }
        if (!e && rd(CORE_GET) == put && core_state() == CORE_IDLE) {
            if (supers && !sc_on) say("GPU scaling: %d supervisor steps", supers);
            return 0;
        }
        udelay(20);
    }
    say("GPU scaling: the core channel hangs (state %x, GET %x, PUT %x)", core_state(), rd(CORE_GET), put);
    core_failed = 1;
    return -1;
}
static void update(void) { method(M_INTERLOCK, 0); method(M_WINDOW_INTERLOCK, 0); method(M_UPDATE, 1); }

static int differs(u32 m, int fix)
{
    u32 a = rd(ARMED(m));
    if (bad(a) || rd(ASSEMBLY(m)) == a) return 0;
    if (fix) method(m, a);
    return 1;
}
/* The channel's next state the same as the one on the screen; how many
   methods weren't (fix: pushed) */
static int sync_state(int fix)
{
    int n = 0;
    u32 heads = rd(F->units) & 0xFF;
    n += differs(0x208, fix);
    for (u32 s = 0; s < 8; s++) for (u32 m = 0x300; m < 0x310; m += 4) n += differs(m + 0x20 * s, fix);
    for (u32 w = 0; w < 8; w++) for (u32 m = 0x1000; m < 0x1014; m += 4) n += differs(m + 0x80 * w, fix);
    for (u32 h = 0; h < 8; h++)
        for (unsigned i = 0; (heads >> h & 1) && i < sizeof head_m / sizeof head_m[0]; i++) {
            n += differs(HM(h, head_m[i]), fix);
            if (fix && put > 4096 - 512 && core_kick()) return -1;
        }
    return n;
}

static int core_take(void)
{
    if (core_ours) return 0;
    if (core_failed) return -1;
    u32 st = core_state();
    core_failed = 1;                                /* one try */
    if (!push && !(push = K->page_alloc(4096))) { say("GPU scaling: no memory"); return -1; }
    say("GPU scaling: core channel state %x, control %08x, owner %08x", st, rd(CORE_CTL), rd(DISP_OWNER));
    if (rd(DISP_OWNER) & 2) {                       /* the firmware lets go */
        mask(DISP_OWNER, 1, 0);
        for (int i = 0; i < 10000 && (rd(DISP_OWNER) & 2); i++) udelay(100);
        if (rd(DISP_OWNER) & 2) { say("GPU scaling: the firmware keeps the display"); return -1; }
    }
    uint64_t pa = (uint64_t)(size_t)push;
    wr(EVT_CTRL, rd(EVT_CTRL) & 7);
    wr(CORE_PUSH_LO, (u32)(pa >> 8) | 3);
    wr(CORE_PUSH_HI, 0);
    wr(CORE_PUSH_VALID, 1);
    wr(CORE_PUSH_LIMIT, 0x40);
    mask(CORE_CTL, 0x10, 0x10);
    wr(CORE_PUT, 0);
    wr(CORE_CTL, 0x13);
    if (core_idle(2000000)) { say("GPU scaling: the core channel doesn't start (state %x)", core_state()); return -1; }
    put = rd(CORE_GET) & 0xFFC;                     /* it goes on from here (0) */
    if (put) wr(CORE_PUT, put);
    core_failed = 0;
    int n = sync_state(1);
    if (n < 0 || (n && core_kick())) { core_failed = 1; return -1; }
    int left = sync_state(0);
    u32 heads = rd(F->units) & 0xFF, off = 0;       /* what an update must not change: the outputs, the timings, the windows' heads */
    for (u32 s = 0; s < 8; s++) if (differs(0x300 + 0x20 * s, 0)) off = 0x300 + 0x20 * s;
    for (u32 w = 0; w < 8; w++) if (differs(0x1000 + 0x80 * w, 0)) off = 0x1000 + 0x80 * w;
    for (u32 h = 0; h < 8; h++)
        for (u32 m = 0x2064; (heads >> h & 1) && m <= 0x2070; m += 4) if (differs(HM(h, m), 0)) off = HM(h, m);
    if (off) {
        say("GPU scaling: method %04x is %08x, not %08x as on the screen: left alone", off, rd(ASSEMBLY(off)), rd(ARMED(off)));
        core_failed = 1;
        return -1;
    }
    say("GPU scaling: core channel taken (%d methods set as they were, %d still differ)", n, left);
    core_ours = 1;
    return 0;
}

static int head_moves(int h)
{
    u32 l = rd(HEAD_VLINE(h)) & 0xFFFF;
    for (int i = 0; i < 2000; i++) { udelay(10); if ((rd(HEAD_VLINE(h)) & 0xFFFF) != l) return 1; }
    return 0;
}
static int view_set(void)
{
    update();
    return core_kick();
}
static int armed(int h, u32 m, u32 v)
{
    for (int i = 0; i < 2000; i++) { if (rd(ARMED(HM((u32)h, m))) == v) return 1; udelay(100); }
    return 0;
}

/* --------------------------------------------- the monitor's own modes */
/* VMMOD nvhdmi modes: the head's timings, sync polarities and pixel clock
   changed to a mode the monitor lists for the picture (modes.h), in the same
   update as its viewports. Linux: headc37d_mode, headc37d_or; the clock as
   gv100_disp_super does. What Linux does and this doesn't: the VBIOS's
   scripts for the output at the supervisors (IED); the port keeps the drive
   the firmware gave it for its faster clock. So only an HDMI/DVI port
   below 340 MHz, one screen, never a faster clock, and only if the PLL's
   registers and the VBIOS's limits give the clock the head says it has. */
static const u16 time_m[] = { 0x2004, 0x200C, 0x2028, 0x2064, 0x2068, 0x206C, 0x2070 };    /* output, clock, its bound, raster size, sync end, blank end, start */
#define NTIME ((int)(sizeof time_m / sizeof time_m[0]))
static volatile int want_modes, ask_anew, busy;
static int modes_failed;
static struct vmode modes[VM_MAX];
static int nmodes, mhead = -1, mcur = -1;           /* the head they are for; the mode it is in, -1: the firmware's */
static struct link *mlink;
static struct { u32 t[NTIME], khz; struct coef pll; struct mode m; u32 avi[5]; } nat;   /* the firmware's */

static int modes_ready(int h)
{
    if (mhead == h) return 1;
    const char *no = 0;
    struct link *l = 0;
    int n = 0;
    for (int i = 0; i < nlinks; i++) if (links[i].head == h) l = &links[i];
    for (int i = 0; i < NTIME; i++) nat.t[i] = rd(ARMED(HM((u32)h, time_m[i])));
    nat.khz = (nat.t[1] & 0x7FFFFFFF) / 1000;
    if (!l || h > 3) no = "only HDMI ports change modes";
    else if (nat.khz > 340000) no = "the port is past 340 MHz";
    else if ((nat.t[0] >> 4 & 15) != 4) no = "the port has deep color on";
    else if (chip < 0x160) no = "not on this chip";
    else {
        pll_get((u32)h, &nat.pll);
        u32 k = pll_khz(&vpll[h], &nat.pll), d = k > nat.khz ? k - nat.khz : nat.khz - k;
        say("modes: head %d's PLL: M %u N %u P %u fN %04x, reference %u: %u kHz; the head: %u", h, nat.pll.m, nat.pll.n, nat.pll.p, nat.pll.fn, vpll[h].ref, k, nat.khz);
        if (!k || d > nat.khz / 200) no = "the pixel PLL isn't understood";
    }
    if (!no) {
        int shared = 0xFF;
        for (int i = 0; i < noutps; i++) if (outps[i].port == l->port) shared = outps[i].shared;
        if (l->port < 0 || !(n = read_edid(l->port, shared))) no = "no EDID from the monitor";
    }
    if (no) { say("modes: head %d: %s", h, no); modes_failed = 1; return 0; }
    struct coef c;
    int all = vm_from_edid(edid, n, modes);
    nmodes = 0;
    for (int i = 0; i < all; i++) if (!pll_calc(&vpll[h], modes[i].clock, &c)) modes[nmodes++] = modes[i];
    nat.m = l->m;
    for (u32 i = 0; i < 5; i++) nat.avi[i] = rd(AVI(h) + 8 + 4 * i);
    mhead = h; mlink = l; mcur = -1;
    say("modes: the monitor lists %d it knows", nmodes);
    for (int i = 0; i < nmodes; i++)
        printf("nvhdmi: mode %ux%u@%u, %u kHz%s\n", modes[i].hdisp, modes[i].vdisp, vm_hz(&modes[i]), modes[i].clock, modes[i].clock > nat.khz ? " (too fast)" : "");
    return 1;
}
/* The timings of modes[i] (-1: the firmware's) pushed; the update is the
   caller's, then mode_done */
static void mode_push(int i)
{
    u32 h = (u32)mhead, t[NTIME];
    memcpy(t, nat.t, sizeof t);
    pll_new = nat.pll;
    if (i >= 0) {
        const struct vmode *m = &modes[i];
        pll_calc(&vpll[h], m->clock, &pll_new);
        u32 hs = m->hse - m->hss - 1u, vs = m->vse - m->vss - 1u;
        t[0] = (t[0] & ~0xCu) | (m->phsync ? 0 : 4) | (m->pvsync ? 0 : 8);
        t[1] = t[2] = m->clock * 1000;
        t[3] = (u32)m->vtot << 16 | m->htot;
        t[4] = vs << 16 | hs;
        t[5] = (vs + m->vtot - m->vse) << 16 | (hs + m->htot - m->hse);
        t[6] = (m->vtot - (m->vss - m->vdisp) - 1u) << 16 | (m->htot - (m->hss - m->hdisp) - 1u);
    }
    for (int k = 0; k < NTIME; k++) method(HM(h, time_m[k]), t[k]);
    pll_want = mhead;
}
/* The packets for the mode that is on now (audio clock and ELD go on) */
static void mode_done(int i)
{
    struct link *l = mlink;
    mcur = i;
    if (pll_want >= 0) {                            /* no supervisor came for it: a mode refused half way, taken back */
        struct coef c;
        pll_get((u32)mhead, &c);
        if (i < 0 && memcmp(&c, &pll_new, sizeof c)) pll_put((u32)mhead, &pll_new);
        else if (i >= 0) say("modes: head %d: the card didn't ask for a new clock", mhead);
    }
    pll_want = -1;
    if (i >= 0) {
        l->m.clock = modes[i].clock; l->m.hdisp = modes[i].hdisp; l->m.htot = modes[i].htot;
        l->m.vdisp = modes[i].vdisp; l->m.vtot = modes[i].vtot; l->m.vic = modes[i].vic;
    } else l->m = nat.m;
    l->own = i >= 0;
    if (l->on || l->fw_hdmi) {
        hdmi_mode(l);
        if (i < 0 && l->fw_avi) {                   /* the firmware's own InfoFrame again */
            mask(AVI(l->head), 1, 0);
            for (u32 k = 0; k < 5; k++) wr(AVI(l->head) + 8 + 4 * k, nat.avi[k]);
            mask(AVI(l->head), 1, 1);
        }
    }
    say("modes: head %d: %ux%u@%u, %u kHz%s", l->head, l->m.hdisp, l->m.vdisp, refresh(&l->m), l->m.clock, i < 0 ? " (the firmware's)" : "");
}

static int scale_off(void)
{
    int e = 0, back = mcur >= 0;
    if (back) mode_push(-1);
    for (int i = 0; i < nsc; i++) for (int k = 0; k < NVIEW; k++) method(HM((u32)schead[i].head, view_m[k]), schead[i].was[k]);
    if (nsc && !core_failed) e = view_set();
    if (back) mode_done(-1);
    if (sc_on) say("GPU scaling off");
    sc_on = nsc = 0;
    return e;
}

/* The heads on, showing vmdos's framebuffer: all of it, one to one or
   through the firmware's own scaling */
static int find_heads(const struct vmd_screen *now)
{
    u32 on = 0;
    nsc = 0;
    for (int s = 0; s < 8; s++) { u32 c = rd(SOR_CTL(s)); if (!bad(c)) on |= c & 0xFF; }
    on &= rd(F->units);
    for (int h = 0; h < 8 && nsc < 4; h++) {
        if (!(on >> h & 1)) continue;
        u32 in = rd(ARMED(HM((u32)h, M_SIZE_IN))), out = rd(ARMED(HM((u32)h, M_SIZE_OUT))), adj = rd(ARMED(HM((u32)h, M_POINT_OUT)));
        u32 be = rd(HEAD(h, F->h_blanke)), bs = rd(HEAD(h, F->h_blanks));
        u32 w = (bs & 0x7FFF) - (be & 0x7FFF), hh = (bs >> 16 & 0x7FFF) - (be >> 16 & 0x7FFF);
        if ((in & 0x7FFF) != now->w || (in >> 16 & 0x7FFF) != now->h) {
            say("GPU scaling: head %d shows %ux%u, not vmdos's %ux%u", h, in & 0x7FFF, in >> 16 & 0x7FFF, now->w, now->h);
            continue;
        }
        schead[nsc].head = h; schead[nsc].w = w; schead[nsc].h = hh;
        u32 bw = out & 0x7FFF, bh = out >> 16 & 0x7FFF;
        schead[nsc].bw = bw; schead[nsc].bh = bh;
        schead[nsc].bx = (w - bw) / 2 + (u32)(int)(int16_t)adj;
        schead[nsc].by = (hh - bh) / 2 + (u32)(int)(int16_t)(adj >> 16);
        if (bw < now->w || bh < now->h || bw > w || bh > hh) continue;
        for (int k = 0; k < NVIEW; k++) schead[nsc].was[k] = rd(ARMED(HM((u32)h, view_m[k])));
        nsc++;
    }
    return nsc;
}

/* Is that framebuffer this card's? In BAR 1, near its start */
static int our_screen(const struct vmd_screen *s)
{
    u32 lo = K->pci_read(&gpu, 0x14);
    uint64_t bar = lo & ~15u;
    if ((lo & 6) == 4) bar |= (uint64_t)K->pci_read(&gpu, 0x18) << 32;
    return bar && s->phys >= bar && s->phys - bar < 256u << 20;
}

static int scaler_show(u32 sx, u32 sy, u32 sw, u32 sh, u32 dx, u32 dy, u32 dw, u32 dh)
{
    struct vmd_screen now;
    if (sx == dx && sy == dy && sw == dw && sh == dh) { if (sc_on) scale_off(); return 0; }   /* back to normal */
    if (K->video_screen(&now, 0) || !our_screen(&now)) return -1;
    if (sw < 64 || sh < 64 || sx + sw > now.w || sy + sh > now.h || dw < sw || dh < sh || dx + dw > now.w || dy + dh > now.h) return -1;
    if (busy) return -1;                            /* (asked again when it's done) */
    if (core_failed) { no("failed before, see VMMOD NVHDMI"); return -1; }
    int was = sc_on;
    if (!sc_on) {
        full_w = now.w; full_h = now.h;
        if (!find_heads(&now)) { no("no output matches this screen"); return -1; }
        if (core_take()) { nsc = 0; no("can't take the display channel"); return -1; }
    }
    u32 in = sh << 16 | sw, box[4];
    int want = -1, change;                          /* the mode for it */
    if (ask_anew && mcur < 0) { ask_anew = modes_failed = 0; mhead = -1; }
    if (want_modes && !modes_failed && nsc == 1 && schead[0].bw == schead[0].w && schead[0].bh == schead[0].h && modes_ready(schead[0].head))
        want = vm_pick(modes, nmodes, nat.khz, sw, sh, schead[0].w, schead[0].h, dw * schead[0].w / full_w, dh * schead[0].h / full_h, box);
    change = want != mcur;
again:
    if (change) mode_push(want);
    for (int i = 0; i < nsc; i++) {
        u32 h = (u32)schead[i].head;
        u32 w = (dw * schead[i].bw / full_w) & ~1u, hh = (dh * schead[i].bh / full_h) & ~1u;
        u32 x = schead[i].bx + dx * schead[i].bw / full_w, y = schead[i].by + dy * schead[i].bh / full_h;
        int ax = (int)x - (int)((schead[i].w - w) / 2), ay = (int)y - (int)((schead[i].h - hh) / 2);
        if (want >= 0) { w = box[2]; hh = box[3]; ax = ay = 0; }    /* in the middle of the mode */
        u32 b = schead[i].was[1] | 1u << 8;
        if (chip >= 0x160) b = (b & ~0x7000u) | 1u << 12;
        method(HM(h, M_SCALER), 0x11);
        method(HM(h, M_BOUNDS), b);
        method(HM(h, M_POINT_IN), sy << 16 | sx);
        method(HM(h, M_SIZE_IN), in);
        method(HM(h, M_SIZE_OUT), hh << 16 | w);
        method(HM(h, M_POINT_OUT), ((u32)ay & 0xFFFF) << 16 | ((u32)ax & 0xFFFF));
    }
    int e = view_set();
    if (change) {
        mode_done(want);
        if (!e && want >= 0 && !armed(mhead, 0x2064, (u32)modes[want].vtot << 16 | modes[want].htot)) e = -1;
        mdelay(50);                                 /* the PLL and the raster start over */
    }
    for (int i = 0; i < nsc && !e; i++) {
        if (!armed(schead[i].head, M_SIZE_IN, in)) { say("GPU scaling: head %d didn't take it", schead[i].head); e = -1; }
        else if (!head_moves(schead[i].head)) { say("GPU scaling: head %d stopped", schead[i].head); e = -1; }
    }
    if (e && want >= 0 && !core_failed) {           /* the scaler alone, in the firmware's mode */
        say("modes: %ux%u didn't work: the firmware's mode from now on (VMMOD nvhdmi modes tries again)", modes[want].hdisp, modes[want].vdisp);
        modes_failed = 1;
        want = -1; change = 1;
        goto again;
    }
    if (e) {
        no("the card didn't take it");
        scale_off();
        core_failed = 1;                            /* not again */
        return -1;
    }
    if (!was) say("GPU scaling on: %ux%u -> %ux%u at %u,%u (head %d%s)", sw, sh, dw, dh, dx, dy, schead[0].head, nsc > 1 ? " and others" : "");
    sc_on = 1;
    return 0;
}
static const struct vmd_scaler scaler = { "nvhdmi (NVIDIA)", scaler_show };

/* ----------------------------------------------------- the commands */
static int scales(void) { return chip >= 0x140 && chip < 0x180 && KAPI_HAS(video_screen); }
/* The links looked at anew with the heads in the firmware's mode: vmdos is
   asked to lay out again, before (busy: not yet) and after */
static void links_busy(int b)
{
    if (!scales()) return;
    if (b) busy = ask_anew = 1; else busy = 0;
    K->video_scaler(&scaler);
}
static int control(int op, void *vbuf, unsigned len)
{
    char *buf = vbuf;
    if (op == VMD_CTL_STATUS) {
        int on = 0;
        for (int i = 0; i < nlinks; i++) on += links[i].on;
        int n = snprintf(buf, len, "nvhdmi: NVIDIA %04x (%s, chip %03x), HDMI sound %s\r\n", gpu_dev, F->name, chip, on ? "on" : "off");
        if (want_modes && n < (int)len) n += snprintf(buf + n, len - n, "modes: %s\r\n", modes_failed ? "given up, see below (VMMOD nvhdmi modes tries again)" : mcur >= 0 ? "the monitor is in one of its own" : "on");
        for (const char *s = logbuf; *s && n + 3 < (int)len; s++) {
            if (*s == '\n') buf[n++] = '\r';
            buf[n++] = *s;
        }
        buf[n < (int)len ? n : (int)len - 1] = 0;
        return 0;
    }
    if (op == VMD_CTL_SCAN) { snprintf(buf, len, "nvhdmi: nothing to scan (VMMOD nvhdmi on | off | modes | regs | planes)"); return 0; }
    char cmd[128];
    strncpy(cmd, buf, sizeof cmd - 1);
    cmd[sizeof cmd - 1] = 0;
    for (char *c = cmd; *c; c++) *c = (char)tolower(*c);           /* DOS users type in capitals */
    if (!strncmp(cmd, "modes", 5)) {
        if (!scales() || chip < 0x160) { snprintf(buf, len, "nvhdmi: only for GTX 16, RTX 20 and RTX 30"); return 1; }
        want_modes = !strstr(cmd, "off");
        ask_anew = 1;
        K->video_scaler(&scaler);                   /* (the firmware's mode first) */
        snprintf(buf, len, want_modes ? "nvhdmi: the monitor's own modes, with GPU scaling (Ctrl+Shift+F8 or scale=gpu)" : "nvhdmi: the firmware's mode for everything");
        return 0;
    }
    if (!strncmp(cmd, "off", 3)) {
        links_busy(1);
        hdmi_off();
        links_busy(0);
        snprintf(buf, len, "nvhdmi: HDMI sound off");
        return 0;
    }
    if (!strncmp(cmd, "planes", 6)) {               /* the heads' viewports, the core channel */
        if (chip < 0x140) { snprintf(buf, len, "nvhdmi: only for GTX 16, RTX 20 and later"); return 0; }
        int n = snprintf(buf, len, "core: state %x control %08x push %08x %08x PUT %x GET %x owner %08x events %08x exception %08x",
                         core_state(), rd(CORE_CTL), rd(CORE_PUSH_HI), rd(CORE_PUSH_LO), rd(CORE_PUT), rd(CORE_GET), rd(DISP_OWNER), rd(EVT_CTRL), rd(CORE_EXCEPTION));
        for (u32 h = 0; h < 4 && n < (int)len; h++) {
            if (!(rd(F->units) >> h & 1)) continue;
            n += snprintf(buf + n, len - n, "\r\nhead %u line %u; armed/next: ", h, rd(HEAD_VLINE(h)) & 0xFFFF);
            for (int k = 0; k < NVIEW && n < (int)len; k++)
                n += snprintf(buf + n, len - n, " %04x=%x/%x", view_m[k], rd(ARMED(HM(h, view_m[k]))), rd(ASSEMBLY(HM(h, view_m[k]))));
        }
        return 0;
    }
    if (!strncmp(cmd, "report", 6)) {               /* everything into the kernel log: DMESG > file */
        static char t[2048];
        strcpy(t, "regs"); control(VMD_CTL_SET, t, sizeof t); log_text(t);
        strcpy(t, "planes"); control(VMD_CTL_SET, t, sizeof t); log_text(t);
        snprintf(buf, len, "nvhdmi: the registers are in the log now (DMESG > C:\\LOG.TXT keeps it)");
        return 0;
    }
    if (!strncmp(cmd, "regs", 4)) {
        int n = snprintf(buf, len, "BOOT_0 %08x units %08x HDA_SORS %08x PCI_HDA %08x\r\nSOR", rd(PMC_BOOT_0), rd(F->units), rd(HDA_SORS), rd(PCI_HDA));
        for (int s = 0; s < 8 && n < (int)len; s++) n += snprintf(buf + n, len - n, " %08x", rd(SOR_CTL(s)));
        for (int i = 0; i < nlinks && n < (int)len; i++) {
            int s = links[i].sor, h = links[i].head;
            n += snprintf(buf + n, len - n, "\r\nSOR %d head %d: total %08x blank %08x %08x hz %u\r\n"
                          "  HDMI_CTRL %08x (was %08x) GCP %08x %08x AVI %08x %08x %08x %08x\r\n  ACR %08x HDA %08x entry %08x",
                          s, h, rd(HEAD(h, F->h_total)), rd(HEAD(h, F->h_blanke)), rd(HEAD(h, F->h_blanks)), rd(HEAD(h, F->h_hz)),
                          rd(HDMI_CTRL(h)), links[i].fw_ctrl, rd(GCP(h)), rd(GCP_DATA(h)), rd(AVI(h)), rd(AVI(h) + 8), rd(AVI(h) + 12),
                          rd(AVI(h) + 16), F->acr ? rd(ACR(h)) : 0, rd(HDA_CTL(s, h)), rd(HDA_ENTRY(h)));
        }
        return 0;
    }
    for (const char *a = cmd; *a; ) {
        while (*a == ' ') a++;
        if (!strncmp(a, "port=", 5)) {
            want_port = isdigit(a[5]) ? (int)strtoul(a + 5, 0, 10) : -1;
            if (want_port >= DDC_PORTS) want_port = -1;
        } else if (!strncmp(a, "force", 5)) {
            want_force = 1;
        } else if (!strncmp(a, "auto", 4)) {
            want_port = -1; want_force = 0;
        }
        while (*a && *a != ' ') a++;
    }
    links_busy(1);
    int e = hdmi_on();
    links_busy(0);
    snprintf(buf, len, "nvhdmi: %s (VMMOD nvhdmi shows the steps)", e ? "no HDMI sound" : "HDMI sound on");
    return e ? 1 : 0;
}

/* ---------------------------------------------------------------- init */
/* Card d, if it's one of these: its registers mapped, F and chip set */
static int open_card(const struct vmd_pci *d, u32 id)
{
    gpu = *d;
    gpu_dev = (u16)(id >> 16);
    K->pci_write(&gpu, 0x04, (K->pci_read(&gpu, 0x04) & 0xFFFF) | 0x06);   /* memory, bus master */
    mmio = (volatile u8 *)K->map_bar(&gpu, 0, 8 << 20);
    if (!mmio) { say("%04x at %02x:%02x.%x: can't map its registers", gpu_dev, d->bus, d->dev, d->fn); return -1; }
    u32 boot = rd(PMC_BOOT_0);
    chip = (u16)((boot >> 20) & 0x1FF);
    F = 0;
    for (unsigned i = 0; i < sizeof families / sizeof families[0]; i++)
        if (!bad(boot) && chip >= families[i].first && chip <= families[i].last) F = &families[i];
    if (!F) { say("NVIDIA %04x at %02x:%02x.%x: chip %03x (%08x) isn't supported", gpu_dev, d->bus, d->dev, d->fn, chip, boot); return -1; }
    say("NVIDIA %04x at %02x:%02x.%x: chip %03x, %s", gpu_dev, d->bus, d->dev, d->fn, chip, F->name);
    return 0;
}

static int nv_init(const struct vmd_kapi *k)
{
    if (vmdlib_init(k, 64 << 10)) return 1;
    struct vmd_pci best = { 0, 0, 0 };
    u32 best_id = 0;
    for (int bus = 0; bus < 256; bus++)             /* the first card with an HDMI output lit, else the first */
        for (int dev = 0; dev < 32; dev++) {
            struct vmd_pci d = { (u8)bus, (u8)dev, 0 };
            u32 id = K->pci_read(&d, 0);
            if ((id & 0xFFFF) != 0x10DE || (K->pci_read(&d, 8) >> 24) != 0x03) continue;
            if (open_card(&d, id)) continue;
            find_links();
            if (!best_id || nlinks) { best = d; best_id = id; }
            if (nlinks) goto found;
        }
found:
    if (!best_id) { printf("nvhdmi: no NVIDIA card it knows\n"); vmdlib_exit(); return VMD_ERR_NODEV; }
    loglen = 0; logbuf[0] = 0;                      /* only the card taken, in VMMOD's text */
    if (open_card(&best, best_id)) { vmdlib_exit(); return 2; }
    if (KAPI_HAS(set_control)) K->set_control(control);
    if (hdmi_on()) say("no HDMI sound now; VMMOD nvhdmi on [port=N] [force] tries again");
    if (scales()) K->video_scaler(&scaler);   /* scale=gpu */
    return 0;                                       /* loaded either way: it can try again */
}

const struct vmd_module vmd_module = { VMD_MAGIC, VMD_ABI, "nvhdmi", "NVIDIA HDMI: the firmware's picture, and its sound", 0, nv_init };
