/* BSWHDMI.VMD: the HDMI port of Intel Braswell / Cherry Trail graphics (HD
   Graphics 400/405, Atom x5/x7: 8086:22B0-22B3, "Cherryview"; the host
   bridge beside it is 8086:2280, revision 35 on the D1 chips), with its
   sound and the chip's scaler.

   Not Haswell's display (hswhdmi) but the Atoms' own: three pipes, a PLL
   each in a PHY reached over a sideband (IOSF), HDMI on ports B, C and D,
   one panel fitter for all the pipes. From Linux's i915 (v4.19:
   intel_display.c valleyview_crtc_enable, chv_*_pll; intel_dpio_phy.c;
   intel_hdmi.c chv_hdmi_*; intel_audio.c ilk_audio_codec_*;
   intel_runtime_pm.c chv_*; intel_pm.c vlv_*; intel_sprite.c;
   intel_panel.c intel_gmch_panel_fitting).

     lit by the firmware   (a mini PC, a stick, a laptop with its lid closed)
                the picture is kept; the monitor's ELD is written and the
                port's audio turned on. A port lit in DVI mode is restarted
                in HDMI mode (a short black), which sound needs
     not lit    (a laptop: the firmware lights only the panel) a second pipe
                shows the panel's surface on the HDMI port, in the monitor's
                mode, through the panel fitter if the sizes differ
     sound      the HDMI codec (8086:2883) is on the PC's one HD Audio
                controller (8086:2284, 00:1B.0): vmdos looks at it again
                (vmd_kapi.audio_rescan). No quirks needed: its link clock
                isn't the display's, as Haswell's is
     scaling    (vmd_kapi.video_scaler: scale=gpu, Ctrl+Shift+F8) the fitter
                stretches the whole pipe to the whole screen, and can't place
                a picture in it. So the pipe gets a source with the box's
                margins around the picture, in the picture's pixels, and the
                picture is shown on the pipe's sprite plane, which can be
                anywhere on it; the rest is the pipe's black

   VMMOD LOAD bswhdmi       load it: sound on the lit HDMI port, or light one
   VMMOD bswhdmi            what it found, did and the steps' log
   VMMOD bswhdmi on [port=b|c|d] [mode=1280x720[@60]] [dvi] [noaudio] [auto]
   VMMOD bswhdmi off        sound off; HDMI off if this lit it
   VMMOD bswhdmi res        the monitor's resolutions; res 1280x720[@60]: that
                            one, and vmdos draws at that size (DESK's Settings
                            has them too)
   VMMOD bswhdmi regs       the registers it set, as they read now
   VMMOD bswhdmi on maxscale=200   GPU scaling stretches up to 2x (800)

   There is one fitter: with HDMI beside the panel, vmdos scales (VMMOD
   bswhdmi off gives the panel GPU scaling). DisplayPort monitors aren't
   driven here (an HDMI adapter on a DP++ port is).

   The registers are Linux's (tests/bswhdmi checks them against
   i915_reg.h's); not yet tried on a real one. Every step goes to the
   kernel log (DMESG). */
#include "../vmdlib.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

/* ------------------------------------------------------------ registers */
#define V                       0x180000u           /* VLV_DISPLAY_BASE */
static const u16 pipe_off[3] = { 0, 0x1000, 0x4000 };   /* pipe C isn't where one would think */
static const u16 tr_off[3]   = { 0, 0x1000, 0x3000 };
#define PI(p, a)                (V + (a) + pipe_off[p])
#define TR(p, a)                (V + (a) + tr_off[p])

/* the sideband: PLLs and PHYs (DPIO), the power unit (Punit), clocks (CCK) */
#define IOSF_DOORBELL           (V + 0x2100)
#define  IOSF_BUSY              (1u << 0)
#define IOSF_DATA               (V + 0x2104)
#define IOSF_ADDR               (V + 0x2108)
#define  SB_PUNIT               0x04
#define  SB_CCK                 0x14
#define  SB_DPIO_PHY(phy)       ((phy) ? 0x12u : 0x1Au)   /* PHY 0: ports B, C; PHY 1: port D */
#define  SB_MRD                 0x00                /* DPIO */
#define  SB_MWR                 0x01
#define  SB_CRRD                0x06                /* Punit, CCK */
#define  SB_CRWR                0x07

#define PUNIT_DSPFREQ           0x36
#define  DSP_MAXFIFO_PM5        (1u << 6)
#define  DP_SSS_MASK_A          (3u << 16)          /* 0: pipe A's well (all the display's) on */
#define  DP_SSC_MASK_A          (3u << 0)
#define PUNIT_PWRGT_CTRL        0x60
#define PUNIT_PWRGT_STATUS      0x61
#define  PWRGT_CMN(phy)         ((phy) ? 3u << 24 : 3u << 10)   /* 0: on */
#define PUNIT_DDR_SETUP2        0x139
#define  DDR_HIGH               (1u << 0)
#define  DDR_LOW                (1u << 1)
#define  DDR_REQ_ACK            (1u << 8)
#define CCK_FUSE                0x08
#define CCK_CDCLK               0x6B

/* PLLs */
static const u16 dpll_off[3]    = { 0x6014, 0x6018, 0x6030 };
static const u16 dpll_md_off[3] = { 0x601C, 0x6020, 0x603C };
#define DPLL(p)                 (V + dpll_off[p])
#define DPLL_MD(p)              (V + dpll_md_off[p])
#define  DPLL_VCO               (1u << 31)
#define  DPLL_REF_EN            (1u << 29)
#define  DPLL_VGA_DIS           (1u << 28)
#define  DPLL_LOCK              (1u << 15)
#define  DPLL_CRI_CLK           (1u << 14)
#define  DPLL_SSC_REF           (1u << 13)
#define DPIO_PHY_STATUS         (V + 0x6240)        /* port D's lanes ready (0); B, C: DPLL(A) */
#define PHY_CONTROL             (V + 0x60100)       /* never read it: that can corrupt it (Linux) */
#define  PHY_DEASSERT(phy)      (1u << (phy))
#define  PHY_OVRD_EN(phy, ch)   (1u << (2 * (phy) + (ch) + 27))
#define  PHY_OVRD(m, phy, ch)   ((u32)(m) << (8 * (phy) + 4 * (ch) + 11))
#define  PHY_INITIAL            (0x05000000u | 0x1Cu | 0xE0u | 0x700u)   /* LDO delays 600 ns, channels in deep PSR */
#define PHY_STATUS              (V + 0x60104)
#define  PHY_GOOD(phy)          (1u << (31 - (phy)))
#define CBR1                    (V + 0x70400)
#define CBR4                    (V + 0x70450)
#define  CBR_DPLLBMD(p)         (1u << (7 + (p) * 11))
#define MI_ARB                  (V + 0x6504)
#define  MI_ARB_NO_TRICKLE      (1u << 2)
#define GMBUSFREQ               (V + 0x6510)

/* the PHY's registers, on the sideband (channel 0 or 1) */
#define PCS01(ch, dw)           (((ch) ? 0x2600u : 0x0200u) + 4u * (dw))
#define PCS23(ch, dw)           (((ch) ? 0x2800u : 0x0400u) + 4u * (dw))
#define TX(ch, lane, dw)        (((ch) ? 0x2400u : 0u) + 0x200u * (lane) + 0x80u + 4u * (dw))
#define PLLDW(ch, dw)           (((ch) ? 0x8180u : 0x8000u) + 4u * (dw))
#define CMN_DW13(ch)            ((ch) ? 0x8080u : 0x8134u)
#define CMN_DW14(ch)            ((ch) ? 0x8084u : 0x8138u)
#define  AFC_RECAL              (1u << 14)
#define  DCLKP_EN               (1u << 13)
#define CMN_DW19(ch)            ((ch) ? 0x8098u : 0x814Cu)
#define CMN_DW5_CH0             0x8114
#define CMN_DW1_CH1             0x8084
#define CMN_DW6_CH1             0x8098
#define CMN_DW28                0x8170
#define CMN_DW30                0x8178
#define  FRAC_DIV_EN            (1u << 16)

/* transcoder (TR) and pipe (PI) */
#define HTOTAL                  0x60000
#define HBLANK                  0x60004
#define HSYNC                   0x60008
#define VTOTAL                  0x6000C
#define VBLANK                  0x60010
#define VSYNC                   0x60014
#define PIPESRC                 0x6001C
#define BCLRPAT                 0x60020
#define VSYNCSHIFT              0x60028
#define CHV_BLEND_B             (V + 0x61A00)
#define CHV_CANVAS_B            (V + 0x61A04)
#define PRIMPOS_B               (V + 0x61A08)
#define PRIMSIZE_B              (V + 0x61A0C)
#define PRIMALPHA_B             (V + 0x61A10)
#define PIPEDSL                 0x70000
#define PIPECONF                0x70008
#define  PIPE_ENABLE            (1u << 31)
#define  PIPE_ACTIVE            (1u << 30)          /* read; written, it is "double wide" */
#define  PIPE_INTERLACE         (7u << 21)
#define PIPESTAT                0x70024
#define  PIPE_UNDERRUN          (1u << 31)
#define FRMCOUNT                0x70040
#define DSPCNTR                 0x70180
#define  DSP_ENABLE             (1u << 31)
#define  DSP_GAMMA              (1u << 30)
#define  DSP_FORMAT_MASK        (0xFu << 26)
#define  DSP_FORMAT(v)          (((v) >> 26) & 0xF)
#define  DSP_ROTATE             (1u << 15)
#define  DSP_TILED              (1u << 10)
#define DSPLINOFF               0x70184
#define DSPSTRIDE               0x70188
#define DSPSURF                 0x7019C
#define DSPTILEOFF              0x701A4
static const u8 cur_off[3] = { 0x80, 0xC0, 0xE0 };
#define CURCNTR(p)              (V + 0x70000 + cur_off[p])
/* the pipe's first sprite plane; its control has the plane's own layout */
#define SP(p, a)                (V + 0x72100 + 0x200u * (p) + (a))
#define SPCNTR                  0x80
#define SPLINOFF                0x84
#define SPSTRIDE                0x88
#define SPPOS                   0x8C
#define SPSIZE                  0x90
#define SPSURF                  0x9C
#define SPTILEOFF               0xA4
#define SPCONSTALPHA            0xA8
#define SPCLRC0                 0xD0
#define SPCLRC1                 0xD4

#define PFIT_CONTROL            (V + 0x61230)
#define  PFIT_ENABLE            (1u << 31)
#define  PFIT_PIPE(p)           ((u32)(p) << 29)
#define  PFIT_PIPE_OF(v)        (((v) >> 29) & 3)
#define  PFIT_MODE_OF(v)        (((v) >> 26) & 7)
#define  PFIT_AUTO              (0u << 26)          /* the whole pipe to the whole screen */
#define  PFIT_PILLAR            (2u << 26)          /* its shape kept, bars at the sides */
#define  PFIT_LETTER            (3u << 26)          /* ... above and below */
#define PFIT_RATIOS             (V + 0x61234)

/* the planes' FIFOs and watermarks */
#define DSPARB                  (V + 0x70030)
#define DSPARB2                 (V + 0x70060)
#define DSPARB3                 (V + 0x7006C)
#define DSPFW1                  (V + 0x70034)
#define DSPFW2                  (V + 0x70038)
#define DSPFW7                  (V + 0x700B4)
#define DSPFW8                  (V + 0x700B8)
#define DSPFW9                  (V + 0x7007C)
#define DSPHOWM                 (V + 0x70064)
#define DDL(p)                  (V + 0x70050 + 4u * (p))
#define FW_SELF                 (V + 0x6500)
#define  FW_CSPWRDWN            (1u << 15)
#define FIFO                    511u

/* the ports (B, C, D = 1, 2, 3) */
static const u32 hdmi_off_[4] = { 0, 0x61140, 0x61160, 0x6116C };
static const u32 dp_off_[4]   = { 0, 0x64100, 0x64200, 0x64300 };
#define HDMI_PORT(port)         (V + hdmi_off_[port])
#define  PORT_ENABLE            (1u << 31)
#define  PORT_PIPE(p)           ((u32)(p) << 24)
#define  PORT_PIPE_OF(v)        (((v) >> 24) & 3)
#define  PORT_ENC_HDMI          (2u << 10)          /* TMDS */
#define  PORT_LIMITED           (1u << 8)
#define  PORT_HDMI_MODE         (1u << 9)           /* else DVI: no InfoFrames, no sound */
#define  PORT_AUDIO             (1u << 6)
#define  PORT_PVSYNC            (1u << 4)
#define  PORT_PHSYNC            (1u << 3)
#define DP_PORT(port)           (V + dp_off_[port])
#define  DP_PIPE_OF(v)          (((v) >> 16) & 3)

static const u32 dip_ctl_off[3]  = { 0x60200, 0x61170, 0x611F0 };
static const u32 dip_data_off[3] = { 0x60208, 0x61174, 0x611F4 };
static const u32 dip_gcp_off[3]  = { 0x60210, 0x61178, 0x611F8 };
#define DIP_CTL(p)              (V + dip_ctl_off[p])
#define DIP_DATA(p)             (V + dip_data_off[p])
#define DIP_GCP(p)              (V + dip_gcp_off[p])
#define  DIP_ENABLE             (1u << 31)
#define  DIP_PORT(port)         ((u32)(port) << 29)
#define  DIP_PORT_MASK          (3u << 29)
#define  DIP_EN_AVI             (1u << 21)
#define  DIP_EN_ALL             (0x1Fu << 21)       /* AVI, vendor, gamut, SPD, GCP */
#define  DIP_SELECT_MASK        (3u << 19)          /* 0: AVI */
#define  DIP_FREQ_MASK          (3u << 16)
#define  DIP_FREQ_VSYNC         (1u << 16)

/* audio: per pipe, "ELD valid" per port */
#define AUD_CFG(p)              (V + 0x62000 + 0x100u * (p))
#define  AUD_N_VALUE_INDEX      (1u << 29)
#define  AUD_N_PROG_ENABLE      (1u << 28)
#define  AUD_PIXCLK_MASK        (0xFu << 16)
#define AUD_ELD_DATA(p)         (V + 0x62050 + 0x100u * (p))
#define AUD_CNTL_ST(p)          (V + 0x620B4 + 0x100u * (p))
#define  ELD_ADDRESS_MASK       (0x1Fu << 5)
#define AUD_CNTL_ST2            (V + 0x620C0)
#define  ELD_VALID(port)        (1u << (((port) - 1) * 4))

/* GMBUS (DDC) */
#define GMBUS0                  (V + 0x5100)
#define  GMBUS_RATE_100KHZ      (0u << 8)
#define GMBUS1                  (V + 0x5104)
#define  GMBUS_SW_CLR_INT       (1u << 31)
#define  GMBUS_SW_RDY           (1u << 30)
#define  GMBUS_CYCLE_WAIT       (1u << 25)
#define  GMBUS_CYCLE_INDEX      (2u << 25)
#define  GMBUS_CYCLE_STOP       (4u << 25)
#define GMBUS2                  (V + 0x5108)
#define  GMBUS_HW_WAIT_PHASE    (1u << 14)
#define  GMBUS_HW_RDY           (1u << 11)
#define  GMBUS_SATOER           (1u << 10)
#define  GMBUS_ACTIVE           (1u << 9)
#define GMBUS3                  (V + 0x510C)
#define GMBUS4                  (V + 0x5110)
#define GMBUS5                  (V + 0x5120)

static const char *const port_name = "ABCDE";

/* --------------------------------------------------------------- state */
static volatile u8 *mmio;
static const struct vmd_pci gpu = { 0, 2, 0 }, host = { 0, 0, 0 }, hda = { 0, 0x1B, 0 };
static u16 gpu_dev;
static u32 cdclk;                                   /* kHz; 0: couldn't be read */

struct vbt_port { int present, hdmi, dvi, dp, ddc_pin, level, max_tmds; };
static struct vbt_port vports[5];                   /* by DDI port, A..E */
static int vbt_ok, vbt_version;

struct mode {
    u32 clock;                                      /* kHz */
    u16 hdisp, hss, hse, htot, vdisp, vss, vse, vtot;
    u8 phsync, pvsync, interlace, vic;
};
struct sink {
    int edid_ok, hdmi, audio, qs;
    char name[14];
    u8 edid[256];
    int blocks;
    u8 eld[84];
    int eld_len;
    struct mode pref;                               /* the first detailed timing */
    int have_pref;
    u8 vics[32];
    int nvics;
};
static struct sink sink;

/* what was asked ("on") */
static int want_port = -1, want_dvi, want_noaudio;
static u16 want_w, want_h, want_hz;

/* what is lit */
static int lit, lport = -1, lpipe = -1, src_pipe = -1;
static int adopted;                     /* lit by the firmware: only its audio is ours */
static u32 src_w, src_h;                /* the framebuffer the source pipe shows */
static struct mode cur;
/* GPU scaling (vmd_kapi.video_scaler) */
static int sc_on;
static u32 max_scale = 800;             /* hundredths */

/* the log, for VMMOD bswhdmi (and the kernel log) */
static char logbuf[2400];
static unsigned loglen;

static void say(const char *fmt, ...)
{
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    printf("bswhdmi: %s\n", line);
    unsigned l = strlen(line);
    if (l + 2 > sizeof logbuf) return;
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

#ifdef BSWHDMI_TEST                    /* tests/bswhdmi: a fake register file */
u32 test_rd(u32 r);
void test_wr(u32 r, u32 v);
static inline u32 rd(u32 r) { return test_rd(r); }
static inline void wr(u32 r, u32 v) { test_wr(r, v); }
#else
static inline u32 rd(u32 r) { return *(volatile u32 *)(mmio + r); }
static inline void wr(u32 r, u32 v) { *(volatile u32 *)(mmio + r) = v; }
#endif
static inline void wrp(u32 r, u32 v) { wr(r, v); (void)rd(r); }

/* Time doesn't pass for the tick counter inside a module call: wait by
   counting busy-waits. */
static int wait_bits(u32 reg, u32 mask, u32 val, u32 us)
{
    for (u32 t = 0; t < us; t += 10) {
        if ((rd(reg) & mask) == val) return 0;
        udelay(10);
    }
    return (rd(reg) & mask) == val ? 0 : -1;
}

static int kapi_has(size_t end) { return K->size >= end; }
#define KAPI_HAS(field) kapi_has(offsetof(struct vmd_kapi, field) + sizeof(void *))

/* ---------------------------------------------------------------- VBT */
static void vbt_defaults(void)
{
    static const int pins[5] = { 0, 5, 4, 3, 0 };   /* GMBUS_PIN_DPB, DPC, DPD_CHV */
    for (int p = 0; p < 5; p++) {
        vports[p].ddc_pin = pins[p];
        vports[p].level = -1;
        vports[p].max_tmds = 0;
    }
}

static const u8 *vbt_section(const u8 *bdb, int id, u32 *size)
{
    u16 hdr = (u16)(bdb[18] | bdb[19] << 8), total = (u16)(bdb[20] | bdb[21] << 8);
    u32 i = hdr;
    while (i + 3 < total) {
        u8 cur_id = bdb[i];
        u32 sz = (u32)(bdb[i + 1] | bdb[i + 2] << 8);
        i += 3;
        if (i + sz > total) return 0;
        if (cur_id == id) { *size = sz; return bdb + i; }
        i += sz;
    }
    return 0;
}

/* Linux: intel_opregion_setup (mailbox 4), intel_bios_is_valid_vbt,
   parse_general_definitions, parse_ddi_port */
static void read_vbt(void)
{
    vbt_defaults();
    u32 asls = K->pci_read(&gpu, 0xFC);
    if (!asls || asls == 0xFFFFFFFF) { say("VBT: no ACPI OpRegion (ASLS 0): default DDC pins"); return; }
    if (!KAPI_HAS(map_phys)) { say("VBT: this vmdos can't map the OpRegion: default DDC pins"); return; }
    const u8 *op = (const u8 *)K->map_phys(asls, 8192);
    if (!op) { say("VBT: can't map the OpRegion at %08x", asls); return; }
    if (memcmp(op, "IntelGraphicsMem", 16)) { say("VBT: OpRegion at %08x has no signature", asls); return; }
    const u8 *vbt = op + 0x400;
    u32 vmax = 0x1800;
    if (memcmp(vbt, "$VBT", 4)) { say("VBT: none in the OpRegion's mailbox 4"); return; }
    u32 bdb_off = (u32)(vbt[28] | vbt[29] << 8 | vbt[30] << 16 | (u32)vbt[31] << 24);
    if (bdb_off + 22 > vmax) { say("VBT: BDB header out of range"); return; }
    const u8 *bdb = vbt + bdb_off;
    u16 bdb_size = (u16)(bdb[20] | bdb[21] << 8);
    if (bdb_off + bdb_size > vmax || memcmp(bdb, "BIOS_DATA_BLOCK", 15)) { say("VBT: bad BDB"); return; }
    vbt_version = bdb[16] | bdb[17] << 8;
    u32 dsize;
    const u8 *defs = vbt_section(bdb, 2, &dsize);              /* BDB_GENERAL_DEFINITIONS */
    if (!defs || dsize < 5) { say("VBT %d: no general definitions", vbt_version); return; }
    u8 csize = defs[4];
    if (csize < 33) { say("VBT %d: child device size %u too small", vbt_version, csize); return; }
    int n = (int)((dsize - 5) / csize);
    for (int i = 0; i < n; i++) {
        const u8 *c = defs + 5 + i * csize;
        u16 type = (u16)(c[2] | c[3] << 8);
        if (!type) continue;
        int dvo = c[16], port = -1;
        switch (dvo) {
        case 0: case 10: port = 0; break;                       /* HDMIA, DPA */
        case 1: case 7:  port = 1; break;                       /* HDMIB, DPB */
        case 2: case 8:  port = 2; break;                       /* HDMIC, DPC */
        case 3: case 9:  port = 3; break;                       /* HDMID, DPD */
        case 6: case 11: case 12: port = 4; break;              /* CRT, DPE, HDMIE */
        }
        if (port < 0 || vports[port].present) continue;          /* the first child for a port */
        struct vbt_port *vp = &vports[port];
        vp->present = 1;
        vp->dvi = !!(type & (1 << 4));                           /* TMDS/DVI signaling */
        vp->dp = !!(type & (1 << 2));
        vp->hdmi = vp->dvi && !(type & (1 << 11));               /* not NOT_HDMI */
        if (port == 0) vp->dvi = vp->hdmi = 0;                   /* port A is eDP */
        if (vp->dvi && c[19] >= 1 && c[19] <= 6) vp->ddc_pin = c[19];               /* GMBUS pin, as is */
        if (vbt_version >= 158) vp->level = c[7] & 0x1F;
        if (vbt_version >= 204) vp->max_tmds = (c[7] >> 5) == 1 ? 297000 : (c[7] >> 5) == 2 ? 165000 : 0;
        say("VBT %d: port %c: %s%s%s ddc pin %d level %d%s", vbt_version, port_name[port],
            vp->hdmi ? "HDMI " : vp->dvi ? "DVI " : "", vp->dp ? "DP " : "", (type & (1 << 12)) ? "internal " : "",
            vp->ddc_pin, vp->level, vp->max_tmds ? (vp->max_tmds == 165000 ? " max 165 MHz" : " max 297 MHz") : "");
    }
    vbt_ok = 1;
}

/* --------------------------------------------------------- GMBUS / DDC */
static int gmbus_wait(u32 bit)
{
    for (int i = 0; i < 5000; i++) {                            /* 50 ms */
        u32 s = rd(GMBUS2);
        if (s & GMBUS_SATOER) return -2;                         /* NAK */
        if (s & bit) return 0;
        udelay(10);
    }
    return -1;
}
static void gmbus_idle(void) { wait_bits(GMBUS2, GMBUS_ACTIVE, 0, 10000); }

/* Linux: do_gmbus_xfer with an index transfer (one offset byte, then a read) */
static int ddc_read(int pin, u8 addr, u8 off, u8 *buf, int len)
{
    for (int attempt = 0; attempt < 2; attempt++) {
        wr(GMBUS4, 0);
        wr(GMBUS5, 0);
        wr(GMBUS0, GMBUS_RATE_100KHZ | (u32)pin);
        wr(GMBUS1, GMBUS_CYCLE_INDEX | GMBUS_CYCLE_WAIT | ((u32)len << 16) | ((u32)off << 8) |
                   ((u32)addr << 1) | 1 | GMBUS_SW_RDY);
        int n = 0, err = 0;
        while (n < len) {
            if ((err = gmbus_wait(GMBUS_HW_RDY))) break;
            u32 v = rd(GMBUS3);
            for (int k = 0; k < 4 && n < len; k++, v >>= 8) buf[n++] = (u8)v;
        }
        if (!err) err = gmbus_wait(GMBUS_HW_WAIT_PHASE);
        if (!err) {
            wr(GMBUS1, GMBUS_CYCLE_STOP | GMBUS_SW_RDY);
            gmbus_idle();
            wr(GMBUS0, 0);
            return 0;
        }
        gmbus_idle();                                            /* then clear the NAK */
        wr(GMBUS1, GMBUS_SW_CLR_INT);
        wr(GMBUS1, 0);
        wr(GMBUS0, 0);
        if (err == -1) break;                                    /* a timeout won't get better */
    }
    return -1;
}

static int sum_ok(const u8 *b) { u8 s = 0; for (int i = 0; i < 128; i++) s += b[i]; return s == 0; }

/* ---------------------------------------------------------------- EDID */
static void dtd_to_mode(const u8 *d, struct mode *m)
{
    memset(m, 0, sizeof *m);
    m->clock = (u32)(d[0] | d[1] << 8) * 10;
    u16 ha = (u16)(d[2] | (d[4] & 0xF0) << 4), hb = (u16)(d[3] | (d[4] & 0x0F) << 8);
    u16 va = (u16)(d[5] | (d[7] & 0xF0) << 4), vb = (u16)(d[6] | (d[7] & 0x0F) << 8);
    u16 hso = (u16)(d[8] | (d[11] & 0xC0) << 2), hsw = (u16)(d[9] | (d[11] & 0x30) << 4);
    u16 vso = (u16)((d[10] >> 4) | (d[11] & 0x0C) << 2), vsw = (u16)((d[10] & 0x0F) | (d[11] & 0x03) << 4);
    m->hdisp = ha; m->hss = (u16)(ha + hso); m->hse = (u16)(m->hss + hsw); m->htot = (u16)(ha + hb);
    m->vdisp = va; m->vss = (u16)(va + vso); m->vse = (u16)(m->vss + vsw); m->vtot = (u16)(va + vb);
    m->interlace = !!(d[17] & 0x80);
    if ((d[17] & 0x18) == 0x18) { m->pvsync = !!(d[17] & 0x04); m->phsync = !!(d[17] & 0x02); }
}

static u32 refresh(const struct mode *m) { return m->htot && m->vtot ? (m->clock * 1000 + m->htot * m->vtot / 2) / ((u32)m->htot * m->vtot) : 0; }

/* CEA-861 modes it knows by number, and the PC fallback */
static const struct mode known[] = {
    { 148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, 1, 1, 0, 16 },   /* 1080p60 */
    { 148500, 1920, 2448, 2492, 2640, 1080, 1084, 1089, 1125, 1, 1, 0, 31 },   /* 1080p50 */
    {  74250, 1280, 1390, 1430, 1650,  720,  725,  730,  750, 1, 1, 0,  4 },   /* 720p60 */
    {  74250, 1280, 1720, 1760, 1980,  720,  725,  730,  750, 1, 1, 0, 19 },   /* 720p50 */
    {  27000,  720,  736,  798,  858,  480,  489,  495,  525, 0, 0, 0,  2 },   /* 480p */
    {  65000, 1024, 1048, 1184, 1344,  768,  771,  777,  806, 0, 0, 0,  0 },   /* XGA (DMT) */
    {  25175,  640,  656,  752,  800,  480,  490,  492,  525, 0, 0, 0,  1 },   /* VGA */
};
#define NKNOWN (int)(sizeof known / sizeof known[0])

static int same_timing(const struct mode *a, const struct mode *b)
{
    u32 d = a->clock > b->clock ? a->clock - b->clock : b->clock - a->clock;
    return a->hdisp == b->hdisp && a->vdisp == b->vdisp && a->htot == b->htot && a->vtot == b->vtot && d * 1000 <= b->clock;
}
static int vic_of(const struct mode *m)
{
    for (int i = 0; i < NKNOWN; i++) if (known[i].vic && same_timing(m, &known[i])) return known[i].vic;
    return 0;
}

/* Linux: drm_detect_hdmi_monitor, drm_detect_monitor_audio, drm_edid_to_eld */
static void parse_edid(void)
{
    const u8 *e = sink.edid;
    sink.hdmi = sink.audio = sink.qs = 0;
    sink.name[0] = 0;
    sink.nvics = 0;
    sink.have_pref = 0;
    memset(sink.eld, 0, sizeof sink.eld);
    sink.eld_len = 0;

    for (int d = 54; d <= 108; d += 18) {                           /* descriptors */
        if (e[d] | e[d + 1]) {
            if (!sink.have_pref) { dtd_to_mode(e + d, &sink.pref); sink.have_pref = 1; }
        } else if (e[d + 3] == 0xFC) {                              /* monitor name */
            int n = 0;
            for (int i = 0; i < 13 && e[d + 5 + i] != 0x0A; i++) sink.name[n++] = (char)e[d + 5 + i];
            while (n && sink.name[n - 1] == ' ') n--;
            sink.name[n] = 0;
        }
    }
    int mnl = (int)strlen(sink.name);

    const u8 *cea = sink.blocks > 1 && e[128] == 0x02 ? e + 128 : 0;
    int sads = 0;
    u8 *eld = sink.eld;
    memcpy(eld + 20, sink.name, (size_t)mnl);
    if (cea) {
        if (cea[3] & 0x40) sink.audio = 1;                          /* basic audio */
        int dtd = cea[2];
        if (cea[1] >= 3 && dtd >= 4 && dtd <= 127)
            for (int i = 4; i < dtd; i += (cea[i] & 0x1F) + 1) {
                int tag = cea[i] >> 5, len = cea[i] & 0x1F;
                const u8 *db = cea + i;
                if (i + len >= 128) break;
                switch (tag) {
                case 1: {                                           /* audio: SADs */
                    int n = len / 3;
                    if (n > 15 - sads) n = 15 - sads;
                    if (n > 0) { memcpy(eld + 20 + mnl + sads * 3, db + 1, (size_t)n * 3); sads += n; sink.audio = 1; }
                    break; }
                case 2:                                             /* video: VICs */
                    for (int k = 1; k <= len && sink.nvics < 32; k++) sink.vics[sink.nvics++] = db[k] & 0x7F;
                    break;
                case 3:                                             /* vendor: HDMI's OUI 00-0C-03 */
                    if (len >= 5 && db[1] == 0x03 && db[2] == 0x0C && db[3] == 0x00) sink.hdmi = 1;
                    break;
                case 4:                                             /* speaker allocation */
                    if (len >= 1) eld[7] = db[1];
                    break;
                case 7:                                             /* extended: video capability */
                    if (len >= 2 && db[1] == 0x00 && (db[2] & 0x40)) sink.qs = 1;
                    break;
                }
            }
        eld[4] = (u8)(cea[1] << 5 | mnl);
    } else {
        eld[4] = (u8)mnl;
    }
    eld[0] = 2 << 3;                                                /* ELD version: CEA-861-D */
    eld[5] = (u8)(sads << 4);                                       /* conn type 0: HDMI */
    eld[16] = e[8]; eld[17] = e[9];                                 /* manufacturer */
    eld[18] = e[10]; eld[19] = e[11];                               /* product code */
    int baseline = 20 - 4 + mnl + sads * 3;
    eld[2] = (u8)((baseline + 3) / 4);
    sink.eld_len = 4 + eld[2] * 4;
    if (sink.eld_len > 84) sink.eld_len = 84;
    if (!cea) sink.eld_len = 0;                                     /* no CEA block: no audio (Linux: no ELD) */
}

static int read_edid(int pin)
{
    memset(sink.edid, 0, sizeof sink.edid);
    sink.edid_ok = 0;
    sink.blocks = 0;
    if (ddc_read(pin, 0x50, 0, sink.edid, 128) || !sum_ok(sink.edid) ||
        memcmp(sink.edid, "\x00\xFF\xFF\xFF\xFF\xFF\xFF\x00", 8))
        return -1;
    sink.blocks = 1;
    if (sink.edid[126] >= 1 && !ddc_read(pin, 0x50, 128, sink.edid + 128, 128) && sum_ok(sink.edid + 128))
        sink.blocks = 2;
    sink.edid_ok = 1;
    parse_edid();
    return 0;
}

/* ---------------------------------------------------------------- mode */
static int sink_has_vic(int vic) { for (int i = 0; i < sink.nvics; i++) if (sink.vics[i] == vic) return 1; return 0; }

/* Linux: hdmi_port_clock_valid: the PLL has a hole at 216-240 MHz */
static int clock_ok(u32 c, u32 limit) { return c >= 25000 && c <= limit && !(c > 216000 && c < 240000); }

static const struct mode *exact;                                    /* resolution(): this very one */
static int pick_mode(u32 limit, struct mode *out)
{
    if (exact) { *out = *exact; return 0; }
    /* what was asked: the preferred timing if it matches, else one it knows */
    if (want_w) {
        if (sink.have_pref && sink.pref.hdisp == want_w && sink.pref.vdisp == want_h && !sink.pref.interlace &&
            (!want_hz || refresh(&sink.pref) == want_hz) && clock_ok(sink.pref.clock, limit)) {
            *out = sink.pref; out->vic = (u8)vic_of(out); return 0;
        }
        for (int i = 0; i < NKNOWN; i++)
            if (known[i].hdisp == want_w && known[i].vdisp == want_h && (!want_hz || refresh(&known[i]) == want_hz) &&
                clock_ok(known[i].clock, limit)) { *out = known[i]; return 0; }
        say("mode %ux%u%s%u: not one it knows within %u kHz; picking another", want_w, want_h, want_hz ? "@" : "",
            want_hz, limit);
    }
    if (sink.have_pref && !sink.pref.interlace && clock_ok(sink.pref.clock, limit) && sink.pref.htot && sink.pref.vtot) {
        *out = sink.pref; out->vic = (u8)vic_of(out); return 0;
    }
    static const int order[] = { 16, 4, 31, 19 };
    for (unsigned k = 0; k < sizeof order / sizeof order[0]; k++)
        for (int i = 0; i < NKNOWN; i++)
            if (known[i].vic == order[k] && (sink_has_vic(order[k]) || !sink.edid_ok) && clock_ok(known[i].clock, limit)) {
                *out = known[i]; return 0;
            }
    for (int i = 0; i < NKNOWN; i++)
        if ((known[i].vic == 0 || known[i].vic == 1) && clock_ok(known[i].clock, limit)) { *out = known[i]; return 0; }
    return -1;
}

/* The monitor's modes and a framebuffer for them. Gen 8's GTT: 64-bit
   entries 8 MB into BAR 0 (present, writable, PAT: not cached) */
#define GTT_BAR_OFF     (8u << 20)
#define GTT_PTE         u64
#define GTT_ENTRY(a)    ((a) | 0x1Bu)
#ifdef BSWHDMI_TEST
#define INTELRES_TEST
#endif
#include "../intelres.h"
static int mon_port = -1;                                           /* the port with the monitor sink is about */
static int remode;                                                  /* its mode being changed, on the pipe that is the screen */
static u32 pic_cntr;                                                /* the plane's format, before */
static struct picture pic;                                          /* ... showing this */

/* ----------------------------------------------------------- the sideband */
/* Linux: vlv_sideband_rw. The first failure is told, and remembered. */
static int sb_bad;
static u32 sb_rw(u32 port, u32 op, u32 addr, u32 val)
{
    int read = op == SB_MRD || op == SB_CRRD;
    if (!wait_bits(IOSF_DOORBELL, IOSF_BUSY, 0, 5000)) {
        wr(IOSF_ADDR, addr);
        wr(IOSF_DATA, read ? 0 : val);
        wr(IOSF_DOORBELL, op << 16 | port << 8 | 0xFu << 4);        /* function 0, all bytes, BAR 0 */
        if (!wait_bits(IOSF_DOORBELL, IOSF_BUSY, 0, 5000)) return read ? rd(IOSF_DATA) : 0;
    }
    if (!sb_bad) say("the sideband doesn't answer (port %02x, %s %04x)", port, read ? "read" : "write", addr);
    sb_bad = 1;
    return 0;
}
static u32 punit_rd(u32 r) { return sb_rw(SB_PUNIT, SB_CRRD, r, 0); }
static void punit_wr(u32 r, u32 v) { sb_rw(SB_PUNIT, SB_CRWR, r, v); }
static u32 cck_rd(u32 r) { return sb_rw(SB_CCK, SB_CRRD, r, 0); }
/* The PHY a pipe's PLL and a port's lanes are in (ports B, C: pipes A, B;
   port D: pipe C), and the channel there */
static int phy_of(int p) { return p == 2; }
static int pll_ch(int p) { return p == 1; }
static int port_ch(int port) { return port == 2; }
static u32 dpio_rd(int phy, u32 r) { return sb_rw(SB_DPIO_PHY(phy), SB_MRD, r, 0); }
static void dpio_wr(int phy, u32 r, u32 v) { sb_rw(SB_DPIO_PHY(phy), SB_MWR, r, v); }
static void dpio_mod(int phy, u32 r, u32 clr, u32 set) { dpio_wr(phy, r, (dpio_rd(phy, r) & ~clr) | set); }
static int punit_wait(u32 r, u32 mask, u32 val, u32 ms)
{
    for (u32 t = 0; t < ms * 10 && !sb_bad; t++) {
        if ((punit_rd(r) & mask) == val) return 0;
        udelay(100);
    }
    return !sb_bad && (punit_rd(r) & mask) == val ? 0 : -1;
}

/* Linux: vlv_get_hpll_vco, vlv_get_cck_clock */
static u32 read_cdclk(void)
{
    static const u32 vco[4] = { 800000, 1600000, 2000000, 2400000 };
    u32 f = vco[cck_rd(CCK_FUSE) & 3], div = (cck_rd(CCK_CDCLK) & 0x1F) + 1;
    return sb_bad ? 0 : (2 * f + div / 2) / div;
}
/* Linux: intel_pixel_rate_to_cdclk: 95% of it at most */
static u32 max_rate(void) { return (cdclk ? cdclk : 200000) / 100 * 95; }

/* ------------------------------------------------------------- power */
/* Linux: chv_set_pipe_power_well (pipe A's is every pipe's) and
   vlv_display_power_well_init */
static int power_on(void)
{
    if (sb_bad) return -1;
    if (punit_rd(PUNIT_DSPFREQ) & DP_SSS_MASK_A) {
        punit_wr(PUNIT_DSPFREQ, punit_rd(PUNIT_DSPFREQ) & ~DP_SSC_MASK_A);
        if (punit_wait(PUNIT_DSPFREQ, DP_SSS_MASK_A, 0, 100)) { say("the display's power well won't come on"); return -1; }
        say("the display's power well was off: on");
    }
    for (int p = 0; p < 3; p++) {                                   /* reference clocks, VGA mode off (B, C break with it) */
        u32 v = rd(DPLL(p)), w = v | DPLL_REF_EN | DPLL_VGA_DIS | (p ? DPLL_CRI_CLK : 0);
        if (w != v) wrp(DPLL(p), w);
    }
    if (cdclk) wr(GMBUSFREQ, (cdclk + 999) / 1000);
    return sb_bad ? -1 : 0;
}

/* PHY_CONTROL can't be read: a copy is kept, first made from the lanes'
   state (Linux: chv_phy_control_init) */
static u32 phy_ctl;
static int phy_ctl_made;
static int phy_powered(int phy) { return !(punit_rd(PUNIT_PWRGT_STATUS) & PWRGT_CMN(phy)); }
static void phy_ctl_lanes(int phy, int ch, u32 down)                /* down: a bit per lane that isn't ready */
{
    if (down == 0xF) return;                                        /* all off: no override, the bits clear */
    phy_ctl |= PHY_OVRD_EN(phy, ch) | PHY_OVRD(down, phy, ch);
}
static void phy_ctl_make(void)
{
    if (phy_ctl_made) return;
    phy_ctl = PHY_INITIAL;
    if (phy_powered(0)) {
        u32 s = rd(DPLL(0));
        phy_ctl_lanes(0, 0, s & 0xF);
        phy_ctl_lanes(0, 1, (s >> 4) & 0xF);
        phy_ctl |= PHY_DEASSERT(0);
    }
    if (phy_powered(1)) {
        phy_ctl_lanes(1, 0, rd(DPIO_PHY_STATUS) & 0xF);
        phy_ctl |= PHY_DEASSERT(1);
    }
    wr(PHY_CONTROL, phy_ctl);
    phy_ctl_made = 1;
}
/* Linux: chv_dpio_cmn_power_well_enable */
static int phy_on(int phy)
{
    phy_ctl_make();
    if (!phy_powered(phy)) {
        udelay(1);
        punit_wr(PUNIT_PWRGT_CTRL, punit_rd(PUNIT_PWRGT_CTRL) & ~PWRGT_CMN(phy));
        if (punit_wait(PUNIT_PWRGT_STATUS, PWRGT_CMN(phy), 0, 100)) { say("PHY %d won't power on", phy); return -1; }
        if (wait_bits(PHY_STATUS, PHY_GOOD(phy), PHY_GOOD(phy), 1000)) say("PHY %d: no power good (%08x)", phy, rd(PHY_STATUS));
        dpio_mod(phy, CMN_DW28, 0, 1u << 22 | 1u << 23 | 3);        /* power down lanes and CL1 when unused */
        if (!phy) dpio_mod(phy, CMN_DW6_CH1, 0, 1u << 28);
        else dpio_mod(phy, CMN_DW30, 0, 1u << 6);                   /* there is no second channel */
        phy_ctl |= PHY_DEASSERT(phy);
        wr(PHY_CONTROL, phy_ctl);
        say("PHY %d powered on", phy);
    }
    return sb_bad ? -1 : 0;
}
static void phy_ch_override(int phy, int ch, int on)
{
    if (on) phy_ctl |= PHY_OVRD_EN(phy, ch); else phy_ctl &= ~PHY_OVRD_EN(phy, ch);
    wr(PHY_CONTROL, phy_ctl);
}
static void phy_lanes(int port, int on)                             /* Linux: chv_phy_powergate_lanes, all four */
{
    int phy = port == 3, ch = port_ch(port);
    phy_ctl &= ~PHY_OVRD(0xF, phy, ch);
    phy_ch_override(phy, ch, on);
}

/* ------------------------------------------------------------------ PLL */
/* Linux: chv_find_best_dpll, chv_calc_dpll_params: 100 MHz reference, n 1,
   m1 2, m2 with 22 fraction bits; the largest post divider that fits */
struct pll { u32 p1, p2, m2, vco; };
static u32 pll_vco(u32 m2) { return (u32)(((u64)200000 * m2 + (1u << 21)) >> 22); }
static int pll_calc(u32 clock, struct pll *best)
{
    u32 bestp = 0;
    for (u32 p1 = 4; p1 >= 2; p1--)
        for (u32 p2 = 14; p2 >= 1; p2 -= p2 > 10 ? 2 : 1) {
            u32 p = p1 * p2;
            u64 m2 = ((((u64)clock * 5 * p) << 22) + 100000) / 200000;
            if (m2 < 24u << 22 || m2 > 175u << 22) continue;
            u32 vco = pll_vco((u32)m2), dot = (vco + p / 2) / p;
            if (vco < 4800000 || vco > 6480000 || dot < 25000 * 5 || dot > 540000 * 5 || p <= bestp) continue;
            bestp = p;
            best->p1 = p1; best->p2 = p2; best->m2 = (u32)m2; best->vco = vco;
        }
    return bestp ? 0 : -1;
}
/* Linux: chv_crtc_clock_get: a running PLL's pixel clock, kHz (0: unknown) */
static u32 pll_read(int p)
{
    int phy = phy_of(p), ch = pll_ch(p);
    if (!(rd(DPLL(p)) & DPLL_VCO) || !phy_powered(phy)) return 0;
    u32 d13 = dpio_rd(phy, CMN_DW13(ch)), d1 = dpio_rd(phy, PLLDW(ch, 1));
    u32 m2 = (dpio_rd(phy, PLLDW(ch, 0)) & 0xFF) << 22;
    if (dpio_rd(phy, PLLDW(ch, 3)) & FRAC_DIV_EN) m2 |= dpio_rd(phy, PLLDW(ch, 2)) & 0x3FFFFF;
    u32 p1 = (d13 >> 13) & 7, p2 = (d13 >> 8) & 0x1F, n = (d1 >> 8) & 0xF;
    if (sb_bad || !p1 || !p2 || !n || (d1 & 7)) return 0;
    return (pll_vco(m2) / n + p1 * p2 / 2) / (p1 * p2) / 5;
}
static u32 pll_base(int p) { return DPLL_SSC_REF | DPLL_REF_EN | DPLL_VGA_DIS | (p ? DPLL_CRI_CLK : 0); }
/* Linux: chv_prepare_pll, chv_enable_pll */
static int pll_on(int p, const struct pll *c)
{
    int phy = phy_of(p), ch = pll_ch(p);
    u32 frac = c->m2 & 0x3FFFFF, lf, tdc;
    wr(DPLL(p), pll_base(p));
    dpio_wr(phy, CMN_DW13(ch), 5u << 21 | c->p1 << 13 | c->p2 << 8 | 1u << 4);
    dpio_wr(phy, PLLDW(ch, 0), c->m2 >> 22);
    dpio_wr(phy, PLLDW(ch, 1), 1u << 8);                            /* m1 2, n 1 */
    dpio_wr(phy, PLLDW(ch, 2), frac);
    dpio_mod(phy, PLLDW(ch, 3), 0xF | FRAC_DIV_EN, 2 | (frac ? FRAC_DIV_EN : 0));
    dpio_mod(phy, PLLDW(ch, 9), 0xF, 5u << 1 | (frac ? 0 : 1));     /* lock detect: fine with a fraction */
    if (c->vco == 5400000)      { lf = 0x3 | 0x8 << 8 | 1u << 16; tdc = 9; }
    else if (c->vco <= 6200000) { lf = 0x5 | 0xB << 8 | 3u << 16; tdc = 9; }
    else                        { lf = 0x4 | 0x9 << 8 | 3u << 16; tdc = 8; }
    dpio_wr(phy, PLLDW(ch, 6), lf);
    dpio_mod(phy, PLLDW(ch, 8), 0x3FF, tdc);
    dpio_mod(phy, CMN_DW14(ch), 0, AFC_RECAL);
    dpio_mod(phy, CMN_DW14(ch), 0, DCLKP_EN);
    udelay(1);
    wr(DPLL(p), pll_base(p) | DPLL_VCO);
    if (wait_bits(DPLL(p), DPLL_LOCK, DPLL_LOCK, 1000)) { say("PLL %c doesn't lock (%08x)", 'A' + p, rd(DPLL(p))); return -1; }
    if (p) {                                                        /* WaPixelRepeatModeFixForC0: B's, through chicken bits */
        wr(CBR4, CBR_DPLLBMD(p));
        wr(DPLL_MD(1), 0);
        wr(CBR4, 0);
    } else {
        wrp(DPLL_MD(0), 0);
    }
    return sb_bad ? -1 : 0;
}
static void pll_off(int p)                                          /* Linux: chv_disable_pll */
{
    wrp(DPLL(p), pll_base(p));
    dpio_mod(phy_of(p), CMN_DW14(pll_ch(p)), DCLKP_EN, 0);
}

/* ------------------------------------------------------------- the lanes */
/* Linux: chv_data_lane_soft_reset, four lanes */
static void lanes_reset(int phy, int ch, int reset)
{
    const u32 tx = 1u << 16 | 1u << 7, clk = 1u << 5, en = 1u << 23;
    dpio_mod(phy, PCS01(ch, 0), reset ? tx : 0, reset ? 0 : tx);
    dpio_mod(phy, PCS23(ch, 0), reset ? tx : 0, reset ? 0 : tx);
    dpio_mod(phy, PCS01(ch, 1), reset ? clk : 0, en | (reset ? 0 : clk));
    dpio_mod(phy, PCS23(ch, 1), reset ? clk : 0, en | (reset ? 0 : clk));
}
/* Linux: chv_phy_pre_pll_enable. 1: channel 1's common lane is held up for
   pipe B's PLL, to be let go once the port is on */
static int lanes_pre_pll(int port, int p)
{
    int phy = phy_of(p), ch = port_ch(port), held = 0;
    if (ch == 0 && p == 1 && !(phy_ctl & PHY_OVRD_EN(0, 1))) { phy_ch_override(0, 1, 1); held = 1; }
    phy_lanes(port, 1);
    lanes_reset(phy, ch, 1);
    if (p != 1) dpio_mod(phy, CMN_DW5_CH0, 0xFu << 20, ch ? 3u << 20 : 3u << 22);   /* clock distribution: right, left */
    else        dpio_mod(phy, CMN_DW1_CH1, 0xFu << 17, ch ? 3u << 19 : 3u << 17);
    u32 other = p == 1 ? 1u << 21 : 0;                              /* the clock channel: pipe B's */
    dpio_mod(phy, PCS01(ch, 8), 1u << 21, 1u << 20 | other);
    dpio_mod(phy, PCS23(ch, 8), 1u << 21, 1u << 20 | other);
    dpio_mod(phy, CMN_DW19(ch), 1u << 13, p == 1 ? 1u << 13 : 0);
    return held;
}
/* Linux: chv_phy_pre_encoder_enable, chv_set_phy_signal_level(128, 102, false) */
static void lanes_on(int phy, int ch, u32 clock)
{
    u32 stagger = clock > 270000 ? 0x18 : clock > 135000 ? 0xD : clock > 67500 ? 0x7 : clock > 33750 ? 0x4 : 0x2;
    dpio_mod(phy, PCS01(ch, 11), 1u << 3, 0);                       /* the hardware resets the TX FIFOs */
    dpio_mod(phy, PCS23(ch, 11), 1u << 3, 0);
    for (u32 i = 0; i < 4; i++) dpio_wr(phy, TX(ch, i, 14), (i == 1 ? 0u : 1u) << 30);
    dpio_mod(phy, PCS01(ch, 11), 0, 0x1Fu << 24);
    dpio_mod(phy, PCS23(ch, 11), 0, 0x1Fu << 24);
    dpio_wr(phy, PCS01(ch, 12), stagger | 1u << 6 | 0x1Fu << 8 | 6u << 16);
    dpio_wr(phy, PCS23(ch, 12), stagger | 1u << 6 | 0x1Fu << 8 | 7u << 16 | 5u << 20);
    lanes_reset(phy, ch, 0);
    /* 800 mV, 0 dB */
    dpio_mod(phy, PCS01(ch, 10), 3u << 30 | 0xFu << 16 | 0xFu << 24, 0);
    dpio_mod(phy, PCS23(ch, 10), 3u << 30 | 0xFu << 16 | 0xFu << 24, 0);
    dpio_mod(phy, PCS01(ch, 9), 7u << 10 | 7u << 13, 0);
    dpio_mod(phy, PCS23(ch, 9), 7u << 10 | 7u << 13, 0);
    for (u32 i = 0; i < 4; i++) dpio_mod(phy, TX(ch, i, 4), 0xFFu << 24, 128u << 24);
    for (u32 i = 0; i < 4; i++) dpio_mod(phy, TX(ch, i, 2), 0xFFu << 16 | 0xFFu << 8, 102u << 16 | 0x9Au << 8);
    for (u32 i = 0; i < 4; i++) dpio_mod(phy, TX(ch, i, 3), 1u << 27, 0);
    dpio_mod(phy, PCS01(ch, 10), 0, 3u << 30);
    dpio_mod(phy, PCS23(ch, 10), 0, 3u << 30);
}
/* Linux: vlv_wait_port_ready: its lanes' "not ready" bits clear */
static int port_ready(int port)
{
    u32 reg = port == 3 ? DPIO_PHY_STATUS : DPLL(0), mask = port == 2 ? 0xF0 : 0x0F;
    if (!wait_bits(reg, mask, 0, 100000)) return 0;
    say("port %c: its lanes aren't ready (%08x)", port_name[port], rd(reg) & mask);
    return -1;
}

/* ----------------------------------------------------------- the pipes */
static int pipe_on(int p) { return !!(rd(PI(p, PIPECONF)) & PIPE_ENABLE); }
static void frame(int p)                                            /* a whole frame goes by */
{
    if (!pipe_on(p)) return;
    u32 f = rd(PI(p, FRMCOUNT));
    for (int i = 0; i < 1000 && rd(PI(p, FRMCOUNT)) - f < 2; i++) udelay(100);
}
static void planes_off(int p)
{
    wr(PI(p, DSPCNTR), rd(PI(p, DSPCNTR)) & ~DSP_ENABLE); wr(PI(p, DSPSURF), 0);
    wr(SP(p, SPCNTR), 0); wrp(SP(p, SPSURF), 0);
    frame(p);
}
static void pipe_stop(int p)
{
    if (!pipe_on(p)) return;
    wrp(PI(p, PIPECONF), rd(PI(p, PIPECONF)) & ~(PIPE_ENABLE | PIPE_ACTIVE));
    if (wait_bits(PI(p, PIPECONF), PIPE_ACTIVE, 0, 100000)) say("pipe %c won't stop (%08x)", 'A' + p, rd(PI(p, PIPECONF)));
}
static int pipe_start(int p)                                        /* 0: its scanline moves */
{
    wrp(PI(p, PIPECONF), (rd(PI(p, PIPECONF)) & ~PIPE_ACTIVE) | PIPE_ENABLE);
    u32 d = rd(PI(p, PIPEDSL)) & 0x1FFF;
    for (int i = 0; i < 5000; i++) { udelay(10); if ((rd(PI(p, PIPEDSL)) & 0x1FFF) != d) return 0; }
    say("pipe %c: the scanline doesn't move (PIPECONF %08x, PLL %08x)", 'A' + p, rd(PI(p, PIPECONF)), rd(DPLL(p)));
    return -1;
}
/* Did pipe p run out of pixels in the next frames? */
static int underrun(int p)
{
    u32 en = rd(PI(p, PIPESTAT)) & 0x7FFF0000;                      /* the status bits: written 1 to clear */
    wrp(PI(p, PIPESTAT), en | PIPE_UNDERRUN);
    frame(p); frame(p);
    return !!(rd(PI(p, PIPESTAT)) & PIPE_UNDERRUN);
}

/* The framebuffer vmdos draws on, if it is this GPU's (in its aperture, BAR
   2, or the memory stolen for it): 0. *off: where in the aperture */
static int screen_ours(struct vmd_screen *s, u32 *off)
{
    if (!KAPI_HAS(video_screen) || K->video_screen(s, 0)) return -1;
    if (on_big(s)) { *off = BIG_GTT; return 0; }
    u32 lo = K->pci_read(&gpu, 0x18), stolen = K->pci_read(&gpu, 0x5C) & 0xFFF00000;
    u64 ap = lo & ~0xFu;
    if ((lo & 6) == 4) ap |= (u64)K->pci_read(&gpu, 0x1C) << 32;
    *off = 0xFFFFFFFF;
    if (ap && s->phys >= ap && s->phys - ap < 512u << 20) { *off = (u32)(s->phys - ap); return 0; }
    return stolen && s->phys >= stolen && s->phys - stolen < 512u << 20 ? 0 : -1;
}
/* The pipe showing it: by its address, else its size, else the first lit */
static int find_source(void)
{
    struct vmd_screen s;
    u32 off, best = 0;
    int have = !screen_ours(&s, &off), found = -1;
    for (int p = 0; p < 3; p++) {
        u32 c = rd(PI(p, DSPCNTR));
        if (!(c & DSP_ENABLE) || !pipe_on(p)) continue;
        u32 z = rd(TR(p, PIPESRC)), w = ((z >> 16) & 0xFFF) + 1, h = (z & 0xFFF) + 1, score = 1;
        if (have && s.w == w && s.h == h) score = 2;
        if (have && off == rd(PI(p, DSPSURF)) + ((c & DSP_TILED) ? 0 : rd(PI(p, DSPLINOFF)))) score += 2;
        if (score > best) { best = score; found = p; src_w = w; src_h = h; }
    }
    return found;
}
static void read_mode(int p, struct mode *m)
{
    u32 h = rd(TR(p, HTOTAL)), hs = rd(TR(p, HSYNC)), v = rd(TR(p, VTOTAL)), vs = rd(TR(p, VSYNC));
    memset(m, 0, sizeof *m);
    m->hdisp = (u16)((h & 0x1FFF) + 1); m->htot = (u16)(((h >> 16) & 0x1FFF) + 1);
    m->hss = (u16)((hs & 0x1FFF) + 1);  m->hse = (u16)(((hs >> 16) & 0x1FFF) + 1);
    m->vdisp = (u16)((v & 0x1FFF) + 1); m->vtot = (u16)(((v >> 16) & 0x1FFF) + 1);
    m->vss = (u16)((vs & 0x1FFF) + 1);  m->vse = (u16)(((vs >> 16) & 0x1FFF) + 1);
    /* the audio clock table wants Linux's exact values (148352 for 148.35 MHz, ...) */
    static const u32 exact[] = { 25175, 25200, 27000, 27027, 54000, 54054, 74176, 74250, 148352, 148500 };
    m->clock = pll_read(p);
    for (u32 i = 0; i < sizeof exact / sizeof exact[0]; i++)
        if (m->clock + 2 >= exact[i] && m->clock <= exact[i] + 2) m->clock = exact[i];
}

/* ------------------------------------------------ FIFOs, watermarks, memory */
/* While a second pipe is lit, or a sprite is the picture: the memory's
   deeper sleeps off (they were set up for one plane), the FIFO all the
   picture's plane's, its watermark for 3 us. Linux: vlv_atomic_update_fifo,
   vlv_write_wm_values, vlv_merge_wm (level PM2). As it was, after. */
static const u32 mem_regs[] = { DSPFW1, DSPFW2, DSPFW7, DSPFW8, DSPFW9, DSPHOWM, DSPARB, DSPARB2, DSPARB3, DDL(0), DDL(1), DDL(2), MI_ARB, CBR1 };
#define NMEM ((int)(sizeof mem_regs / sizeof mem_regs[0]))
static u32 mem_old[NMEM], mem_self, mem_pm5, mem_ddr;
static int mem_taken, mem_keep;         /* mem_keep: what they were set up for isn't shown any more */
static void ddr_set(u32 bits)
{
    u32 v = punit_rd(PUNIT_DDR_SETUP2);
    punit_wr(PUNIT_DDR_SETUP2, (v & ~(DDR_HIGH | DDR_LOW)) | bits | DDR_REQ_ACK);
    if (punit_wait(PUNIT_DDR_SETUP2, DDR_REQ_ACK, 0, 3)) say("the power unit doesn't take the memory speed (harmless)");
}
static void mem_take(void)
{
    if (mem_taken) return;
    for (int i = 0; i < NMEM; i++) mem_old[i] = rd(mem_regs[i]);
    mem_ddr = punit_rd(PUNIT_DDR_SETUP2) & (DDR_HIGH | DDR_LOW);
    mem_pm5 = punit_rd(PUNIT_DSPFREQ) & DSP_MAXFIFO_PM5;
    mem_self = rd(FW_SELF);
    ddr_set(DDR_HIGH);
    if (mem_pm5) punit_wr(PUNIT_DSPFREQ, punit_rd(PUNIT_DSPFREQ) & ~DSP_MAXFIFO_PM5);
    wrp(FW_SELF, 0);
    wr(MI_ARB, MI_ARB_NO_TRICKLE);
    wr(CBR1, 0);
    mem_taken = 1;
}
static void mem_back(void)
{
    if (!mem_taken || mem_keep) return;
    for (int i = 0; i < NMEM; i++) wr(mem_regs[i], mem_old[i]);
    wrp(FW_SELF, mem_self);
    if (mem_pm5) punit_wr(PUNIT_DSPFREQ, punit_rd(PUNIT_DSPFREQ) | DSP_MAXFIFO_PM5);
    ddr_set(mem_ddr);
    mem_taken = 0;
}
static void field(u32 reg, u32 sh, u32 mask, u32 v) { wr(reg, (rd(reg) & ~(mask << sh)) | (v & mask) << sh); }
/* pipe p's FIFO all to its primary plane (sprite 0) or its sprite (1),
   showing w pixels a line of cpp bytes */
static void fifo_to(int p, int sprite, u32 w, u32 cpp, u32 clock, u32 htot)
{
    /* the FIFO's shares: where the first and the second sprite's start */
    u32 s0 = sprite ? 0 : FIFO, s1 = FIFO, reg = p == 2 ? DSPARB3 : DSPARB, sh = p == 1 ? 16 : 0;
    field(reg, sh, 0xFF, s0);                 field(reg, sh + 8, 0xFF, s1);
    field(DSPARB2, 8u * (u32)p, 1, s0 >> 8);  field(DSPARB2, 8u * (u32)p + 4, 1, s1 >> 8);
    /* the watermark, counted down from the FIFO's size */
    static const struct { u32 reg; u8 sh, hi; } wm[3][2] = {
        { { DSPFW1, 0, 0 },   { DSPFW2, 0, 4 } },
        { { DSPFW1, 8, 12 },  { DSPFW7, 0, 16 } },
        { { DSPFW9, 16, 21 }, { DSPFW8, 0, 22 } } };
    u32 lines = 30u * clock / (htot * 10000u), n = ((lines + 1) * w * cpp + 63) / 64, v = n > FIFO ? 0 : FIFO - n;
    field(wm[p][sprite].reg, wm[p][sprite].sh, 0xFF, v);
    field(DSPHOWM, wm[p][sprite].hi, 1, v >> 8);
    field(wm[p][!sprite].reg, wm[p][!sprite].sh, 0xFF, 0);          /* the other plane has none */
    field(DSPHOWM, wm[p][!sprite].hi, 1, 0);
    wrp(DDL(p), 0x82828282);                                        /* drain latency: high precision, 2, every plane */
}

/* ------------------------------------------------------------- the AVI */
/* Linux: vlv_set_infoframes, vlv_write_infoframe; with the port off */
static void infoframes(int port, int p, int on, const struct mode *m)
{
    u32 v = rd(DIP_CTL(p)) & ~(DIP_ENABLE | DIP_EN_ALL | DIP_PORT_MASK | DIP_FREQ_MASK | DIP_SELECT_MASK | 0xF);
    v |= DIP_PORT(port) | DIP_FREQ_VSYNC;
    if (!on) { wrp(DIP_CTL(p), v); return; }
    u8 b[32];
    memset(b, 0, sizeof b);
    b[0] = 0x82; b[1] = 2; b[2] = 13;                               /* type, version, length; b[3]: the hole */
    u8 *pb = b + 4;                                                 /* PB0 = checksum */
    pb[1] = 0x10;                                                   /* RGB, active format present */
    int aspect = m->hdisp * 9 == m->vdisp * 16 ? 2 : m->hdisp * 3 == m->vdisp * 4 ? 1 : 0;
    if (m->vic == 2 || m->vic == 1) aspect = 1;
    pb[2] = (u8)(aspect << 4 | 8);                                  /* picture aspect, active = same */
    pb[3] = sink.qs ? 2 << 2 : 0;                                   /* full range, where the sink can be told */
    pb[4] = m->vic;
    u8 sum = (u8)(b[0] + b[1] + b[2]);
    for (int i = 1; i <= 13; i++) sum += pb[i];
    pb[0] = (u8)(0x100 - sum);
    wr(DIP_GCP(p), 0);
    wrp(DIP_CTL(p), v | DIP_ENABLE);
    for (int i = 0; i < 32; i += 4)                                 /* the address steps by itself; all 32 for the ECC */
        wr(DIP_DATA(p), (u32)(b[i] | b[i + 1] << 8 | b[i + 2] << 16 | (u32)b[i + 3] << 24));
    wrp(DIP_CTL(p), v | DIP_ENABLE | DIP_EN_AVI);
}

/* ---------------------------------------------------------------- audio */
static u32 aud_pixclk(u32 clock)
{
    static const u32 c[] = { 25175, 25200, 27000, 27027, 54000, 54054, 74176, 74250, 148352, 148500 };
    for (u32 i = 0; i < sizeof c / sizeof c[0]; i++) if (c[i] == clock) return i << 16;
    return 1u << 16;                                                /* 25.2 MHz: bspec's default */
}
/* Linux: ilk_audio_codec_enable (N and CTS automatic) */
static void audio_on(int port, int p, u32 clock)
{
    wr(AUD_CNTL_ST2, rd(AUD_CNTL_ST2) & ~ELD_VALID(port));
    wr(AUD_CNTL_ST(p), rd(AUD_CNTL_ST(p)) & ~ELD_ADDRESS_MASK);
    for (int i = 0; i < sink.eld_len / 4; i++)
        wr(AUD_ELD_DATA(p), (u32)(sink.eld[i * 4] | sink.eld[i * 4 + 1] << 8 | sink.eld[i * 4 + 2] << 16 |
                                  (u32)sink.eld[i * 4 + 3] << 24));
    wr(AUD_CNTL_ST2, rd(AUD_CNTL_ST2) | ELD_VALID(port));
    wrp(AUD_CFG(p), (rd(AUD_CFG(p)) & ~(AUD_N_VALUE_INDEX | AUD_N_PROG_ENABLE | AUD_PIXCLK_MASK)) | aud_pixclk(clock));
    say("audio: ELD (%d bytes) to pipe %c, valid for port %c, pixel clock code %u", sink.eld_len, 'A' + p, port_name[port],
        aud_pixclk(clock) >> 16);
}
static void audio_off(int port, int p)
{
    wr(AUD_CFG(p), (rd(AUD_CFG(p)) & ~(AUD_N_VALUE_INDEX | 0xFFu << 20 | 0xFFFu << 4)) | AUD_N_PROG_ENABLE);
    wrp(AUD_CNTL_ST2, rd(AUD_CNTL_ST2) & ~ELD_VALID(port));
}
static void sound_look(void)
{
    if ((K->pci_read(&hda, 0) & 0xFFFF) != 0x8086)
        say("sound: no HD Audio controller at 00:1b.0 (off in the firmware's setup, or this board has the LPE sound chip)");
    if (KAPI_HAS(audio_rescan)) K->audio_rescan();
}

/* ------------------------------------------------------------- the port */
/* Linux: i9xx_crtc_disable, chv_hdmi_post_disable, chv_hdmi_post_pll_disable */
static void shut(int port, int p)
{
    audio_off(port, p);
    planes_off(p);
    wrp(HDMI_PORT(port), rd(HDMI_PORT(port)) & ~(PORT_ENABLE | PORT_AUDIO));
    infoframes(port, p, 0, 0);
    pipe_stop(p);
    if ((rd(PFIT_CONTROL) & PFIT_ENABLE) && (int)PFIT_PIPE_OF(rd(PFIT_CONTROL)) == p) wrp(PFIT_CONTROL, 0);
    if (phy_on(phy_of(p))) return;
    lanes_reset(phy_of(p), port_ch(port), 1);
    pll_off(p);
    if (p != 1) dpio_mod(phy_of(p), CMN_DW5_CH0, 0xFu << 20, 0);
    else        dpio_mod(0, CMN_DW1_CH1, 0xFu << 17, 0);
    phy_lanes(port, 0);
}
/* Linux: valleyview_crtc_enable, chv_hdmi_pre_pll_enable, chv_hdmi_pre_enable:
   port on pipe p in mode m, showing w x h (the plane comes after) */
static int light(int port, int p, const struct mode *m, u32 w, u32 h, u32 pfit, int hdmi, int audio, u32 cpp)
{
    struct pll c = { 0, 0, 0, 0 };
    if (pll_calc(m->clock, &c)) { say("no PLL setting for %u kHz", m->clock); return -1; }
    say("PLL %c: p1 %u p2 %u m2 %u+%u/4194304, VCO %u kHz = %u kHz", 'A' + p, c.p1, c.p2, c.m2 >> 22, c.m2 & 0x3FFFFF,
        c.vco, (c.vco + c.p1 * c.p2 / 2) / (c.p1 * c.p2) / 5);
    wr(TR(p, VSYNCSHIFT), 0);
    wr(TR(p, HTOTAL), (u32)(m->hdisp - 1) | (u32)(m->htot - 1) << 16);
    wr(TR(p, HBLANK), (u32)(m->hdisp - 1) | (u32)(m->htot - 1) << 16);
    wr(TR(p, HSYNC),  (u32)(m->hss - 1) | (u32)(m->hse - 1) << 16);
    wr(TR(p, VTOTAL), (u32)(m->vdisp - 1) | (u32)(m->vtot - 1) << 16);
    wr(TR(p, VBLANK), (u32)(m->vdisp - 1) | (u32)(m->vtot - 1) << 16);
    wr(TR(p, VSYNC),  (u32)(m->vss - 1) | (u32)(m->vse - 1) << 16);
    wr(TR(p, PIPESRC), (w - 1) << 16 | (h - 1));
    if (p == 1) { wr(CHV_BLEND_B, 0); wr(CHV_CANVAS_B, 0); }
    wrp(PI(p, PIPECONF), 0);                                        /* progressive, 8 bits a color, no dither */
    u32 v = PORT_ENC_HDMI | PORT_PIPE(p) | (m->pvsync ? PORT_PVSYNC : 0) | (m->phsync ? PORT_PHSYNC : 0) | (hdmi ? PORT_HDMI_MODE : 0);
    wrp(HDMI_PORT(port), v);
    int held = lanes_pre_pll(port, p);
    if (pll_on(p, &c)) return -1;
    lanes_on(phy_of(p), port_ch(port), m->clock);
    infoframes(port, p, hdmi, m);
    wrp(HDMI_PORT(port), v | PORT_ENABLE | (audio ? PORT_AUDIO : 0));
    if (audio) audio_on(port, p, m->clock);
    int bad = port_ready(port);
    if (held) phy_ch_override(0, 1, 0);
    if (bad) return -1;
    if (pfit) { wr(PFIT_RATIOS, 0); wr(PFIT_CONTROL, pfit | PFIT_PIPE(p)); wr(TR(p, BCLRPAT), 0); }
    fifo_to(p, 0, w, cpp, m->clock, m->htot);
    return pipe_start(p) || sb_bad ? -1 : 0;
}
static void hdmi_off(void)
{
    if (!lit) return;
    if (adopted) {                                                  /* the firmware's picture stays */
        audio_off(lport, lpipe);
        wrp(HDMI_PORT(lport), rd(HDMI_PORT(lport)) & ~PORT_AUDIO);
        say("audio off on port %c (the firmware's picture stays)", port_name[lport]);
    } else if (lpipe == src_pipe) {                                 /* its mode was changed, on the only screen there is */
        audio_off(lport, lpipe);
        wrp(HDMI_PORT(lport), rd(HDMI_PORT(lport)) & ~PORT_AUDIO);
        say("audio off on port %c (the only screen: its picture stays)", port_name[lport]);
    } else {
        shut(lport, lpipe);
        mem_back();
        say("HDMI off (port %c)", port_name[lport]);
    }
    lit = adopted = 0; lport = lpipe = -1;
    if (KAPI_HAS(audio_rescan)) K->audio_rescan();
}

/* The firmware's port is in DVI mode: into HDMI mode, with everything else
   as it is (its PLL and lanes keep running). A second or so of black. */
static int to_hdmi_mode(int port, int p, const struct mode *m)
{
    u32 cntr = rd(PI(p, DSPCNTR)), surf = rd(PI(p, DSPSURF)), v = rd(HDMI_PORT(port));
    say("port %c is in DVI mode, which has no sound: into HDMI mode", port_name[port]);
    planes_off(p);
    wrp(HDMI_PORT(port), v & ~(PORT_ENABLE | PORT_AUDIO));
    pipe_stop(p);
    infoframes(port, p, 1, m);
    wrp(HDMI_PORT(port), v | PORT_HDMI_MODE | PORT_ENABLE);
    int e = port_ready(port);
    e |= pipe_start(p);
    wr(PI(p, DSPCNTR), cntr);
    wrp(PI(p, DSPSURF), surf);
    return e;
}
/* The firmware lit the port: its picture is right, only the sound is
   missing. Keep all of it; the monitor's ELD and the port's audio on. */
static int adopt(int port, int p)
{
    u32 v = rd(HDMI_PORT(port));
    struct mode m;
    read_mode(p, &m);
    m.phsync = !!(v & PORT_PHSYNC); m.pvsync = !!(v & PORT_PVSYNC);
    if (!m.clock) {
        for (int i = 0; i < NKNOWN && !m.clock; i++)
            if (known[i].hdisp == m.hdisp && known[i].vdisp == m.vdisp && known[i].htot == m.htot && known[i].vtot == m.vtot)
                m.clock = known[i].clock;
        if (!m.clock && sink.have_pref && sink.pref.htot == m.htot && sink.pref.vtot == m.vtot) m.clock = sink.pref.clock;
    }
    m.vic = (u8)vic_of(&m);
    say("port %c: the firmware lit it (pipe %c, %s mode, %ux%u@%u, %u kHz): kept as it is", port_name[port], 'A' + p,
        (v & PORT_HDMI_MODE) ? "HDMI" : "DVI", m.hdisp, m.vdisp, refresh(&m), m.clock);
    if (!(sink.hdmi && sink.audio && sink.eld_len)) { say("the monitor has no audio (or isn't HDMI): nothing to add"); return -1; }
    if (want_noaudio || want_dvi) { say("no sound wanted: nothing to add"); return -1; }
    if (!(v & PORT_HDMI_MODE) && to_hdmi_mode(port, p, &m)) return -1;
    wrp(HDMI_PORT(port), rd(HDMI_PORT(port)) | PORT_AUDIO);
    audio_on(port, p, m.clock);
    cur = m;
    lit = adopted = 1; lport = port; lpipe = p;
    say("HDMI sound on: port %c, pipe %c (the firmware's picture)", port_name[port], 'A' + p);
    sound_look();
    return 0;
}

static int ports_to_try(int *list)
{
    int n = 0;
    for (int port = 1; port <= 3; port++) {
        if (want_port >= 0 ? port != want_port :
            vbt_ok && !(vports[port].present && vports[port].dvi) && !(rd(HDMI_PORT(port)) & PORT_ENABLE)) continue;
        list[n++] = port;
    }
    return n;
}
/* The monitor's EDID: on the VBT's pin, else on the port's usual one */
static int port_edid(int port)
{
    static const int usual[4] = { 0, 5, 4, 3 };
    if (!read_edid(vports[port].ddc_pin)) return 0;
    return vports[port].ddc_pin == usual[port] ? -1 : read_edid(usual[port]);
}
static int pipe_busy(int p) { return pipe_on(p) || (rd(DPLL(p)) & DPLL_VCO) || (rd(PI(p, DSPCNTR)) & DSP_ENABLE); }

static const struct vmd_scaler scaler;
static void rescale(void)                       /* vmdos lays its picture out again (asks show() anew) */
{
    if (KAPI_HAS(video_scaler)) K->video_scaler(&scaler);
}

static int hdmi_on_(void);
static volatile int busy;                       /* the port being changed: show() does nothing new meanwhile */
static int hdmi_on(void)
{
    if (sc_on) rescale();                                           /* (it calls show(): the pipe is as it was) */
    busy = 1;
    int e = hdmi_on_();
    busy = 0;
    return e;
}
static u32 port_limit(int port)                                     /* kHz */
{
    u32 limit = 300000;
    if (max_rate() < limit) limit = max_rate();
    if (vports[port].max_tmds && (u32)vports[port].max_tmds < limit) limit = (u32)vports[port].max_tmds;
    return limit;
}
static int hdmi_on_(void)
{
    if (lit) hdmi_off();
    if (power_on()) return -1;
    int seen = find_source();
    if (seen >= 0 || !remode) src_pipe = seen;                      /* (remode, after a mode that failed: none is on) */
    if (src_pipe < 0) { say("no plane is on: nothing to show (is this a UEFI boot with a screen lit?)"); return -1; }
    u32 scntr = remode ? pic_cntr : rd(PI(src_pipe, DSPCNTR));
    if (remode) { src_w = pic.w; src_h = pic.h; }
    int fmt = (int)DSP_FORMAT(scntr);
    u32 cpp = fmt == 2 ? 1 : fmt == 5 ? 2 : 4;
    say("the screen: pipe %c, %ux%u, plane format %x (%u bytes a pixel), surface %08x stride %u", 'A' + src_pipe, src_w, src_h,
        fmt, cpp, rd(PI(src_pipe, DSPSURF)), rd(PI(src_pipe, DSPSTRIDE)));

    /* which port: one with a monitor answering on its DDC, a lit one first */
    int list[3], n = ports_to_try(list), port = -1;
    for (int pass = 0; pass < 2 && port < 0; pass++)
        for (int i = 0; i < n && port < 0; i++) {
            int on = !!(rd(HDMI_PORT(list[i])) & PORT_ENABLE);
            if (on == pass) continue;
            if (!port_edid(list[i])) port = list[i];
            else say("port %c: no monitor answers on DDC pin %d%s", port_name[list[i]], vports[list[i]].ddc_pin, on ? " (the port is on)" : "");
        }
    for (int q = 1; q <= 3; q++) {
        u32 d = rd(DP_PORT(q));
        if (!(d & PORT_ENABLE)) continue;
        say("port %c is lit as DisplayPort (pipe %c)%s", port_name[q], 'A' + (int)DP_PIPE_OF(d),
            (int)DP_PIPE_OF(d) == src_pipe ? ": the screen" : "");
        if (q == port) { say("... and can't be HDMI as well"); return -1; }
    }
    if (port >= 0 || !remode) mon_port = port;
    if (port < 0) { say("no HDMI monitor found%s", n ? "" : " (no HDMI port in the VBT)"); return -1; }
    say("port %c: \"%s\" %s, %s%s, EDID %d block%s", port_name[port], sink.name[0] ? sink.name : "?",
        sink.hdmi ? "HDMI" : "DVI", sink.audio ? "audio" : "no audio", sink.qs ? ", range selectable" : "",
        sink.blocks, sink.blocks == 1 ? "" : "s");
    u32 now = rd(HDMI_PORT(port));
    if (now & PORT_ENABLE) {
        int p = (int)PORT_PIPE_OF(now);
        if (p > 2) { say("port %c is on, on no pipe (%08x)", port_name[port], now); return -1; }
        if (remode && p != src_pipe) { say("port %c isn't on the screen's pipe", port_name[port]); return -1; }
        if (p == src_pipe && want_w && !remode) say("it is the screen vmdos draws on: its mode stays");
        if (!remode && pipe_on(p) && (p == src_pipe || !(want_w || want_dvi))) return adopt(port, p);
        say("port %c is on (pipe %c): turning it off first", port_name[port], 'A' + p);
        shut(port, p);
    }
    if (sink.have_pref)
        say("its preferred mode: %ux%u@%u (%u kHz)%s", sink.pref.hdisp, sink.pref.vdisp, refresh(&sink.pref),
            sink.pref.clock, sink.pref.interlace ? " interlaced" : "");

    int p = remode ? src_pipe : -1;                                 /* port D: pipe C only; B, C: pipes A, B */
    if (remode) { if (pipe_busy(p)) { say("pipe %c is still in use", 'A' + p); return -1; } }
    else if (port == 3) { if (!pipe_busy(2)) p = 2; }
    else for (int c = 1; c >= 0 && p < 0; c--) if (!pipe_busy(c)) p = c;
    if (p < 0) { say("no pipe is free for port %c", port_name[port]); return -1; }

    u32 limit = port_limit(port);
    struct mode m;
    if (pick_mode(limit, &m)) { say("no mode within %u kHz", limit); return -1; }
    int fit = src_w != m.hdisp || src_h != m.vdisp;
    if (fit && (rd(PFIT_CONTROL) & PFIT_ENABLE)) {                  /* the one fitter is the panel's: the screen's own size, or nothing */
        say("the panel fitter is pipe %c's", 'A' + (int)PFIT_PIPE_OF(rd(PFIT_CONTROL)));
        fit = 0;
        int i = 0;
        while (i < NKNOWN && !(known[i].hdisp == src_w && known[i].vdisp == src_h && clock_ok(known[i].clock, limit))) i++;
        if (i == NKNOWN) { say("no %ux%u mode to do without it", src_w, src_h); return -1; }
        m = known[i];
    }
    int hdmi = sink.hdmi && !want_dvi;
    int audio = hdmi && sink.audio && sink.eld_len && !want_noaudio;
    say("mode %ux%u@%u, %u kHz, %csync %cvsync, VIC %u, %s%s", m.hdisp, m.vdisp, refresh(&m), m.clock,
        m.phsync ? '+' : '-', m.pvsync ? '+' : '-', m.vic, hdmi ? "HDMI" : "DVI", audio ? " with audio" : "");
    u32 pfit = 0;
    if (fit) {                                                      /* Linux: i965_scale_aspect */
        u32 sw = m.hdisp * src_h, sh = src_w * m.vdisp;
        pfit = PFIT_ENABLE | (sw > sh ? PFIT_PILLAR : sw < sh ? PFIT_LETTER : PFIT_AUTO);
        u32 w = sw > sh ? sh / src_h : m.hdisp, h = sw < sh ? sw / src_w : m.vdisp;
        u32 rate = src_w * src_h > w * h ? (u32)((u64)m.clock * src_w * src_h / ((u64)w * h)) : m.clock;
        if (rate > max_rate()) { say("shrinking %ux%u to it needs %u kHz, over the display clock's %u", src_w, src_h, rate, max_rate()); return -1; }
        say("panel fitter: %ux%u -> %ux%u", src_w, src_h, w, h);
    }

    if (phy_on(phy_of(p))) return -1;
    mem_take();
    lit = 1; lport = port; lpipe = p;                               /* (so off can undo a partial on) */
    if (light(port, p, &m, src_w, src_h, pfit, hdmi, audio, cpp)) {
        if (remode) { shut(port, p); lit = 0; lport = lpipe = -1; } /* all off: the old mode goes on it next */
        else hdmi_off();
        return -1;
    }
    /* the plane: the screen's surface, without its gamma (this pipe's isn't set) */
    wr(CURCNTR(p), 0); wr(CURCNTR(p) + 4, 0);
    if (p == 1) { wr(PRIMSIZE_B, (src_h - 1) << 16 | (src_w - 1)); wr(PRIMPOS_B, 0); wr(PRIMALPHA_B, 0); }
    wr(PI(p, DSPCNTR), remode ? scntr : scntr & ~DSP_GAMMA);
    if (remode) { wr(PI(p, DSPSTRIDE), pic.pitch); wr(PI(p, DSPLINOFF), 0); wrp(PI(p, DSPSURF), pic.surf); }
    else {
        wr(PI(p, DSPSTRIDE), rd(PI(src_pipe, DSPSTRIDE)));
        wr(PI(p, DSPLINOFF), rd(PI(src_pipe, DSPLINOFF)));
        wr(PI(p, DSPTILEOFF), rd(PI(src_pipe, DSPTILEOFF)));
        wrp(PI(p, DSPSURF), rd(PI(src_pipe, DSPSURF)));
    }
    cur = m;
    say("HDMI on: port %c, pipe %c, %ux%u@%u%s", port_name[port], 'A' + p, m.hdisp, m.vdisp, refresh(&m), audio ? ", audio on" : "");
    if (underrun(p)) say("pipe %c ran out of pixels (FIFO underrun)", 'A' + p);
    if (audio) sound_look();
    return 0;
}

/* ------------------------------------------------------ GPU scaling */
/* vmdos draws the picture at the VGA's size in the framebuffer's corner
   (scale=gpu) and wants it in a box on the screen. The fitter's "auto" mode
   stretches the pipe's source to the whole screen, whatever its shape
   (Linux: DRM_MODE_SCALE_FULLSCREEN). So the source is the screen measured
   in the picture's pixels: 640x400 for the 1440x1080 box of 1920x1080 is
   640/1440 of 1920 = 853 (even: 854) by 400, and the picture is at 107,0
   in it. The primary plane always fills its pipe; the sprite plane
   doesn't: the picture is on that. The pipe is stopped for the change (the
   fitter may only be set so); the port, its PLL and its sound go on. */
static u32 o_src, o_pfit, o_ratios, o_cntr, o_surf;                 /* the pipe as it was */
static int shape_p;

static int scale_set(int p, u32 sx, u32 sy, u32 sw, u32 sh, u32 dx, u32 dy, u32 dw, u32 dh)
{
    if (!sc_on) {
        o_src = rd(TR(p, PIPESRC)); o_pfit = rd(PFIT_CONTROL); o_ratios = rd(PFIT_RATIOS);
        o_cntr = rd(PI(p, DSPCNTR)); o_surf = rd(PI(p, DSPSURF));
    }
    int fmt = (int)DSP_FORMAT(o_cntr);
    if ((fmt != 5 && fmt != 6 && fmt != 7 && fmt != 8 && fmt != 14) || (o_cntr & DSP_ROTATE)) {   /* the codes both planes have */
        say("GPU scaling: the sprite plane has no format %x", fmt); return -1;
    }
    if ((o_pfit & PFIT_ENABLE) && (int)PFIT_PIPE_OF(o_pfit) != p) {
        say("GPU scaling: the panel fitter is pipe %c's", 'A' + (int)PFIT_PIPE_OF(o_pfit)); return -1;
    }
    if (rd(PI(p, PIPECONF)) & PIPE_INTERLACE) { say("GPU scaling: not interlaced"); return -1; }
    u32 h = rd(TR(p, HTOTAL)), htot = ((h >> 16) & 0x1FFF) + 1, W = (h & 0x1FFF) + 1, H = (rd(TR(p, VTOTAL)) & 0x1FFF) + 1;
    /* where the whole framebuffer is on the screen: all of it, or as the firmware fitted it */
    u32 bw = W, bh = H;
    if (o_pfit & PFIT_ENABLE) {
        u32 mode = PFIT_MODE_OF(o_pfit);
        if (mode == 2) bw = src_w * H / src_h;
        else if (mode == 3) bh = src_h * W / src_w;
        else if (mode) { say("GPU scaling: the firmware's fitter mode %u isn't known here", mode); return -1; }
    } else if (W != src_w || H != src_h) { say("GPU scaling: %ux%u centered on %ux%u", src_w, src_h, W, H); return -1; }
    /* the box on the screen, then the screen in the picture's pixels */
    u32 x = (W - bw) / 2 + dx * bw / src_w, y = (H - bh) / 2 + dy * bh / src_h, w = dw * bw / src_w, hh = dh * bh / src_h;
    if (!w || !hh || w * 100 > sw * max_scale || hh * 100 > sh * max_scale) {
        say("GPU scaling: %ux%u to %ux%u is past %u.%02ux", sw, sh, w, hh, max_scale / 100, max_scale % 100); return -1;
    }
    u32 vw = ((sw * W + w / 2) / w + 1) & ~1u, vh = ((sh * H + hh / 2) / hh + 1) & ~1u;
    if (vw < sw) vw = sw;
    if (vh < sh) vh = sh;
    u32 px = (x * vw + W / 2) / W, py = (y * vh + H / 2) / H;
    if (px + sw > vw) px = vw - sw;
    if (py + sh > vh) py = vh - sh;
    if (vw > 4096 || vh > 4096) return -1;

    mem_take();
    planes_off(p);
    pipe_stop(p);
    wrp(PFIT_CONTROL, 0);
    wr(TR(p, PIPESRC), (vw - 1) << 16 | (vh - 1));
    wr(TR(p, BCLRPAT), 0);
    if (vw != W || vh != H) { wr(PFIT_RATIOS, 0); wrp(PFIT_CONTROL, PFIT_ENABLE | PFIT_AUTO | PFIT_PIPE(p)); }
    if (p == 1) { wr(CHV_BLEND_B, 0); wr(CHV_CANVAS_B, 0); }
    u32 cpp = fmt == 5 ? 2 : 4, stride = rd(PI(p, DSPSTRIDE)), clock = pll_read(p);
    fifo_to(p, 1, vw, cpp, clock ? clock : 148500, htot);
    int first = !sc_on;
    sc_on = 1;                                                      /* from here, off puts it back */
    if (pipe_start(p)) return -1;
    /* Linux: vlv_update_plane (the picture's colors passed through) */
    wr(SP(p, SPCLRC0), 64u << 18); wr(SP(p, SPCLRC1), 128);
    wr(SP(p, SPSTRIDE), stride);
    wr(SP(p, SPPOS), py << 16 | px);
    if (o_cntr & DSP_TILED) {
        u32 t = rd(PI(p, DSPTILEOFF));
        wr(SP(p, SPTILEOFF), ((t >> 16) + sy) << 16 | ((t & 0xFFFF) + sx));
    } else wr(SP(p, SPLINOFF), rd(PI(p, DSPLINOFF)) + sy * stride + sx * cpp);
    wr(SP(p, SPCONSTALPHA), 0);
    wr(SP(p, SPSIZE), (sh - 1) << 16 | (sw - 1));
    wr(SP(p, SPCNTR), DSP_ENABLE | (o_cntr & (DSP_GAMMA | DSP_FORMAT_MASK | DSP_TILED)));
    wrp(SP(p, SPSURF), o_surf);
    if (first) say("GPU scaling on: %ux%u -> %ux%u at %u,%u (pipe %c: %ux%u to %ux%u, the picture at %u,%u)", sw, sh, w, hh, x, y,
                   'A' + p, vw, vh, W, H, px, py);
    if (first && underrun(p)) say("GPU scaling: pipe %c runs out of pixels (FIFO underrun)", 'A' + p);
    return 0;
}
static void scale_off(void)
{
    int p = shape_p;
    if (!sc_on) return;
    planes_off(p);
    pipe_stop(p);
    wrp(PFIT_CONTROL, 0);
    wr(TR(p, PIPESRC), o_src);
    if (o_pfit & PFIT_ENABLE) { wr(PFIT_RATIOS, o_ratios); wrp(PFIT_CONTROL, o_pfit); }
    mem_back();
    if (mem_keep) { u32 h = rd(TR(p, HTOTAL)), c = pll_read(p); fifo_to(p, 0, (o_src >> 16 & 0xFFF) + 1, 4, c ? c : 148500, (h >> 16 & 0x1FFF) + 1); }
    pipe_start(p);
    wr(PI(p, DSPCNTR), o_cntr);
    wrp(PI(p, DSPSURF), o_surf);
    sc_on = 0;
    say("GPU scaling off");
}
static int scaler_show(u32 sx, u32 sy, u32 sw, u32 sh, u32 dx, u32 dy, u32 dw, u32 dh)
{
    if (sx == dx && sy == dy && sw == dw && sh == dh) { scale_off(); return 0; }   /* back to normal */
    if (busy) return -1;                                            /* (asked again when it's done) */
    if (!sc_on) {
        struct vmd_screen s;
        u32 off;
        if (screen_ours(&s, &off) || (shape_p = find_source()) < 0 || src_w != s.w || src_h != s.h) return -1;   /* another card's */
        src_pipe = shape_p;
        int alone = 1;
        for (int q = 0; q < 3; q++)
            if (q != shape_p && pipe_on(q) && (rd(PI(q, DSPCNTR)) & DSP_ENABLE)) alone = 0;
        if (!alone) {
            static int told;
            if (!told) say("GPU scaling: two screens show the picture and there is one panel fitter: vmdos scales%s",
                           lit && !adopted ? " (VMMOD bswhdmi off: GPU scaling on the panel alone)" : "");
            told = 1;
            return -1;
        }
    }
    if (sw < 64 || sh < 64 || sx + sw > src_w || sy + sh > src_h || dw < sw || dh < sh ||
        dx + dw > src_w || dy + dh > src_h || scale_set(shape_p, sx, sy, sw, sh, dx, dy, dw, dh)) { scale_off(); return -1; }
    return 0;
}
static const struct vmd_scaler scaler = { "bswhdmi (Braswell panel fitter)", scaler_show };

/* ------------------------------------------------- the resolution */
/* The monitor on the HDMI port in another of its modes, and vmdos drawing at
   that size. Where the panel is the screen and HDMI its mirror, the panel's
   pipe takes the one fitter to show the new framebuffer (a panel has one
   mode) and the HDMI port, which then needs none, is lit again; where the
   firmware lit the monitor itself its port is shut and lit again on its
   pipe. */
static int dark;                                /* a mode change failed there and so did the way back: still the monitor's pipe */
static int is_panel(void)                       /* the screen's pipe isn't the monitor's */
{
    u32 v = mon_port > 0 ? rd(HDMI_PORT(mon_port)) : 0;
    return !((v & PORT_ENABLE) && (int)PORT_PIPE_OF(v) == src_pipe) && !dark;
}
static void panel_mode(struct mode *m)          /* the panel's own size; its line and, about, its clock (the PLL's is the link's) */
{
    read_mode(src_pipe, m);
    m->clock = (u32)m->htot * m->vtot / 1000 * 60;
    if (!m->clock) m->clock = 1;
}
static void fit_in(u32 w, u32 h, u32 W, u32 H, u32 *bw, u32 *bh)
{
    *bw = W; *bh = H;
    if (W * h > H * w) *bw = w * H / h; else if (W * h < H * w) *bh = h * W / w;
}
static u32 panel_rate(u32 w, u32 h)             /* the pixels a second its pipe takes in for w x h, kHz */
{
    struct mode pm; u32 bw, bh;
    panel_mode(&pm);
    fit_in(w, h, pm.hdisp, pm.vdisp, &bw, &bh);
    return w * h > bw * bh ? (u32)((u64)pm.clock * (w * h) / (bw * bh)) : pm.clock;
}
static int mode_ok(const struct mode *m)
{
    if (mon_port < 0 || !clock_ok(m->clock, port_limit(mon_port)) || m->hdisp > 4096) return 0;
    return !is_panel() || (m->hdisp <= 2048 && panel_rate(m->hdisp, m->vdisp) <= max_rate());
}
static int res_list(struct vmd_screen *s)
{
    u32 off;
    if (src_pipe < 0 || mon_port < 0 || screen_ours(s, &off) || s->bpp != 32) return 0;
    if (on_big(s) || (home.w && s->phys == home.phys)) ;
    else {
        u32 c = rd(PI(src_pipe, DSPCNTR));
        if ((c & DSP_TILED) || rd(PI(src_pipe, DSPSTRIDE)) != s->pitch || rd(PI(src_pipe, DSPLINOFF)) ||
            (off != 0xFFFFFFFF && off != rd(PI(src_pipe, DSPSURF)))) return 0;
        home.phys = s->phys; home.w = s->w; home.h = s->h; home.pitch = s->pitch; home.surf = rd(PI(src_pipe, DSPSURF));
    }
    if (!sink.edid_ok) port_edid(mon_port);                         /* it didn't answer the last time */
    modes_of_sink();
    return n_modes;
}
static int mode_now(struct mode *m)             /* what the monitor runs at */
{
    if (lit) { *m = cur; return 0; }
    if (is_panel()) return -1;
    u32 v = rd(HDMI_PORT(mon_port));
    read_mode(src_pipe, m);
    m->phsync = !!(v & PORT_PHSYNC); m->pvsync = !!(v & PORT_PVSYNC); m->vic = (u8)vic_of(m);
    return 0;
}
static int panel_shows(const struct picture *q)
{
    int p = src_pipe;
    struct mode pm;
    panel_mode(&pm);
    mem_take();
    mem_keep = 1;
    planes_off(p);
    pipe_stop(p);
    wrp(PFIT_CONTROL, 0);
    wr(TR(p, PIPESRC), (q->w - 1) << 16 | (q->h - 1));
    if (q->w != pm.hdisp || q->h != pm.vdisp) {
        u32 a = pm.hdisp * q->h, b = pm.vdisp * q->w;
        wr(PFIT_RATIOS, 0); wrp(PFIT_CONTROL, PFIT_ENABLE | PFIT_PIPE(p) | (a > b ? PFIT_PILLAR : a < b ? PFIT_LETTER : PFIT_AUTO));
        wr(TR(p, BCLRPAT), 0);
    }
    fifo_to(p, 0, q->w, 4, panel_rate(q->w, q->h), pm.htot);
    int e = pipe_start(p);
    if (p == 1) { wr(PRIMSIZE_B, (q->h - 1) << 16 | (q->w - 1)); wr(PRIMPOS_B, 0); wr(PRIMALPHA_B, 0); }
    wr(PI(p, DSPSTRIDE), q->pitch); wr(PI(p, DSPLINOFF), 0);
    wr(PI(p, DSPCNTR), pic_cntr);
    wrp(PI(p, DSPSURF), q->surf);
    src_w = q->w; src_h = q->h;
    say("the panel: %ux%u on %ux%u", q->w, q->h, pm.hdisp, pm.vdisp);
    return e;
}
static int res_try(const struct mode *m, const struct picture *q, int panel)
{
    pic = *q;
    exact = m;
    remode = !panel;
    if (panel) { hdmi_off(); panel_shows(q); }                      /* (off first: it has the fitter) */
    else { mem_take(); mem_keep = 1; }
    int e = hdmi_on_();
    if (!panel) dark = !(rd(HDMI_PORT(mon_port)) & PORT_ENABLE);
    exact = 0; remode = 0;
    return e;
}
static struct mode home_mode;                                       /* before the first change: with the firmware's framebuffer */
static int home_had, home_known;
static int res_set(int w, int h, int hz)
{
    struct vmd_screen was, to;
    struct picture q, old;
    struct mode m, om;
    if (!res_list(&was)) { say("the resolution can't be changed here"); return -1; }
    const struct mode *f = w || h ? mode_find((u32)w, (u32)h, (u32)hz) : home_had ? &home_mode : 0;
    if (!w && !h && !home_known) return 0;                          /* it is as it was */
    if (!f) { say("%dx%d@%d isn't one of the monitor's modes", w, h, hz); return -1; }
    m = *f;
    if (!w && !h) q = home;
    else if (picture_for(m.hdisp, m.vdisp, &q)) return -1;
    old = home; old.w = was.w; old.h = was.h;
    if (on_big(&was)) { old.phys = was.phys; old.pitch = was.pitch; old.surf = BIG_GTT; }
    busy = 1;
    sb_bad = 0;
    rescale();                                                      /* the picture unscaled first */
    scale_off();
    int had = !dark && !mode_now(&om), panel = is_panel();
    if (!home_known) { home_known = 1; home_had = had; if (had) home_mode = om; }
    if (rd(PI(src_pipe, DSPCNTR)) & DSP_ENABLE) pic_cntr = rd(PI(src_pipe, DSPCNTR));      /* (off: a change failed before; as it was then) */
    to = was;
    to.phys = q.phys; to.w = q.w; to.h = q.h; to.pitch = q.pitch;
    int e = K->video_screen(0, &to);
    if (e) say("vmdos can't draw at %ux%u", q.w, q.h);
    else if ((e = res_try(&m, &q, panel)) != 0) {
        say("%ux%u@%u didn't come up: back to what it was", m.hdisp, m.vdisp, refresh(&m));
        K->video_screen(0, &was);
        sb_bad = 0;
        if (had) res_try(&om, &old, panel);
        else if (panel) panel_shows(&old);
    }
    busy = 0;
    rescale();                                                      /* vmdos lays its picture out again */
    if (!e) say("the resolution: %ux%u@%u", m.hdisp, m.vdisp, refresh(&m));
    return e ? -1 : 0;
}
static int res_modes(struct vmd_mode *v, int max)
{
    struct vmd_screen s;
    struct mode now;
    int n = res_list(&s), have = n && !mode_now(&now);
    for (int i = 0; i < n && i < max; i++) {
        const struct mode *m = &modes[i];
        v[i].w = m->hdisp; v[i].h = m->vdisp; v[i].hz = (u16)refresh(m);
        v[i].flags = (u16)((have && now.hdisp == m->hdisp && now.vdisp == m->vdisp && refresh(&now) == refresh(m) && s.w == m->hdisp && s.h == m->vdisp ? 1 : 0) |
                           (sink.have_pref && m->hdisp == sink.pref.hdisp && m->vdisp == sink.pref.vdisp && refresh(m) == refresh(&sink.pref) ? 2 : 0));
    }
    return n < max ? n : max;
}
static const struct vmd_modes moder = { "bswhdmi", res_modes, res_set };

/* ----------------------------------------------------- the commands */
static void parse_args(const char *a)
{
    while (*a) {
        while (*a == ' ') a++;
        if (!strncmp(a, "port=", 5)) {
            want_port = a[5] == 'b' ? 1 : a[5] == 'c' ? 2 : a[5] == 'd' ? 3 : -1;
        } else if (!strncmp(a, "mode=", 5)) {
            char *e;
            want_w = (u16)strtoul(a + 5, &e, 10);
            want_h = (u16)(*e == 'x' ? strtoul(e + 1, &e, 10) : 0);
            want_hz = (u16)(*e == '@' ? strtoul(e + 1, &e, 10) : 0);
            if (!want_w || !want_h) want_w = want_h = want_hz = 0;
        } else if (!strncmp(a, "maxscale=", 9)) {
            u32 v = (u32)strtoul(a + 9, 0, 10);
            if (v >= 100 && v <= 800) max_scale = v;                /* hundredths: 200 = 2x */
        } else if (!strncmp(a, "dvi", 3)) {
            want_dvi = 1;
        } else if (!strncmp(a, "noaudio", 7)) {
            want_noaudio = 1;
        } else if (!strncmp(a, "auto", 4)) {
            want_port = -1; want_w = want_h = want_hz = 0; want_dvi = want_noaudio = 0;
        }
        while (*a && *a != ' ') a++;
    }
}

static int control(int op, void *vbuf, unsigned len)
{
    char *buf = vbuf;
    if (op == VMD_CTL_STATUS) {
        int n = snprintf(buf, len, "bswhdmi: Intel %04x, display clock %u kHz, HDMI %s", gpu_dev, cdclk,
                         lit ? (adopted ? "on (the firmware's picture, our sound)" : "on") : "off");
        if (lit && n < (int)len)
            n += snprintf(buf + n, len - n, ": port %c pipe %c %ux%u@%u \"%s\"", port_name[lport], 'A' + lpipe,
                          cur.hdisp, cur.vdisp, refresh(&cur), sink.name);
        if (n < (int)len) n += snprintf(buf + n, len - n, "%s\r\n", sc_on ? ", GPU scaling" : "");
        for (const char *s = logbuf; *s && n + 3 < (int)len; s++) {
            if (*s == '\n') buf[n++] = '\r';
            buf[n++] = *s;
        }
        buf[n < (int)len ? n : (int)len - 1] = 0;
        return 0;
    }
    if (op == VMD_CTL_SCAN) { snprintf(buf, len, "bswhdmi: nothing to scan (VMMOD bswhdmi on | off | regs)"); return 0; }
    /* VMD_CTL_SET: "on [args]", "off", "regs", or just settings (then on) */
    char cmd[128];
    strncpy(cmd, buf, sizeof cmd - 1);
    cmd[sizeof cmd - 1] = 0;
    for (char *c = cmd; *c; c++) *c = (char)tolower(*c);           /* DOS users type in capitals */
    if (!strncmp(cmd, "off", 3)) {
        int ours = lit && !adopted;
        hdmi_off();
        if (ours) rescale();                                        /* the fitter is free for the panel again */
        snprintf(buf, len, "bswhdmi: HDMI %s off", ours ? "port" : "sound");
        return 0;
    }
    if (!strncmp(cmd, "res", 3)) {                                  /* "res": the modes; "res 1280x720[@60]" */
        char *a = cmd + 3, *e;
        while (*a == ' ' || *a == '=') a++;
        if (*a) {
            int w = (int)strtoul(a, &e, 10), h = *e == 'x' ? (int)strtoul(e + 1, &e, 10) : 0, hz = *e == '@' ? (int)strtoul(e + 1, &e, 10) : 0;
            int r = res_set(w, h, hz);
            snprintf(buf, len, "bswhdmi: %s (VMMOD bswhdmi shows the steps)", r ? "the resolution isn't changed" : "the resolution is changed");
            return r ? 1 : 0;
        }
        struct vmd_mode v[MAXMODES];
        int k = res_modes(v, MAXMODES), n = snprintf(buf, len, "bswhdmi: %s", k ? "the monitor's modes (* now):" : "no monitor whose resolution it can change");
        for (int i = 0; i < k && n < (int)len; i++) n += snprintf(buf + n, len - n, "%s%s%ux%u@%u", i % 5 ? "  " : "\r\n  ", v[i].flags & 1 ? "*" : "", v[i].w, v[i].h, v[i].hz);
        return 0;
    }
    if (!strncmp(cmd, "regs", 4)) {
        int n = 0;
        for (int p = 0; p < 3 && n < (int)len; p++)
            n += snprintf(buf + n, len - n,
                 "%c: CONF %08x SRC %08x HTOT %08x VTOT %08x DPLL %08x STAT %08x\r\n"
                 "   DSP %08x SURF %08x SPR %08x POS %08x SIZE %08x SURF %08x\r\n",
                 'A' + p, rd(PI(p, PIPECONF)), rd(TR(p, PIPESRC)), rd(TR(p, HTOTAL)), rd(TR(p, VTOTAL)), rd(DPLL(p)),
                 rd(PI(p, PIPESTAT)), rd(PI(p, DSPCNTR)), rd(PI(p, DSPSURF)), rd(SP(p, SPCNTR)), rd(SP(p, SPPOS)),
                 rd(SP(p, SPSIZE)), rd(SP(p, SPSURF)));
        if (n < (int)len)
            snprintf(buf + n, len - n,
                 "HDMI %08x %08x %08x DP %08x %08x %08x PFIT %08x\r\n"
                 "AUD ST2 %08x CFG %08x %08x %08x DIP %08x %08x %08x\r\n"
                 "ARB %08x %08x %08x FW %08x %08x %08x %08x %08x HO %08x\r\n"
                 "SELF %08x PHY %08x (wrote %08x) %08x",
                 rd(HDMI_PORT(1)), rd(HDMI_PORT(2)), rd(HDMI_PORT(3)), rd(DP_PORT(1)), rd(DP_PORT(2)), rd(DP_PORT(3)), rd(PFIT_CONTROL),
                 rd(AUD_CNTL_ST2), rd(AUD_CFG(0)), rd(AUD_CFG(1)), rd(AUD_CFG(2)), rd(DIP_CTL(0)), rd(DIP_CTL(1)), rd(DIP_CTL(2)),
                 rd(DSPARB), rd(DSPARB2), rd(DSPARB3), rd(DSPFW1), rd(DSPFW2), rd(DSPFW7), rd(DSPFW8), rd(DSPFW9), rd(DSPHOWM),
                 rd(FW_SELF), rd(PHY_STATUS), phy_ctl, rd(DPIO_PHY_STATUS));
        return 0;
    }
    parse_args(!strncmp(cmd, "on", 2) ? cmd + 2 : cmd);
    sb_bad = 0;
    int e = hdmi_on();
    rescale();
    snprintf(buf, len, "bswhdmi: %s (VMMOD bswhdmi shows the steps)", !e ? "HDMI on" : "nothing new on the HDMI port");
    return e ? 1 : 0;
}

/* ---------------------------------------------------------------- init */
static int bsw_init(const struct vmd_kapi *k)
{
    if (vmdlib_init(k, 64 << 10)) return 1;
    u32 id = K->pci_read(&gpu, 0), hid = K->pci_read(&host, 0);
    gpu_dev = (u16)(id >> 16);
    if ((id & 0xFFFF) != 0x8086 || (gpu_dev & 0xFFFC) != 0x22B0) {
        printf("bswhdmi: 00:02.0 is %04x:%04x, not Braswell/Cherry Trail graphics (8086:22b0-22b3)%s\n", id & 0xFFFF, gpu_dev,
               hid == 0x22808086 ? ": is it turned off in the firmware's setup?" : "");
        vmdlib_exit();
        return VMD_ERR_NODEV;
    }
    K->pci_d0(&gpu);
    mmio = (volatile u8 *)K->map_bar(&gpu, 0, 2 << 20);
    if (!mmio) { printf("bswhdmi: can't map the GPU's registers\n"); vmdlib_exit(); return 2; }
    K->pci_write(&gpu, 0x04, (K->pci_read(&gpu, 0x04) & 0xFFFF) | 0x06);   /* memory, bus master */
    cdclk = read_cdclk();
    say("Intel %04x revision %02x, host bridge %04x revision %02x, display clock %u kHz", gpu_dev, K->pci_read(&gpu, 0x08) & 0xFF,
        hid >> 16, K->pci_read(&host, 0x08) & 0xFF, cdclk);
    read_vbt();
    if (KAPI_HAS(set_control)) K->set_control(control);
    if (hdmi_on()) say("no HDMI sound now; VMMOD bswhdmi on [port=b|c|d] [mode=WxH[@Hz]] [dvi] [noaudio] tries again");
    if (KAPI_HAS(video_modes)) K->video_modes(&moder);
    if (KAPI_HAS(video_screen)) rescale();                          /* scale=gpu: the panel fitter scales */
    return 0;                                                       /* loaded either way: it can try again */
}

const struct vmd_module vmd_module = { VMD_MAGIC, VMD_ABI, "bswhdmi", "Intel Braswell HDMI: picture, sound and GPU scaling", 0, bsw_init };
