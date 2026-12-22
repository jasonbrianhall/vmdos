/* HSWHDMI.VMD: the HDMI port of Intel Haswell graphics (HD Graphics
   4200/4400/4600/5000, Iris 5100/Pro 5200: 8086:04xx, 0Axx, 0Cxx, 0Dxx)
   and Broadwell (HD Graphics 5300-6000, Iris 6100/Pro 6200: 8086:16xx),
   lit after boot, with its sound.

   Broadwell has Haswell's display but for: the display clock's steps, the
   HDMI signal levels, IPS switched by the power unit (a mailbox), a bigger
   level 0 watermark, dithering in a register of its own, and a fitter tied
   to its pipe, pipe A's not needing the power well (is_bdw below). None of
   it tried on a real Broadwell yet.

   A laptop's firmware (GOP) lights only the built-in panel. This module
   turns the HDMI port on as Linux's i915 would (v4.19: haswell_crtc_enable,
   intel_ddi.c, intel_dpll_mgr.c, intel_audio.c, intel_hdmi.c, intel_pm.c),
   for one port and one mode, and shows the panel's picture on it: a second
   pipe (B, or C) scans out the very surface the panel's plane does (the
   framebuffer vmdos draws in), its panel fitter scaling it to the HDMI
   mode with the picture's shape kept. Nothing in vmdos's video changes.

     VBT        which DDI port is HDMI (B/C/D), its DDC pin, its signal
                level (the VBT in the ACPI OpRegion: PCI config FCh)
     EDID       over GMBUS: the monitor's modes, whether it's HDMI (not
                DVI), its audio (the ELD the HD Audio codec will report)
     mode       mode=WxH[@Hz] if given, else the monitor's preferred mode,
                else 1080p60 / 720p60 / 1024x768 / 640x480 as it allows
                (at most the display clock and HDMI 1.4's 300 MHz)
     power      the display power well (pipes B/C, DDI B-D, audio)
     clocks     a free WRPLL for the pixel clock (LCPLL 2700 MHz reference)
     port       the HDMI signal level, the pipe's clock, the AVI InfoFrame,
                the transcoder in HDMI mode, the panel fitter, watermarks
                (the low-power ones off: they were set for one pipe)
     audio      the ELD written, "ELD valid" and the audio output on for
                the pipe; then vmdos's HD Audio code (the controller in the
                GPU, 8086:0A0C ...) is told the display clock and looks
                again (vmd_kapi.audio_rescan): the HDMI output shows up as
                one more sound output (Ctrl+Shift+F2, or audio=hdmi to go
                straight to it)

   VMMOD LOAD hswhdmi       load it: it lights the first HDMI port with a
                            monitor, in the monitor's preferred mode
   VMMOD hswhdmi            what it found, did and the steps' log
   VMMOD hswhdmi on [port=b|c|d] [mode=1280x720[@60]] [dvi] [noaudio] [noswap] [auto]
                            (again) with these: another port or mode, DVI
                            mode (no InfoFrames, no sound), no sound; noswap:
                            HDMI on pipe B, the panel left on pipe A (by
                            default the HDMI screen gets pipe A, whose
                            fitter GPU-scales cleanly, the panel pipe B); auto
                            forgets the earlier ones
   VMMOD hswhdmi off        HDMI off (the low-power watermarks back)
   VMMOD hswhdmi res        the monitor's resolutions; res 1280x720[@60]: that
                            one, and vmdos draws at that size (DESK's Settings
                            has them too)
   VMMOD hswhdmi regs       the registers it set, as they read now
   VMMOD hswhdmi on maxscale=250   GPU scaling stretches up to 2.5x (200)
                            on pipe A (200: past it the picture shears, so
                            vmdos draws it larger); maxscaleb= on pipes B/C
                            (200, as pipe A)

   It also offers vmdos its panel fitter for scaling (vmd_kapi.video_scaler):
   with scale=gpu, or Ctrl+Shift+F8's "GPU scaling" step, vmdos draws the
   picture at the VGA's size and the card stretches it (on the panel and
   the HDMI screen), smoothly: no CPU spent scaling. With both screens lit,
   Ctrl+Shift+F8's GPU step is three: both screens, the panel only, the
   HDMI screen only (the other one blanked).

   The registers are Linux's (i915_reg.h); nothing here was tested on
   every Haswell. Every step goes to the kernel log (DMESG). */
#include "../vmdlib.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

/* ------------------------------------------------------------ registers */
#define LCPLL_CTL               0x130040
#define  LCPLL_CLK_FREQ_MASK    (3u << 26)
#define  LCPLL_CLK_FREQ_450     (0u << 26)
#define  LCPLL_CD_SOURCE_FCLK   (1u << 21)
#define FUSE_STRAP              0x42014
#define  HSW_CDCLK_LIMIT        (1u << 24)
#define MCH_SSKPD               0x145D10            /* MCHBAR mirror + 5D10h (64 bits) */
#define SFUSE_STRAP             0xC2014
#define  SFUSE_DDIB             (1u << 2)
#define  SFUSE_DDIC             (1u << 1)
#define  SFUSE_DDID             (1u << 0)

#define PWR_WELL_CTL2           0x45404             /* the driver's request */
#define  PWR_WELL_REQ           (1u << 31)
#define  PWR_WELL_STATE         (1u << 30)

#define WM0_PIPE(p)             ((p) == 2 ? 0x45200u : 0x45100u + 4u * (p))
#define WM_LP(n)                (0x45108u + 4u * ((n) - 1))   /* n = 1..3 */
#define  WM_LP_EN               (1u << 31)
#define PIPE_WM_LINETIME(p)     (0x45270u + 4u * (p))

#define WRPLL_CTL(i)            (0x46040u + 0x20u * (i))
#define  WRPLL_ENABLE           (1u << 31)
#define  WRPLL_REF_LCPLL        (3u << 28)
#define PORT_CLK_SEL(port)      (0x46100u + 4u * (port))
#define  PORT_CLK_SEL_WRPLL(i)  (((i) + 4u) << 29)
#define  PORT_CLK_SEL_NONE      (7u << 29)
#define TRANS_CLK_SEL(t)        (0x46140u + 4u * (t))
#define  TRANS_CLK_SEL_PORT(x)  (((x) + 1u) << 29)

#define DDI_BUF_CTL(port)       (0x64000u + 0x100u * (port))
#define  DDI_BUF_ENABLE         (1u << 31)
#define  DDI_BUF_PORT_REVERSAL  (1u << 16)
#define  DDI_BUF_IS_IDLE        (1u << 7)
#define DDI_BUF_TRANS_LO(port, i) (0x64E00u + 0x60u * (port) + 8u * (i))
#define DDI_BUF_TRANS_HI(port, i) (DDI_BUF_TRANS_LO(port, i) + 4)

/* transcoder (A/B/C = 0/1/2) and pipe registers */
#define TR(t, a)                ((a) + 0x1000u * (t))
#define HTOTAL                  0x60000
#define HBLANK                  0x60004
#define HSYNC                   0x60008
#define VTOTAL                  0x6000C
#define VBLANK                  0x60010
#define VSYNC                   0x60014
#define PIPESRC                 0x6001C
#define VSYNCSHIFT              0x60028
#define PIPE_MULT               0x6002C
#define DIP_CTL                 0x60200
#define  DIP_EN_VSC             (1u << 20)
#define  DIP_EN_GCP             (1u << 16)
#define  DIP_EN_AVI             (1u << 12)
#define  DIP_EN_VS              (1u << 8)
#define  DIP_EN_GMP             (1u << 4)
#define  DIP_EN_SPD             (1u << 0)
#define  DIP_EN_ALL             (DIP_EN_VSC | DIP_EN_GCP | DIP_EN_AVI | DIP_EN_VS | DIP_EN_GMP | DIP_EN_SPD)
#define DIP_AVI_DATA            0x60220
#define DDI_FUNC_CTL            0x60400
#define DDI_FUNC_CTL_EDP        0x6F400
#define  DDI_FUNC_ENABLE        (1u << 31)
#define  DDI_FUNC_PORT(x)       ((u32)(x) << 28)
#define  DDI_FUNC_PORT_MASK     (7u << 28)
#define  DDI_FUNC_MODE_HDMI     (0u << 24)
#define  DDI_FUNC_MODE_DVI      (1u << 24)
#define  DDI_FUNC_BPC_8         (0u << 20)
#define  DDI_FUNC_PVSYNC        (1u << 17)
#define  DDI_FUNC_PHSYNC        (1u << 16)
#define  DDI_FUNC_EDP_INPUT(v)  (((v) >> 12) & 7)
#define PIPEDSL(p)              (0x70000u + 0x1000u * (p))
#define PIPECONF(t)             (0x70008u + 0x1000u * (t))
#define PIPECONF_EDP            0x7F008
#define  PIPECONF_ENABLE        (1u << 31)
#define  PIPECONF_ACTIVE        (1u << 30)
#define CURCNTR(p)              (0x70080u + 0x1000u * (p))
#define DSPCNTR(p)              (0x70180u + 0x1000u * (p))
#define  DSP_ENABLE             (1u << 31)
#define  DSP_GAMMA_ENABLE       (1u << 30)
#define  DSP_FORMAT(v)          (((v) >> 26) & 0xF)
#define  DSP_PIPE_CSC_ENABLE    (1u << 24)
#define  DSP_TILED              (1u << 10)
#define DSPSTRIDE(p)            (0x70188u + 0x1000u * (p))
#define DSPSURF(p)              (0x7019Cu + 0x1000u * (p))
#define DSPOFFSET(p)            (0x701A4u + 0x1000u * (p))
#define IPS_CTL                 0x43408             /* Haswell ULT: pipe A's pixel store (Intermediate Pixel Storage) */
#define  IPS_ENABLE             (1u << 31)
#define  IPS_PCODE_CONTROL      (1u << 30)          /* Broadwell: the power unit does it */
#define PCODE_MAILBOX           0x138124
#define  PCODE_READY            (1u << 31)          /* busy, from our side */
#define  PCODE_IPS_CONTROL      0x19
#define PCODE_DATA              0x138128
#define PCODE_DATA1             0x13812C
#define PIPEMISC(p)             (0x70030u + 0x1000u * (p))   /* Broadwell: bits a color, dithering */
#define PF_CTL(p)               (0x68080u + 0x800u * (p))
#define  PF_ENABLE              (1u << 31)
#define  PF_PIPE_SEL(p)         ((u32)(p) << 29)
#define  PF_FILTER_MED_3x3      (1u << 23)
#define PF_WIN_POS(p)           (0x68070u + 0x800u * (p))
#define PF_WIN_SZ(p)            (0x68074u + 0x800u * (p))

/* audio, per pipe */
#define AUD_CFG(p)              (0x65000u + 0x100u * (p))
#define  AUD_N_VALUE_INDEX      (1u << 29)
#define  AUD_N_PROG_ENABLE      (1u << 28)
#define  AUD_PIXCLK_MASK        (0xFu << 16)
#define AUD_M_CTS(p)            (0x65028u + 0x100u * (p))
#define  AUD_M_CTS_M_VALUE_INDEX (1u << 21)
#define  AUD_M_CTS_M_PROG_ENABLE (1u << 20)
#define AUD_EDID_DATA(p)        (0x65050u + 0x100u * (p))
#define AUD_DIP_ELD_CTRL(p)     (0x650B4u + 0x100u * (p))
#define  ELD_ADDRESS_MASK       (0x1Fu << 5)
#define AUD_PIN_ELD_CP_VLD      0x650C0
#define  AUDIO_OUTPUT_ENABLE(p) ((1u << 2) << ((p) * 4))
#define  AUDIO_ELD_VALID(p)     ((1u << 0) << ((p) * 4))

/* GMBUS (DDC), PCH */
#define GMBUS0                  0xC5100
#define  GMBUS_RATE_100KHZ      (0u << 8)
#define GMBUS1                  0xC5104
#define  GMBUS_SW_CLR_INT       (1u << 31)
#define  GMBUS_SW_RDY           (1u << 30)
#define  GMBUS_CYCLE_WAIT       (1u << 25)
#define  GMBUS_CYCLE_INDEX      (2u << 25)
#define  GMBUS_CYCLE_STOP       (4u << 25)
#define GMBUS2                  0xC5108
#define  GMBUS_HW_WAIT_PHASE    (1u << 14)
#define  GMBUS_HW_RDY           (1u << 11)
#define  GMBUS_SATOER           (1u << 10)
#define  GMBUS_ACTIVE           (1u << 9)
#define GMBUS3                  0xC510C
#define GMBUS4                  0xC5110
#define GMBUS5                  0xC5120

static const char *const port_name = "ABCDE";

/* --------------------------------------------------------------- state */
static volatile u8 *mmio;
static const struct vmd_pci gpu = { 0, 2, 0 };
static u16 gpu_dev;
static u32 cdclk;                                   /* kHz */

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

/* what was asked (load line, "on") */
static int want_port = -1, want_dvi, want_noaudio;
static int pipe_swap = 1;              /* HDMI on pipe A, the panel moved to pipe B (noswap: as the firmware had it) */
static u16 want_w, want_h, want_hz;

/* what is lit */
static int lit, lport = -1, lpipe = -1, lpll = -1, src_pipe = -1;
                                        /* adopted: lit by the firmware: only its audio is ours */
static u32 src_w, src_h;
static u32 hw_x, hw_y, hw_w, hw_h;      /* our HDMI pipe: where the whole framebuffer goes on it */
static int hfit;                        /* ... through its panel fitter */
/* GPU scaling (vmd_kapi.video_scaler) */
static int sc_on;
static u32 sc_a[8];                     /* what video.c asked: sx sy sw sh dx dy dw dh */
static u32 full_w, full_h;              /* the framebuffer: the panel pipe's source before scaling */
static u32 o_pf_ctl, o_pf_pos, o_pf_sz, o_off, o_edp, o_ips;   /* the panel pipe as it was */
/* The most the fitter stretches, in hundredths: past about 2x the HDMI
   picture came out of step (2.25x/2.7x broke, 1.92x and 1.4x were fine);
   vmdos then draws the picture larger. VMMOD hswhdmi maxscale=n */
static u32 max_scale = 200;                                        /* past it pipe A shears too: drawn larger */
/* Pipes B and C have a smaller fitter (Ivy Bridge on: 3x3 only): the HDMI
   mirror on pipe B came out sheared at 1.8x-2.25x, right at 1.4x; pipe A
   was right at 2x on either screen. Same limit as pipe A by default (GPU
   scaling stays on; close the lid for a clean HDMI picture, on pipe A);
   VMMOD hswhdmi on maxscaleb=150 to have vmdos scale the mirror instead. */
static u32 max_scale_b = 200;                                      /* as pipe A: GPU scaling stays the card's */
static int show_sel;                    /* Ctrl+Shift+F8: 0 both screens, 1 the panel only, 2 the HDMI one only */
static u32 sel_cntr[3];                 /* a blanked screen's plane, to turn back on */
static struct mode cur;
static u32 saved_lp[3];
static int lp_saved;

/* the log, for VMMOD hswhdmi (and the kernel log) */
static char logbuf[1600];
static unsigned loglen;

static void say(const char *fmt, ...)
{
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    printf("hswhdmi: %s\n", line);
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

#ifdef HSWHDMI_TEST                    /* tests/hswhdmi: a fake register file */
u32 test_rd(u32 r);
void test_wr(u32 r, u32 v);
static inline u32 rd(u32 r) { return test_rd(r); }
static inline void wr(u32 r, u32 v) { test_wr(r, v); }
#else
static inline u32 rd(u32 r) { return *(volatile u32 *)(mmio + r); }
static inline void wr(u32 r, u32 v) { *(volatile u32 *)(mmio + r) = v; }
#endif
static inline void wrp(u32 r, u32 v) { wr(r, v); (void)rd(r); }
static inline u64 rd64(u32 r) { return rd(r) | (u64)rd(r + 4) << 32; }
#ifdef HSWHDMI_TEST
static inline u8 inb(u16 port) { (void)port; return 0x67; }
static inline void outb(u16 port, u8 v) { (void)port; (void)v; }
#else
static inline u8 inb(u16 port) { u8 v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline void outb(u16 port, u8 v) { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port)); }
#endif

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

/* ------------------------------------------------------------ the chip */
static int is_haswell(u16 dev)
{
    u16 hi = dev & 0xFF00;
    return hi == 0x0400 || hi == 0x0A00 || hi == 0x0C00 || hi == 0x0D00;
}
static int is_ult(u16 dev) { return (dev & 0xFF00) == 0x0A00; }
static int is_broadwell(u16 dev)                    /* Linux: INTEL_BDW_IDS */
{
    u16 k = dev & 0xF;
    return (dev & 0xFFC0) == 0x1600 && (k == 2 || k == 6 || k == 0xA || k == 0xB || k == 0xD || k == 0xE);
}
static int is_bdw;

/* The fitter's control: Ivy Bridge and Haswell say whose it is */
static u32 pf_on(int p) { return PF_ENABLE | PF_FILTER_MED_3x3 | (is_bdw ? 0 : PF_PIPE_SEL(p)); }

/* Linux: hsw_get_cdclk, bdw_get_cdclk */
static u32 read_cdclk(void)
{
    u32 lcpll = rd(LCPLL_CTL);
    if (lcpll & LCPLL_CD_SOURCE_FCLK) return 800000;
    if (rd(FUSE_STRAP) & HSW_CDCLK_LIMIT) return 450000;
    if ((lcpll & LCPLL_CLK_FREQ_MASK) == LCPLL_CLK_FREQ_450) return 450000;
    if (is_bdw) {
        u32 f = (lcpll & LCPLL_CLK_FREQ_MASK) >> 26;
        return f == 1 ? 540000 : f == 2 ? 337500 : 675000;
    }
    if (is_ult(gpu_dev)) return 337500;
    return 540000;
}

/* ---------------------------------------------------------------- VBT */
static void vbt_defaults(void)
{
    static const int pins[5] = { 0, 5, 4, 6, 0 };   /* GMBUS_PIN_DPB, DPC, DPD */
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
        if (vp->dvi && c[19]) vp->ddc_pin = c[19];               /* GMBUS pin, as is on Haswell */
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

static const struct mode *exact;                                    /* resolution(): this very one */
static int pick_mode(u32 limit, struct mode *out)
{
    if (exact) { *out = *exact; return 0; }
    /* what was asked: the preferred timing if it matches, else one it knows */
    if (want_w) {
        if (sink.have_pref && sink.pref.hdisp == want_w && sink.pref.vdisp == want_h && !sink.pref.interlace &&
            (!want_hz || refresh(&sink.pref) == want_hz) && sink.pref.clock <= limit) {
            *out = sink.pref; out->vic = (u8)vic_of(out); return 0;
        }
        for (int i = 0; i < NKNOWN; i++)
            if (known[i].hdisp == want_w && known[i].vdisp == want_h && (!want_hz || refresh(&known[i]) == want_hz) &&
                known[i].clock <= limit) { *out = known[i]; return 0; }
        say("mode %ux%u%s%u: not one it knows within %u kHz; picking another", want_w, want_h, want_hz ? "@" : "",
            want_hz, limit);
    }
    if (sink.have_pref && !sink.pref.interlace && sink.pref.clock <= limit && sink.pref.htot && sink.pref.vtot) {
        *out = sink.pref; out->vic = (u8)vic_of(out); return 0;
    }
    static const int order[] = { 16, 4, 31, 19 };
    for (unsigned k = 0; k < sizeof order / sizeof order[0]; k++)
        for (int i = 0; i < NKNOWN; i++)
            if (known[i].vic == order[k] && (sink_has_vic(order[k]) || !sink.edid_ok) && known[i].clock <= limit) {
                *out = known[i]; return 0;
            }
    for (int i = 0; i < NKNOWN; i++)
        if ((known[i].vic == 0 || known[i].vic == 1) && known[i].clock <= limit) { *out = known[i]; return 0; }
    return -1;
}

/* The monitor's modes and a framebuffer for them. Haswell's GTT: 32-bit
   entries 2 MB into BAR 0; Broadwell's: 64-bit ones, 8 MB into it */
#define GTT_64          (is_bdw)
#define GTT_BAR_OFF     (is_bdw ? 8u << 20 : 2u << 20)
#define GTT_GGMS        (is_bdw ? 6 : 8)
#define GTT_PTE         u64
#define GTT_ENTRY(a)    ((a) | (is_bdw ? 0x1Bu : 1u))
#ifdef HSWHDMI_TEST
#define INTELRES_TEST
#endif
#include "../intelres.h"
static int mon_port = -1;                                           /* the port with the monitor sink is about */
static int remode;                                                  /* ... on the pipe the firmware lit for the monitor */
static u32 pic_cntr;                                                /* the plane's format, before */
static struct picture pic;                                          /* ... showing this */

/* ---------------------------------------------------------------- WRPLL */
/* Linux: hsw_ddi_calculate_wrpll and its helpers, as they are */
#define LC_FREQ 2700
#define LC_FREQ_2K ((u64)LC_FREQ * 2000)
#define P_MIN 2
#define P_MAX 64
#define P_INC 2
#define REF_MIN 48
#define REF_MAX 400
#define VCO_MIN 2400
#define VCO_MAX 4800
struct rnp { unsigned p, n2, r2; };

static unsigned wrpll_budget(u32 clock_hz)
{
    switch (clock_hz) {
    case 25175000: case 25200000: case 27000000: case 27027000: case 37762500: case 37800000:
    case 40500000: case 40541000: case 54000000: case 54054000: case 59341000: case 59400000:
    case 72000000: case 74176000: case 74250000: case 81000000: case 81081000: case 89012000:
    case 89100000: case 108000000: case 108108000: case 111264000: case 111375000: case 148352000:
    case 148500000: case 162000000: case 162162000: case 222525000: case 222750000: case 296703000:
    case 297000000:
        return 0;
    case 233500000: case 245250000: case 247750000: case 253250000: case 298000000:
        return 1500;
    case 169128000: case 169500000: case 179500000: case 202000000:
        return 2000;
    case 256250000: case 262500000: case 270000000: case 272500000: case 273750000: case 280750000:
    case 281250000: case 286000000: case 291750000:
        return 4000;
    case 267250000: case 268500000:
        return 5000;
    default:
        return 1000;
    }
}
static u64 absdiff(u64 a, u64 b) { return a > b ? a - b : b - a; }
static void wrpll_update(u64 freq2k, unsigned budget, unsigned r2, unsigned n2, unsigned p, struct rnp *best)
{
    if (best->p == 0) { best->p = p; best->n2 = n2; best->r2 = r2; return; }
    u64 a = freq2k * budget * p * r2;
    u64 b = freq2k * budget * best->p * best->r2;
    u64 diff = absdiff(freq2k * p * r2, LC_FREQ_2K * n2);
    u64 diff_best = absdiff(freq2k * best->p * best->r2, LC_FREQ_2K * best->n2);
    u64 c = 1000000 * diff, d = 1000000 * diff_best;
    if (a < c && b < d) {
        if (best->p * best->r2 * diff < p * r2 * diff_best) { best->p = p; best->n2 = n2; best->r2 = r2; }
    } else if (a >= c && b < d) {
        best->p = p; best->n2 = n2; best->r2 = r2;
    } else if (a >= c && b >= d) {
        if (n2 * best->r2 * best->r2 > best->n2 * r2 * r2) { best->p = p; best->n2 = n2; best->r2 = r2; }
    }
}
static void wrpll_calc(u32 clock_hz, unsigned *r2_out, unsigned *n2_out, unsigned *p_out)
{
    u64 freq2k = clock_hz / 100;
    struct rnp best = { 0, 0, 0 };
    unsigned budget = wrpll_budget(clock_hz);
    if (freq2k == 5400000) { *n2_out = 2; *p_out = 1; *r2_out = 2; return; }
    for (unsigned r2 = LC_FREQ * 2 / REF_MAX + 1; r2 <= LC_FREQ * 2 / REF_MIN; r2++)
        for (unsigned n2 = VCO_MIN * r2 / LC_FREQ + 1; n2 <= VCO_MAX * r2 / LC_FREQ; n2++)
            for (unsigned p = P_MIN; p <= P_MAX; p += P_INC)
                wrpll_update(freq2k, budget, r2, n2, p, &best);
    *n2_out = best.n2; *p_out = best.p; *r2_out = best.r2;
}

/* ---------------------------------------------------- HDMI signal level */
/* Linux: hsw_ddi_translations_hdmi; entry 9 of the port's table is HDMI's */
static const u32 hsw_hdmi_trans[12][2] = {
    { 0x00FFFFFF, 0x0006000E }, { 0x00E79FFF, 0x000E000C }, { 0x00D75FFF, 0x0005000A },
    { 0x00FFFFFF, 0x0005000A }, { 0x00E79FFF, 0x001D0007 }, { 0x00D75FFF, 0x000C0004 },
    { 0x00FFFFFF, 0x00040006 }, { 0x80E79FFF, 0x00030002 }, { 0x00FFFFFF, 0x00140005 },
    { 0x00FFFFFF, 0x000C0004 }, { 0x00FFFFFF, 0x001C0003 }, { 0x80FFFFFF, 0x00030002 },
};

/* Linux: bdw_ddi_translations_hdmi */
static const u32 bdw_hdmi_trans[10][2] = {
    { 0x00FFFFFF, 0x0007000E }, { 0x00D75FFF, 0x000E000A }, { 0x00BEFFFF, 0x00140006 },
    { 0x00FFFFFF, 0x0009000D }, { 0x00FFFFFF, 0x000E000A }, { 0x00D7FFFF, 0x00140006 },
    { 0x80CB2FFF, 0x001B0002 }, { 0x00FFFFFF, 0x00140006 }, { 0x80E79FFF, 0x001B0002 },
    { 0x80FFFFFF, 0x001B0002 },
};

/* ----------------------------------------------------------------- IPS */
/* Linux: hsw_disable_ips, hsw_enable_ips, sandybridge_pcode_write. On
   Broadwell IPS_CTL needn't say what the mailbox did: off is asked for
   whatever it reads, and it comes back on only if it read as on. */
static int pcode_write(u32 cmd, u32 v)
{
    if (rd(PCODE_MAILBOX) & PCODE_READY) { say("the power unit is busy"); return -1; }
    wr(PCODE_DATA, v);
    wr(PCODE_DATA1, 0);
    wrp(PCODE_MAILBOX, PCODE_READY | cmd);
    if (wait_bits(PCODE_MAILBOX, PCODE_READY, 0, 2000)) { say("the power unit doesn't answer"); return -1; }
    return 0;
}
static void ips_off(void)
{
    if (is_bdw) {
        pcode_write(PCODE_IPS_CONTROL, 0);
        if (wait_bits(IPS_CTL, IPS_ENABLE, 0, 100000)) say("IPS won't go off (%08x)", rd(IPS_CTL));
    } else {
        if (!(rd(IPS_CTL) & IPS_ENABLE)) return;
        wrp(IPS_CTL, 0);
    }
    mdelay(20);                                                     /* a frame */
}
static void ips_on(void)
{
    mdelay(20);
    if (is_bdw) { pcode_write(PCODE_IPS_CONTROL, IPS_ENABLE | IPS_PCODE_CONTROL); return; }
    wrp(IPS_CTL, IPS_ENABLE);
    wait_bits(IPS_CTL, IPS_ENABLE, IPS_ENABLE, 50000);
}

/* ------------------------------------------------------------- the AVI */
static void write_avi(int t, const struct mode *m)
{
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
    u32 ctl = rd(TR(t, DIP_CTL)) & ~DIP_EN_AVI;
    wr(TR(t, DIP_CTL), ctl);
    for (int i = 0; i < 32; i += 4)
        wr(TR(t, DIP_AVI_DATA) + (u32)i, (u32)(b[i] | b[i + 1] << 8 | b[i + 2] << 16 | (u32)b[i + 3] << 24));
    wrp(TR(t, DIP_CTL), ctl | DIP_EN_AVI);
}

/* ---------------------------------------------------------------- audio */
static u32 aud_pixclk(u32 clock)
{
    static const u32 c[] = { 25175, 25200, 27000, 27027, 54000, 54054, 74176, 74250, 148352, 148500 };
    for (u32 i = 0; i < sizeof c / sizeof c[0]; i++) if (c[i] == clock) return i << 16;
    return 1u << 16;                                                /* 25.2 MHz: bspec's default */
}

/* Linux: hsw_audio_codec_enable, hsw_hdmi_audio_config_update (N automatic) */
static void audio_on(int p, u32 clock)
{
    u32 t = rd(AUD_PIN_ELD_CP_VLD);
    t |= AUDIO_OUTPUT_ENABLE(p);
    t &= ~AUDIO_ELD_VALID(p);
    wr(AUD_PIN_ELD_CP_VLD, t);
    wr(AUD_DIP_ELD_CTRL(p), rd(AUD_DIP_ELD_CTRL(p)) & ~ELD_ADDRESS_MASK);
    for (int i = 0; i < sink.eld_len / 4; i++)
        wr(AUD_EDID_DATA(p), (u32)(sink.eld[i * 4] | sink.eld[i * 4 + 1] << 8 | sink.eld[i * 4 + 2] << 16 |
                                   (u32)sink.eld[i * 4 + 3] << 24));
    wr(AUD_PIN_ELD_CP_VLD, rd(AUD_PIN_ELD_CP_VLD) | AUDIO_ELD_VALID(p));
    u32 cfg = rd(AUD_CFG(p));
    cfg &= ~(AUD_N_VALUE_INDEX | AUD_PIXCLK_MASK | AUD_N_PROG_ENABLE);
    cfg |= aud_pixclk(clock);
    wr(AUD_CFG(p), cfg);
    wr(AUD_M_CTS(p), rd(AUD_M_CTS(p)) & ~(AUD_M_CTS_M_PROG_ENABLE | AUD_M_CTS_M_VALUE_INDEX));
    say("audio: ELD (%d bytes) to pipe %c, pixel clock code %u", sink.eld_len, 'A' + p, aud_pixclk(clock) >> 16);
}
static void audio_off(int p)
{
    u32 cfg = rd(AUD_CFG(p));
    cfg &= ~(AUD_N_VALUE_INDEX | (0xFFu << 20) | (0xFFFu << 4));
    cfg |= AUD_N_PROG_ENABLE;
    wr(AUD_CFG(p), cfg);
    wr(AUD_PIN_ELD_CP_VLD, rd(AUD_PIN_ELD_CP_VLD) & ~(AUDIO_ELD_VALID(p) | AUDIO_OUTPUT_ENABLE(p)));
}

static int scale_set(void);
static int move_panel(int to);
static void screens_changed(void);
static int screen_select(int which);
static void plane_shown(int p, int on);
static int adopted, lp_keep;            /* lp_keep: the low-power watermarks aren't for what the panel's pipe shows now */

/* ----------------------------------------------------------- the panel */
/* The pipe whose plane is on (what the firmware lit; vmdos draws there) */
static int find_source(void)
{
    for (int p = 0; p < 3; p++)
        if (rd(DSPCNTR(p)) & DSP_ENABLE) {
            u32 s = rd(TR(p, PIPESRC));
            src_w = ((s >> 16) & 0x1FFF) + 1;
            src_h = (s & 0x1FFF) + 1;
            if (sc_on) { src_w = full_w; src_h = full_h; }       /* scaled now: its size before */
            else { full_w = src_w; full_h = src_h; }
            return p;
        }
    return -1;
}
static int pipe_busy(int p)
{
    if (rd(PIPECONF(p)) & PIPECONF_ENABLE) return 1;
    u32 e = rd(DDI_FUNC_CTL_EDP);
    if ((e & DDI_FUNC_ENABLE) && (rd(PIPECONF_EDP) & PIPECONF_ENABLE)) {
        int in = DDI_FUNC_EDP_INPUT(e);
        int ep = in == 5 ? 1 : in == 6 ? 2 : 0;
        if (ep == p) return 1;
    }
    return 0;
}

/* ------------------------------------------------------- the watermarks */
/* Linux: ilk_compute_pri_wm (level 0, method 1), hsw_compute_linetime_wm */
static void watermarks(int p, const struct mode *m, u32 pixel_rate, int cpp)
{
    u64 sskpd = rd64(MCH_SSKPD);
    u32 lat = (u32)(sskpd >> 56) & 0xFF;                            /* 0.1 us */
    if (!lat) lat = (u32)sskpd & 0xF;
    if (!lat) lat = 20;
    u64 bytes = ((u64)pixel_rate * (u32)cpp * lat + 9999) / 10000;
    u32 pri = (u32)((bytes + 63) / 64) + 2;
    if (pri > (is_bdw ? 255u : 127u)) pri = is_bdw ? 255 : 127;     /* level 0's maximum */
    wr(WM0_PIPE(p), pri << 16);
    u32 lt = ((u32)m->htot * 8000 + m->clock / 2) / m->clock;
    u32 ips = ((u32)m->htot * 8000 + cdclk / 2) / cdclk;
    wr(PIPE_WM_LINETIME(p), (ips & 0x1FF) << 16 | (lt & 0x1FF));
    say("watermarks: pipe %c WM0 %u (latency %u.%u us), line time %u", 'A' + p, pri, lat / 10, lat % 10, lt);
}
static void lp_watermarks_off(void)
{
    if (!lp_saved) { for (int n = 1; n <= 3; n++) saved_lp[n - 1] = rd(WM_LP(n)); lp_saved = 1; }
    for (int n = 3; n >= 1; n--) {                                  /* Linux: _ilk_disable_lp_wm, 3 first */
        u32 v = rd(WM_LP(n));
        if (v & WM_LP_EN) wr(WM_LP(n), v & ~WM_LP_EN);
    }
}
static void lp_watermarks_back(void)
{
    if (!lp_saved || lp_keep) return;
    for (int n = 1; n <= 3; n++) wr(WM_LP(n), saved_lp[n - 1]);
    lp_saved = 0;
}

/* --------------------------------------------------------------- power */
static int power_well_on(void)
{
    u32 v = rd(PWR_WELL_CTL2);
    if (!(v & PWR_WELL_REQ)) wr(PWR_WELL_CTL2, v | PWR_WELL_REQ);
    if (wait_bits(PWR_WELL_CTL2, PWR_WELL_STATE, PWR_WELL_STATE, 20000)) {
        say("the display power well won't come on (%08x)", rd(PWR_WELL_CTL2));
        return -1;
    }
    outb(0x3C2, inb(0x3CC));        /* Linux: hsw_power_well_post_enable (VGA MSR, else unclaimed-register errors) */
    return 0;
}

/* ---------------------------------------------------------------- off */
static void hdmi_off(void)
{
    if (!lit) return;
    if (adopted) {                                                  /* the firmware's picture stays */
        audio_off(lpipe);
        say("audio off on pipe %c (the firmware's HDMI picture stays)", 'A' + lpipe);
        lit = adopted = 0; lpipe = lport = -1;
        if (KAPI_HAS(audio_rescan)) K->audio_rescan();
        return;
    }
    if (lpipe >= 0 && lpipe == src_pipe) {                          /* its mode was changed, on the only screen there is */
        audio_off(lpipe);
        say("audio off on pipe %c (the only screen: its picture stays)", 'A' + lpipe);
        lit = 0; lpipe = lport = lpll = -1;
        if (KAPI_HAS(audio_rescan)) K->audio_rescan();
        return;
    }
    int p = lpipe, t = lpipe, port = lport;
    if (lpipe >= 0) {
        audio_off(p);
        wr(DSPCNTR(p), 0); wrp(DSPSURF(p), 0);                      /* the plane */
        wrp(PIPECONF(t), rd(PIPECONF(t)) & ~PIPECONF_ENABLE);       /* the pipe */
        if (wait_bits(PIPECONF(t), PIPECONF_ACTIVE, 0, 100000)) say("off: pipe %c won't stop", 'A' + p);
        wr(TR(t, DDI_FUNC_CTL), rd(TR(t, DDI_FUNC_CTL)) & ~(DDI_FUNC_ENABLE | DDI_FUNC_PORT_MASK));
        wr(PF_CTL(p), 0); wr(PF_WIN_POS(p), 0); wr(PF_WIN_SZ(p), 0);
        wr(TR(t, DIP_CTL), rd(TR(t, DIP_CTL)) & ~DIP_EN_ALL);
        wr(WM0_PIPE(p), 0);
    }
    if (port >= 0) {
        u32 b = rd(DDI_BUF_CTL(port));
        if (b & DDI_BUF_ENABLE) { wr(DDI_BUF_CTL(port), b & ~DDI_BUF_ENABLE); wait_bits(DDI_BUF_CTL(port), DDI_BUF_IS_IDLE, DDI_BUF_IS_IDLE, 1000); }
        if (lpipe >= 0) wr(TRANS_CLK_SEL(t), 0);
        wr(PORT_CLK_SEL(port), PORT_CLK_SEL_NONE);
    }
    if (lpll >= 0) wrp(WRPLL_CTL(lpll), rd(WRPLL_CTL(lpll)) & ~WRPLL_ENABLE);
    lp_watermarks_back();
    if (show_sel) { plane_shown(src_pipe, 1); show_sel = 0; }        /* the panel back on */
    lit = 0; lpipe = lpll = -1;
    screens_changed();
    say("HDMI off (port %c)", port >= 0 ? port_name[port] : '?');
    lport = -1;
    if (KAPI_HAS(audio_rescan)) K->audio_rescan();
}

/* ----------------------------------------------------------------- on */
/* The firmware left the port on: say what feeds it, then shut that down
   (as hdmi_off, for whatever transcoder, pipe and WRPLL it used), so it can
   be lit as here. Not when it is fed from the panel's own pipe. */
static int take_over(int port)
{
    u32 buf = rd(DDI_BUF_CTL(port)), clk = rd(PORT_CLK_SEL(port));
    int t = -1;
    for (int c = 0; c < 3 && t < 0; c++) {
        u32 f = rd(TR(c, DDI_FUNC_CTL));
        if ((f & DDI_FUNC_ENABLE) && (int)((f >> 28) & 7) == port) t = c;
    }
    if (t < 0) {
        say("port %c is on (DDI_BUF_CTL %08x, clock %08x) with no transcoder feeding it: turning it off first",
            port_name[port], buf, clk);
    } else {
        u32 f = rd(TR(t, DDI_FUNC_CTL));
        say("port %c is on: transcoder %c feeds it, %s mode, %ux%u, PIPECONF %08x, plane %08x: taking it over",
            port_name[port], 'A' + t, ((f >> 24) & 7) == 0 ? "HDMI" : ((f >> 24) & 7) == 1 ? "DVI" : "DP",
            (rd(TR(t, HTOTAL)) & 0x1FFF) + 1, (rd(TR(t, VTOTAL)) & 0x1FFF) + 1, rd(PIPECONF(t)), rd(DSPCNTR(t)));
        if (t == src_pipe && !remode) { say("that's the panel's pipe: left alone"); return -1; }
        audio_off(t);
        wr(DSPCNTR(t), 0); wrp(DSPSURF(t), 0);
        wrp(PIPECONF(t), rd(PIPECONF(t)) & ~PIPECONF_ENABLE);
        if (wait_bits(PIPECONF(t), PIPECONF_ACTIVE, 0, 100000)) say("pipe %c won't stop", 'A' + t);
        wr(TR(t, DDI_FUNC_CTL), rd(TR(t, DDI_FUNC_CTL)) & ~(DDI_FUNC_ENABLE | DDI_FUNC_PORT_MASK));
        wr(PF_CTL(t), 0); wr(PF_WIN_POS(t), 0); wr(PF_WIN_SZ(t), 0);
        wr(TR(t, DIP_CTL), rd(TR(t, DIP_CTL)) & ~DIP_EN_ALL);
        wr(TRANS_CLK_SEL(t), 0);
    }
    wr(DDI_BUF_CTL(port), buf & ~DDI_BUF_ENABLE);
    if (wait_bits(DDI_BUF_CTL(port), DDI_BUF_IS_IDLE, DDI_BUF_IS_IDLE, 1000)) say("port %c: its buffer won't go idle", port_name[port]);
    wr(PORT_CLK_SEL(port), PORT_CLK_SEL_NONE);
    u32 sel = clk >> 29;
    if (sel == 4 || sel == 5) {                                     /* a WRPLL: off unless another port uses it */
        int other = 0;
        for (int q = 0; q < 5; q++) if (q != port && rd(PORT_CLK_SEL(q)) == clk) other = 1;
        if (!other) wrp(WRPLL_CTL(sel - 4), rd(WRPLL_CTL(sel - 4)) & ~WRPLL_ENABLE);
    }
    return 0;
}

/* The firmware lit the port itself, in HDMI mode (a laptop with its lid
   closed at boot): its picture is right, only the audio is missing. Keep
   all of it; give the pipe the monitor's ELD and turn its audio on. */
static u32 read_trans(int port, int t, struct mode *mp)              /* the mode transcoder t runs for port: its clock select */
{
    u32 f = rd(TR(t, DDI_FUNC_CTL));
    struct mode m;
    memset(&m, 0, sizeof m);
    m.hdisp = (u16)((rd(TR(t, HTOTAL)) & 0x1FFF) + 1); m.htot = (u16)(((rd(TR(t, HTOTAL)) >> 16) & 0x1FFF) + 1);
    m.hss = (u16)((rd(TR(t, HSYNC)) & 0x1FFF) + 1);    m.hse = (u16)(((rd(TR(t, HSYNC)) >> 16) & 0x1FFF) + 1);
    m.vdisp = (u16)((rd(TR(t, VTOTAL)) & 0x1FFF) + 1); m.vtot = (u16)(((rd(TR(t, VTOTAL)) >> 16) & 0x1FFF) + 1);
    m.vss = (u16)((rd(TR(t, VSYNC)) & 0x1FFF) + 1);    m.vse = (u16)(((rd(TR(t, VSYNC)) >> 16) & 0x1FFF) + 1);
    m.phsync = !!(f & DDI_FUNC_PHSYNC); m.pvsync = !!(f & DDI_FUNC_PVSYNC);
    /* the pixel clock: from its WRPLL (Linux: hsw_ddi_calc_wrpll_link, x2),
       else a mode with the same timings */
    u32 sel = rd(PORT_CLK_SEL(port)) >> 29;
    if (sel == 4 || sel == 5) {
        u32 v = rd(WRPLL_CTL(sel - 4));
        u32 r2 = v & 0xFF, pd = (v >> 8) & 0x3F, n2 = (v >> 16) & 0xFF;
        if (r2 && pd) m.clock = (u32)((u64)LC_FREQ * 200 * n2 / ((u64)pd * r2));
    }
    if (!m.clock) {
        for (int i = 0; i < NKNOWN && !m.clock; i++)
            if (known[i].hdisp == m.hdisp && known[i].vdisp == m.vdisp && known[i].htot == m.htot && known[i].vtot == m.vtot)
                m.clock = known[i].clock;
        if (!m.clock && sink.have_pref && sink.pref.htot == m.htot && sink.pref.vtot == m.vtot) m.clock = sink.pref.clock;
    }
    /* the audio clock table wants Linux's exact values (148352 for 148.35 MHz, ...) */
    static const u32 exact[] = { 25175, 25200, 27000, 27027, 54000, 54054, 74176, 74250, 148352, 148500 };
    for (u32 i = 0; i < sizeof exact / sizeof exact[0]; i++)
        if (m.clock + 2 >= exact[i] && m.clock <= exact[i] + 2) m.clock = exact[i];
    m.vic = (u8)vic_of(&m);
    *mp = m;
    return sel;
}
static int adopt(int port, int t)
{
    struct mode m;
    u32 sel = read_trans(port, t, &m);
    say("port %c: the firmware lit it (transcoder %c, HDMI mode, %ux%u@%u, %u kHz, clock select %u): kept as it is",
        port_name[port], 'A' + t, m.hdisp, m.vdisp, refresh(&m), m.clock, sel);
    if (!(sink.hdmi && sink.audio && sink.eld_len)) { say("the monitor has no audio (or isn't HDMI): nothing to add"); return -1; }
    if (want_noaudio) { say("noaudio: nothing to add"); return -1; }
    if (power_well_on()) return -1;                                 /* the audio controller in the GPU needs it */
    audio_on(t, m.clock);
    cur = m;
    lit = adopted = 1; lport = port; lpipe = t; lpll = -1;
    say("HDMI sound on: port %c, pipe %c (the firmware's picture)", port_name[port], 'A' + t);
    if (KAPI_HAS(audio_rescan)) {
        K->audio_rescan();
        say("sound: vmdos looks for the HDMI output now (Ctrl+Shift+F2 switches to it; audio=hdmi does at boot)");
    }
    return 0;
}

static int ports_to_try(int *list)
{
    int n = 0;
    u32 straps = rd(SFUSE_STRAP);
    for (int port = 1; port <= 3; port++) {
        if (want_port >= 0 && port != want_port) continue;
        int fused = port == 1 ? !!(straps & SFUSE_DDIB) : port == 2 ? !!(straps & SFUSE_DDIC) : !!(straps & SFUSE_DDID);
        if (want_port < 0) {
            if (vbt_ok && !(vports[port].present && vports[port].dvi)) continue;   /* the VBT says: not TMDS */
            if (!vbt_ok && !fused) continue;
        }
        list[n++] = port;
    }
    return n;
}

static u32 port_limit(int port)                                     /* kHz */
{
    u32 limit = 300000;
    if (cdclk < limit) limit = cdclk;
    if (vports[port].max_tmds && (u32)vports[port].max_tmds < limit) limit = (u32)vports[port].max_tmds;
    return limit;
}
static int hdmi_on(void)
{
    if (lit) hdmi_off();
    if (power_well_on()) return -1;

    int seen = find_source();
    if (seen >= 0 || !remode) src_pipe = seen;                      /* (remode, after a mode that failed: none is on) */
    if (src_pipe < 0) { say("no plane is on: nothing to show (is this a UEFI boot with the panel lit?)"); return -1; }
    u32 scntr = remode ? pic_cntr : rd(DSPCNTR(src_pipe));
    int fmt = (int)DSP_FORMAT(scntr);
    int cpp = fmt == 2 ? 1 : (fmt == 5 || fmt == 3 || fmt == 4) ? 2 : fmt == 0xC ? 8 : 4;
    say("the panel: pipe %c, %ux%u, plane format %x (%d bytes a pixel), surface %08x stride %u",
        'A' + src_pipe, src_w, src_h, fmt, cpp, rd(DSPSURF(src_pipe)), rd(DSPSTRIDE(src_pipe)));

    /* which port: one the VBT calls HDMI/DVI with a monitor answering on its
       DDC. One the firmware left on is read too, then taken over. */
    int list[3], n = ports_to_try(list), port = -1;
    for (int i = 0; i < n && port < 0; i++) {
        int pt = list[i];
        if (read_edid(vports[pt].ddc_pin) == 0) port = pt;
        else say("port %c: no monitor answers on DDC pin %d%s", port_name[pt], vports[pt].ddc_pin,
                 rd(DDI_BUF_CTL(pt)) & DDI_BUF_ENABLE ? " (the port is on)" : "");
    }
    if (port >= 0 || !remode) mon_port = port;
    if (remode && port < 0) { say("the monitor doesn't answer"); return -1; }
    if (port >= 0 && (rd(DDI_BUF_CTL(port)) & DDI_BUF_ENABLE)) {
        int ft = -1;
        for (int c = 0; c < 3 && ft < 0; c++) {
            u32 f = rd(TR(c, DDI_FUNC_CTL));
            if ((f & DDI_FUNC_ENABLE) && (int)((f >> 28) & 7) == port) ft = c;
        }
        u32 f = ft >= 0 ? rd(TR(ft, DDI_FUNC_CTL)) : 0;
        if (ft >= 0 && ((f >> 24) & 7) == 0 && (rd(PIPECONF(ft)) & PIPECONF_ENABLE) && !want_dvi && !want_w && !remode)
            return adopt(port, ft);                                 /* HDMI already: add the sound */
        if (take_over(port)) return -1;
    }

    /* Pipe A has the bigger panel fitter: pipes B and C (3x3) shear the
       picture past about 1.5x (GPU scaling), pipe A doesn't at 2x. So the
       HDMI screen gets pipe A, and the panel, whose stretches stay small,
       moves to pipe B (eDP through pipe B: TRANS_DDI_EDP_INPUT_B_ONOFF). */
    if (pipe_swap && src_pipe == 0 && !pipe_busy(1) && !remode) move_panel(1);
    int p = remode ? src_pipe : -1;
    if (remode) { src_w = full_w = pic.w; src_h = full_h = pic.h; }
    for (int c = 0; c <= 2 && p < 0; c++) if (c != src_pipe && !pipe_busy(c)) p = c;
    if (p < 0) { say("pipes B and C are both in use"); return -1; }

    if (port < 0) { say("no HDMI monitor found%s", n ? "" : " (no HDMI port in the VBT)"); return -1; }
    say("port %c: \"%s\" %s, %s%s, EDID %d block%s", port_name[port], sink.name[0] ? sink.name : "?",
        sink.hdmi ? "HDMI" : "DVI", sink.audio ? "audio" : "no audio", sink.qs ? ", range selectable" : "",
        sink.blocks, sink.blocks == 1 ? "" : "s");
    if (sink.have_pref)
        say("its preferred mode: %ux%u@%u (%u kHz)%s", sink.pref.hdisp, sink.pref.vdisp, refresh(&sink.pref),
            sink.pref.clock, sink.pref.interlace ? " interlaced" : "");

    u32 limit = port_limit(port);
    struct mode m;
    if (pick_mode(limit, &m)) { say("no mode within %u kHz", limit); return -1; }
    int hdmi = sink.hdmi && !want_dvi;
    int audio = hdmi && sink.audio && sink.eld_len && !want_noaudio;
    say("mode %ux%u@%u, %u kHz, %csync %cvsync, VIC %u, %s%s", m.hdisp, m.vdisp, refresh(&m), m.clock,
        m.phsync ? '+' : '-', m.pvsync ? '+' : '-', m.vic, hdmi ? "HDMI" : "DVI", audio ? " with audio" : "");

    /* the panel fitter: the panel's picture, its shape kept, centered */
    u32 dw = m.hdisp, dh = m.vdisp, px = 0, py = 0;
    int fit = src_w != m.hdisp || src_h != m.vdisp;
    if (fit) {
        if ((u64)m.hdisp * src_h > (u64)m.vdisp * src_w) dw = (src_w * m.vdisp + src_h / 2) / src_h;
        else dh = (src_h * m.hdisp + src_w / 2) / src_w;
        dw &= ~1u; dh &= ~1u;
        px = (m.hdisp - dw) / 2; py = (m.vdisp - dh) / 2;
    }
    u32 pixel_rate = m.clock;
    if (fit && (u64)src_w * src_h > (u64)dw * dh) pixel_rate = (u32)((u64)m.clock * src_w * src_h / ((u64)dw * dh));
    if (pixel_rate > cdclk) { say("pixel rate %u kHz over the display clock %u", pixel_rate, cdclk); return -1; }

    /* a free WRPLL */
    int pll = -1;
    for (int i = 0; i < 2 && pll < 0; i++) if (!(rd(WRPLL_CTL(i)) & WRPLL_ENABLE)) pll = i;
    if (pll < 0) { say("both WRPLLs are in use"); return -1; }
    unsigned r2, n2, pd;
    wrpll_calc(m.clock * 1000, &r2, &n2, &pd);
    u32 got = (u32)((u64)LC_FREQ * 200 * n2 / ((u64)pd * r2));     /* kHz (Linux: hsw_ddi_calc_wrpll_link, x2) */
    say("WRPLL%d: r2 %u n2 %u p %u = %u kHz", pll + 1, r2, n2, pd, got);

    int t = p;                                                      /* transcoder = pipe */
    u32 saved_bits = rd(DDI_BUF_CTL(port)) & DDI_BUF_PORT_REVERSAL;
    int level = vports[port].level;
    if (level < 0 || level >= (is_bdw ? 10 : 12)) level = is_bdw ? 7 : 6;   /* Linux's defaults */
    const u32 *trans = is_bdw ? bdw_hdmi_trans[level] : hsw_hdmi_trans[level];

    lp_watermarks_off();
    lport = port; lpipe = p; lpll = pll; lit = 1;                   /* (so off can undo a partial on) */

    /* clock */
    wrp(WRPLL_CTL(pll), WRPLL_ENABLE | WRPLL_REF_LCPLL | r2 | pd << 8 | n2 << 16);
    udelay(20);
    /* Linux: intel_ddi_pre_enable_hdmi */
    wr(PORT_CLK_SEL(port), PORT_CLK_SEL_WRPLL((u32)pll));
    wr(DDI_BUF_TRANS_LO(port, 9), trans[0]);
    wr(DDI_BUF_TRANS_HI(port, 9), trans[1]);
    wr(TRANS_CLK_SEL(t), TRANS_CLK_SEL_PORT((u32)port));
    wr(TR(t, DIP_CTL), rd(TR(t, DIP_CTL)) & ~DIP_EN_ALL);
    if (hdmi) write_avi(t, &m);
    /* Linux: haswell_crtc_enable */
    wr(TR(t, VSYNCSHIFT), 0);
    wr(TR(t, HTOTAL), (u32)(m.hdisp - 1) | (u32)(m.htot - 1) << 16);
    wr(TR(t, HBLANK), (u32)(m.hdisp - 1) | (u32)(m.htot - 1) << 16);
    wr(TR(t, HSYNC),  (u32)(m.hss - 1) | (u32)(m.hse - 1) << 16);
    wr(TR(t, VTOTAL), (u32)(m.vdisp - 1) | (u32)(m.vtot - 1) << 16);
    wr(TR(t, VBLANK), (u32)(m.vdisp - 1) | (u32)(m.vtot - 1) << 16);
    wr(TR(t, VSYNC),  (u32)(m.vss - 1) | (u32)(m.vse - 1) << 16);
    wr(TR(p, PIPESRC), (src_w - 1) << 16 | (src_h - 1));
    wr(TR(t, PIPE_MULT), 0);
    wrp(PIPECONF(t), 0);                                            /* progressive, no dither (8 bpc) */
    if (is_bdw) wr(PIPEMISC(p), 0);                                 /* the same, Broadwell's */
    if (fit) {
        wr(PF_CTL(p), pf_on(p));
        wr(PF_WIN_POS(p), px << 16 | py);
        wr(PF_WIN_SZ(p), dw << 16 | dh);
        say("panel fitter: %ux%u -> %ux%u at %u,%u", src_w, src_h, dw, dh, px, py);
    } else {
        wr(PF_CTL(p), 0);
    }
    hfit = fit; hw_x = px; hw_y = py; hw_w = dw; hw_h = dh;
    wr(TR(t, DDI_FUNC_CTL), DDI_FUNC_ENABLE | DDI_FUNC_PORT(port) | (hdmi ? DDI_FUNC_MODE_HDMI : DDI_FUNC_MODE_DVI) |
                            DDI_FUNC_BPC_8 | (m.pvsync ? DDI_FUNC_PVSYNC : 0) | (m.phsync ? DDI_FUNC_PHSYNC : 0));
    watermarks(p, &m, pixel_rate, cpp);
    wrp(PIPECONF(t), PIPECONF_ENABLE);
    u32 dsl = rd(PIPEDSL(p)) & 0x1FFF, moving = 0;                  /* the pipe running: its scanline moves */
    for (int i = 0; i < 1000 && !moving; i++) { udelay(10); moving = (rd(PIPEDSL(p)) & 0x1FFF) != dsl; }
    if (!moving) say("pipe %c: the scanline doesn't move (PIPECONF %08x)", 'A' + p, rd(PIPECONF(t)));
    /* Linux: intel_enable_ddi_hdmi */
    wrp(DDI_BUF_CTL(port), saved_bits | DDI_BUF_ENABLE);
    if (audio) audio_on(p, m.clock);
    /* Haswell: a second pipe on, two frames on the first before planes */
    mdelay(50);
    /* the plane: the panel's surface, no pipe gamma or CSC (pipe B's are unset) */
    wr(CURCNTR(p), 0);
    wr(DSPCNTR(p), scntr & ~(DSP_GAMMA_ENABLE | DSP_PIPE_CSC_ENABLE));
    if (remode) { wr(DSPSTRIDE(p), pic.pitch); wr(DSPOFFSET(p), 0); wrp(DSPSURF(p), pic.surf); }
    else {
        wr(DSPSTRIDE(p), rd(DSPSTRIDE(src_pipe)));
        wr(DSPOFFSET(p), rd(DSPOFFSET(src_pipe)));
        wrp(DSPSURF(p), rd(DSPSURF(src_pipe)));
    }
    cur = m;
    if (sc_on) scale_set();                                         /* GPU scaling on: this pipe too */
    if (show_sel) screen_select(show_sel);                          /* the screen picked stays picked */
    screens_changed();
    say("HDMI on: port %c, pipe %c, %ux%u@%u%s", port_name[port], 'A' + p, m.hdisp, m.vdisp, refresh(&m),
        audio ? ", audio on" : "");

    if (audio && KAPI_HAS(audio_rescan)) {
        K->audio_rescan();
        say("sound: vmdos looks for the HDMI output now (Ctrl+Shift+F2 switches to it; audio=hdmi does at boot)");
    } else if (audio) {
        say("sound: this vmdos can't be told to look again for the HDMI output");
    }
    return 0;
}

/* ------------------------------------------------------ GPU scaling */
/* vmdos draws the picture at the VGA's size in the framebuffer's corner
   (scale=gpu); the panel's pipe shows just that rectangle (PIPESRC, the
   plane's offset) and its panel fitter stretches it to the box vmdos would
   have drawn: as Linux changes a running pipe's source size and fitter
   (intel_update_pipe_config). Our HDMI pipe the same, into its own window.
   Haswell's eDP on pipe A has a fitter only on the power well's path
   (TRANS_DDI_EDP_INPUT_A_ONOFF; Linux: intel_ddi_transcoder_func_reg_val):
   switched to it while scaling, back after. */
/* The transcoder a pipe feeds (its PIPECONF): the eDP one for pipe A when
   eDP takes pipe A's picture, else the pipe's own */
static u32 conf_of(int p)
{
    u32 e = rd(DDI_FUNC_CTL_EDP);
    if ((e & DDI_FUNC_ENABLE) && (rd(PIPECONF_EDP) & PIPECONF_ENABLE)) {
        int in = DDI_FUNC_EDP_INPUT(e);
        if ((in == 5 ? 1 : in == 6 ? 2 : 0) == p) return PIPECONF_EDP;
    }
    return PIPECONF(p);
}
/* A pipe stopped (0) or started (1) around a change of its source size or
   fitter: Linux changes those only in a modeset, with the pipe off (live,
   the screen scans out of step). The port and its link stay up meanwhile:
   a frame of nothing. */
static void pipe_run(u32 conf, int on)
{
    u32 v = rd(conf) & ~PIPECONF_ACTIVE;                            /* (read-only) */
    if (on) {
        wrp(conf, v | PIPECONF_ENABLE);
        if (wait_bits(conf, PIPECONF_ACTIVE, PIPECONF_ACTIVE, 100000)) say("pipe (%05x) won't start (%08x)", conf, rd(conf));
    } else {
        if (!(v & PIPECONF_ENABLE)) return;
        wrp(conf, v & ~PIPECONF_ENABLE);
        if (wait_bits(conf, PIPECONF_ACTIVE, 0, 100000)) say("pipe (%05x) won't stop (%08x)", conf, rd(conf));
    }
}
static void edp_pipe(int on) { pipe_run(PIPECONF_EDP, on); }

/* The panel (eDP, on pipe A as the firmware set it) moved to pipe `to`:
   that pipe set up as pipe A is (source size, fitter, plane, watermarks),
   then the eDP transcoder switched to it with its pipe stopped, and pipe A's
   plane and fitter turned off: pipe A is free for the HDMI screen. */
static int move_panel(int to)
{
    u32 e = rd(DDI_FUNC_CTL_EDP);
    if (!(e & DDI_FUNC_ENABLE) || (DDI_FUNC_EDP_INPUT(e) != 0 && DDI_FUNC_EDP_INPUT(e) != 4)) return -1;
    if (sc_on) return -1;                                           /* not while scaled */
    wr(TR(to, PIPESRC), rd(TR(0, PIPESRC)));
    u32 pf = rd(PF_CTL(0));
    if (pf & PF_ENABLE) {
        wr(PF_CTL(to), (pf & ~(3u << 29)) | (is_bdw ? 0 : PF_PIPE_SEL(to)));
        wr(PF_WIN_POS(to), rd(PF_WIN_POS(0)));
        wrp(PF_WIN_SZ(to), rd(PF_WIN_SZ(0)));
    } else {
        wr(PF_CTL(to), 0); wr(PF_WIN_POS(to), 0); wrp(PF_WIN_SZ(to), 0);
    }
    wr(WM0_PIPE(to), rd(WM0_PIPE(0)));
    wr(PIPE_WM_LINETIME(to), rd(PIPE_WM_LINETIME(0)));
    wr(CURCNTR(to), 0);
    wr(DSPCNTR(to), rd(DSPCNTR(0)) & ~(DSP_GAMMA_ENABLE | DSP_PIPE_CSC_ENABLE));   /* pipe B's LUT and CSC are unset */
    wr(DSPSTRIDE(to), rd(DSPSTRIDE(0)));
    wr(DSPOFFSET(to), rd(DSPOFFSET(0)));
    ips_off();                                                      /* pipe A's, eDP only */
    int was = !!(rd(PIPECONF_EDP) & PIPECONF_ENABLE);
    edp_pipe(0);
    wrp(DSPSURF(to), rd(DSPSURF(0)));
    wrp(DDI_FUNC_CTL_EDP, (e & ~(7u << 12)) | ((u32)(4 + to) << 12));   /* B_ONOFF (C_ONOFF) */
    if (was) edp_pipe(1);
    wr(DSPCNTR(0), 0); wrp(DSPSURF(0), 0);                          /* pipe A: free */
    wr(PF_CTL(0), 0); wr(PF_WIN_POS(0), 0); wrp(PF_WIN_SZ(0), 0);
    wr(WM0_PIPE(0), 0);
    src_pipe = to;
    say("the panel moved to pipe %c (pipe A's fitter for the HDMI screen)", 'A' + to);
    return 0;
}
static void fit_window(u32 bx, u32 by, u32 bw, u32 bh, u32 *x, u32 *y, u32 *w, u32 *h)
{
    /* the box (framebuffer pixels) in an output whose whole-framebuffer window is bx,by,bw,bh */
    *x = bx + sc_a[4] * bw / full_w;  *y = by + sc_a[5] * bh / full_h;
    *w = (sc_a[6] * bw / full_w) & ~1u; *h = (sc_a[7] * bh / full_h) & ~1u;
}
static void pipe_window_(int p, u32 x, u32 y, u32 w, u32 h)
{
    wr(TR(p, PIPESRC), (sc_a[2] - 1) << 16 | (sc_a[3] - 1));
    wr(DSPOFFSET(p), sc_a[1] << 16 | sc_a[0]);
    /* Linux's order (ironlake_pfit_enable): control, position, then size,
       whose write makes the fitter take all three */
    wr(PF_CTL(p), pf_on(p));
    wr(PF_WIN_POS(p), x << 16 | y);
    wrp(PF_WIN_SZ(p), w << 16 | h);
    wrp(DSPSURF(p), rd(DSPSURF(p)));                                /* the plane's registers take effect */
}
static void pipe_window(int p, u32 x, u32 y, u32 w, u32 h)
{
    u32 conf = conf_of(p);
    int was = !!(rd(conf) & PIPECONF_ENABLE);
    pipe_run(conf, 0);
    pipe_window_(p, x, y, w, h);
    if (was) pipe_run(conf, 1);
}
static int scale_set(void)
{
    int p = src_pipe;
    if (!sc_on) { o_pf_ctl = rd(PF_CTL(p)); o_pf_pos = rd(PF_WIN_POS(p)); o_pf_sz = rd(PF_WIN_SZ(p));
                  o_off = rd(DSPOFFSET(p)); o_edp = rd(DDI_FUNC_CTL_EDP); o_ips = p == 0 ? rd(IPS_CTL) : 0; }
    if (p == 0 && !(is_bdw && sc_on)) ips_off();                    /* before changing pipe A */
    if (power_well_on()) return -1;                                 /* pipe A's fitter is in it */
    u32 bx = 0, by = 0, bw = full_w, bh = full_h;                   /* its output: the framebuffer as is, */
    if (o_pf_ctl & PF_ENABLE) {                                     /* or through the firmware's fitter */
        bx = o_pf_pos >> 16; by = o_pf_pos & 0xFFFF; bw = o_pf_sz >> 16; bh = o_pf_sz & 0xFFFF;
    }
    u32 x, y, w, h;
    fit_window(bx, by, bw, bh, &x, &y, &w, &h);
    u32 hx = 0, hy = 0, hww = 0, hh = 0;
    int hd = lit && !adopted && lpipe >= 0 && lpipe != p;
    if (hd) {
        if (hfit) fit_window(hw_x, hw_y, hw_w, hw_h, &hx, &hy, &hww, &hh);
        else fit_window(0, 0, cur.hdisp, cur.vdisp, &hx, &hy, &hww, &hh);
    }
    u32 lim = p ? max_scale_b : max_scale, limh = lpipe > 0 ? max_scale_b : max_scale;
    int over_p = show_sel != 2 && (w * 100 > sc_a[2] * lim || h * 100 > sc_a[3] * lim);       /* a blanked screen: */
    int over_h = hd && show_sel != 1 && (hww * 100 > sc_a[2] * limh || hh * 100 > sc_a[3] * limh);   /* no limit */
    if (over_p || over_h) {
        say("GPU scaling: %ux%u to %ux%u (pipe %c) is past %u.%02ux: drawn larger, or scaled by vmdos", sc_a[2], sc_a[3],
            over_h ? hww : w, over_h ? hh : h, 'A' + (over_h ? lpipe : p), (over_h ? limh : lim) / 100, (over_h ? limh : lim) % 100);
        return 1;                                                   /* refused: nothing touched */
    }
    if (p == 0 && !is_bdw && (o_edp & DDI_FUNC_ENABLE) && DDI_FUNC_EDP_INPUT(o_edp) == 0 &&
        DDI_FUNC_EDP_INPUT(rd(DDI_FUNC_CTL_EDP)) == 0) {
        /* A_ON -> A_ONOFF with the eDP pipe stopped, as Linux sets it only
           with the pipe off (live, the panel scans out of step) */
        int was = !!(rd(PIPECONF_EDP) & PIPECONF_ENABLE);           /* off with the lid closed: left off */
        edp_pipe(0);
        wrp(DDI_FUNC_CTL_EDP, (o_edp & ~(7u << 12)) | (4u << 12));
        pipe_window_(p, x, y, w, h);
        if (was) edp_pipe(1);
    } else {
        pipe_window(p, x, y, w, h);
    }
    /* A pipe the firmware switched off (the lid closed: the panel off) is
       set up all the same, for when it comes back; only logged */
    if (rd(conf_of(p)) & PIPECONF_ENABLE) {
        u32 dsl = rd(PIPEDSL(p)) & 0x1FFF, moving = 0;
        for (int i = 0; i < 2000 && !moving; i++) { udelay(10); moving = (rd(PIPEDSL(p)) & 0x1FFF) != dsl; }
        if (!moving) say("GPU scaling: pipe %c's scanline doesn't move", 'A' + p);
    }
    if (hd) pipe_window(lpipe, hx, hy, hww, hh);
    if (!sc_on) say("GPU scaling on: %ux%u -> %ux%u at %u,%u (pipe %c%s)", sc_a[2], sc_a[3], w, h, x, y, 'A' + p,
                    lit && !adopted ? ", HDMI too" : "");
    sc_on = 1;
    return 0;
}
static void scale_off(void)
{
    int p = src_pipe;
    u32 conf = conf_of(p);
    int was = !!(rd(conf) & PIPECONF_ENABLE);
    pipe_run(conf, 0);                                              /* stopped while it changes back */
    wr(TR(p, PIPESRC), (full_w - 1) << 16 | (full_h - 1));
    wr(DSPOFFSET(p), o_off);
    wr(PF_CTL(p), o_pf_ctl);                                        /* size last: it takes them */
    wr(PF_WIN_POS(p), o_pf_pos); wrp(PF_WIN_SZ(p), o_pf_sz);
    if (p == 0 && (o_edp & DDI_FUNC_ENABLE) && rd(DDI_FUNC_CTL_EDP) != o_edp) wrp(DDI_FUNC_CTL_EDP, o_edp);
    wrp(DSPSURF(p), rd(DSPSURF(p)));
    if (was) pipe_run(conf, 1);
    if (lit && !adopted && lpipe >= 0 && lpipe != p) {
        u32 hc = conf_of(lpipe);
        pipe_run(hc, 0);
        wr(TR(lpipe, PIPESRC), (full_w - 1) << 16 | (full_h - 1));
        wr(DSPOFFSET(lpipe), o_off);
        if (hfit) { wr(PF_CTL(lpipe), pf_on(lpipe));
                    wr(PF_WIN_POS(lpipe), hw_x << 16 | hw_y); wrp(PF_WIN_SZ(lpipe), hw_w << 16 | hw_h); }
        else { wr(PF_CTL(lpipe), 0); wr(PF_WIN_POS(lpipe), 0); wrp(PF_WIN_SZ(lpipe), 0); }
        wrp(DSPSURF(lpipe), rd(DSPSURF(lpipe)));
        pipe_run(hc, 1);
    }
    if (p == 0 && (o_ips & IPS_ENABLE)) {                           /* Linux: hsw_enable_ips, a frame later */
        ips_on();
    }
    if (sc_on) say("GPU scaling off");
    sc_on = 0;
}
static volatile int busy;               /* the resolution being changed: show() does nothing new meanwhile */
static int scaler_show(u32 sx, u32 sy, u32 sw, u32 sh, u32 dx, u32 dy, u32 dw, u32 dh)
{
    if (src_pipe < 0 && (src_pipe = find_source()) < 0) return -1;
    if (sx == dx && sy == dy && sw == dw && sh == dh) { if (sc_on) scale_off(); return 0; }   /* back to normal */
    if (busy) return -1;                                            /* (asked again when it's done) */
    if (!full_w || sw < 64 || sh < 64 || sw > full_w || sh > full_h || dw < sw || dh < sh ||
        dx + dw > full_w || dy + dh > full_h) return -1;            /* stretching up, inside the screen */
    u32 a[8] = { sx, sy, sw, sh, dx, dy, dw, dh };
    memcpy(sc_a, a, sizeof a);
    int e = scale_set();
    if (e == 1) { if (sc_on) scale_off(); return -1; }             /* too far: vmdos draws it larger */
    if (e) { scale_off(); return -1; }
    return 0;
}
/* Ctrl+Shift+F8 (vmd_kapi.scaler_screens): screen 1 the panel, 2 the HDMI
   one; the one not shown is blanked (its plane off: nothing else changes) */
static void plane_shown(int p, int on)
{
    if (p < 0) return;
    u32 c = rd(DSPCNTR(p));
    if (!on && (c & DSP_ENABLE)) { sel_cntr[p] = c; wr(DSPCNTR(p), c & ~DSP_ENABLE); wrp(DSPSURF(p), rd(DSPSURF(p))); }
    if (on && !(c & DSP_ENABLE) && sel_cntr[p]) { wr(DSPCNTR(p), sel_cntr[p]); wrp(DSPSURF(p), rd(DSPSURF(p))); sel_cntr[p] = 0; }
}
static int screen_select(int which)
{
    int hd = lit && !adopted && lpipe >= 0 && lpipe != src_pipe;
    show_sel = hd ? which : 0;
    plane_shown(src_pipe, show_sel != 2);
    if (hd) plane_shown(lpipe, show_sel != 1);
    say("screens: %s", show_sel == 1 ? "the panel only" : show_sel == 2 ? "the HDMI screen only" : "both");
    return 0;
}
static void screens_changed(void)                                   /* the HDMI screen lit or not */
{
    int hd = lit && !adopted && lpipe >= 0 && lpipe != src_pipe;
    if (KAPI_HAS(scaler_screens) && K->scaler_screens) K->scaler_screens(hd ? 2 : 1, screen_select);
}

static const struct vmd_scaler scaler = { "hswhdmi (Haswell/Broadwell panel fitter)", scaler_show };

/* ------------------------------------------------- the resolution */
/* The monitor on the HDMI port in another of its modes, and vmdos drawing at
   that size. Where the panel is the screen and HDMI its mirror, the panel's
   pipe shows the new framebuffer through its fitter (a panel has one mode)
   and the HDMI port is lit again; where the firmware lit the monitor itself
   (a desktop, the lid closed) its port is shut and lit again on its pipe. */
static int conf_edp(void)                                           /* the screen is the panel (its pipe on, or off with the lid closed) */
{
    u32 e = rd(DDI_FUNC_CTL_EDP), in = DDI_FUNC_EDP_INPUT(e);
    return src_pipe >= 0 && (e & DDI_FUNC_ENABLE) && (in == 5 ? 1 : in == 6 ? 2 : 0) == src_pipe;
}
static void panel_mode(u32 *w, u32 *h, struct mode *m)              /* the panel's own size; its line and, about, its clock */
{
    u32 a = conf_edp() ? 0x6F000 - HTOTAL : TR((u32)src_pipe, 0), ht = rd(HTOTAL + a), vt = rd(VTOTAL + a);
    *w = (ht & 0x1FFF) + 1; *h = (vt & 0x1FFF) + 1;
    memset(m, 0, sizeof *m);
    m->hdisp = (u16)*w; m->vdisp = (u16)*h; m->htot = (u16)(((ht >> 16) & 0x1FFF) + 1); m->vtot = (u16)(((vt >> 16) & 0x1FFF) + 1);
    m->clock = (u32)m->htot * m->vtot / 1000 * 60;
    if (!m->clock) m->clock = 1;
}
static void fit_in(u32 w, u32 h, u32 W, u32 H, u32 *bw, u32 *bh)     /* w x h, its shape kept, in W x H */
{
    *bw = W; *bh = H;
    if (W * h > H * w) *bw = (w * H + h / 2) / h & ~1u; else if (W * h < H * w) *bh = (h * W + w / 2) / w & ~1u;
}
static u32 panel_rate(u32 w, u32 h)                                 /* the pixels a second its pipe takes in for w x h, kHz */
{
    u32 W, H, bw, bh; struct mode pm;
    panel_mode(&W, &H, &pm);
    fit_in(w, h, W, H, &bw, &bh);
    return w * h > bw * bh ? (u32)((u64)pm.clock * (w * h) / (bw * bh)) : pm.clock;
}
static int mode_ok(const struct mode *m)
{
    if (mon_port < 0 || m->clock < 25000 || m->clock > port_limit(mon_port) || m->hdisp > 4096) return 0;
    return !conf_edp() || (m->hdisp <= 2048 && panel_rate(m->hdisp, m->vdisp) <= cdclk);      /* the smaller fitters' widest */
}
/* vmdos's screen is this GPU's: home, where its firmware framebuffer is */
static int screen_ours(struct vmd_screen *s)
{
    if (!KAPI_HAS(video_screen) || K->video_screen(s, 0) || s->bpp != 32) return 0;
    if (on_big(s) || (home.w && s->phys == home.phys)) return 1;
    u32 lo = K->pci_read(&gpu, 0x18), p = (u32)src_pipe;
    u64 ap = lo & ~0xFu;
    if ((lo & 6) == 4) ap |= (u64)K->pci_read(&gpu, 0x1C) << 32;
    if (src_pipe < 0 || !ap || s->phys < ap || s->phys - ap != rd(DSPSURF(p)) || (rd(DSPCNTR(p)) & DSP_TILED) || rd(DSPSTRIDE(p)) != s->pitch) return 0;
    home.phys = s->phys; home.w = s->w; home.h = s->h; home.pitch = s->pitch; home.surf = rd(DSPSURF(p));
    return 1;
}
static int dark;                                                    /* a mode change failed and so did the way back: still the monitor's pipe */
static int res_list(void)
{
    struct vmd_screen s;
    if (src_pipe < 0 || mon_port < 0 || !screen_ours(&s)) return 0;
    if (!conf_edp() && !dark) {                                     /* the monitor must be the screen, on this port */
        u32 f = rd(TR(src_pipe, DDI_FUNC_CTL));
        if (!(f & DDI_FUNC_ENABLE) || (int)((f >> 28) & 7) != mon_port) return 0;
    }
    if (!sink.edid_ok) read_edid(vports[mon_port].ddc_pin);         /* it didn't answer the last time */
    modes_of_sink();
    return n_modes;
}
static int mode_now(struct mode *m)                                 /* what the monitor runs at */
{
    if (lit) { *m = cur; return 0; }
    if (conf_edp()) return -1;
    read_trans(mon_port, src_pipe, m);
    return 0;
}
static void panel_shows(const struct picture *q)
{
    int p = src_pipe;
    u32 W, H, bw, bh, conf = PIPECONF_EDP, e = rd(DDI_FUNC_CTL_EDP); struct mode pm;
    panel_mode(&W, &H, &pm);
    fit_in(q->w, q->h, W, H, &bw, &bh);
    lp_watermarks_off();
    lp_keep = 1;
    if (p == 0) ips_off();
    int was = !!(rd(conf) & PIPECONF_ENABLE);
    pipe_run(conf, 0);
    if (p == 0 && !is_bdw && DDI_FUNC_EDP_INPUT(e) == 0) wrp(DDI_FUNC_CTL_EDP, (e & ~(7u << 12)) | (4u << 12));   /* its fitter's path */
    wr(TR(p, PIPESRC), (q->w - 1) << 16 | (q->h - 1));
    if (q->w == W && q->h == H) { wr(PF_CTL(p), 0); wr(PF_WIN_POS(p), 0); wrp(PF_WIN_SZ(p), 0); }
    else {
        wr(PF_CTL(p), pf_on(p));
        wr(PF_WIN_POS(p), (W - bw) / 2 << 16 | (H - bh) / 2); wrp(PF_WIN_SZ(p), bw << 16 | bh);
    }
    watermarks(p, &pm, panel_rate(q->w, q->h), 4);
    wr(DSPSTRIDE(p), q->pitch); wr(DSPOFFSET(p), 0); wrp(DSPSURF(p), q->surf);
    if (was) pipe_run(conf, 1);
    full_w = src_w = q->w; full_h = src_h = q->h;
    say("the panel: %ux%u shown at %ux%u of %ux%u", q->w, q->h, bw, bh, W, H);
}
static int res_try(const struct mode *m, const struct picture *q)
{
    pic = *q;
    exact = m;
    remode = !conf_edp();
    if (!remode) { hdmi_off(); panel_shows(q); }
    int e = hdmi_on();
    if (remode) dark = !(rd(DDI_BUF_CTL(mon_port)) & DDI_BUF_ENABLE);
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
    if (!res_list()) { say("the resolution can't be changed here"); return -1; }
    const struct mode *f = w || h ? mode_find((u32)w, (u32)h, (u32)hz) : home_had ? &home_mode : 0;
    if (!w && !h && !home_known) return 0;                          /* it is as it was */
    if (!f) { say("%dx%d@%d isn't one of the monitor's modes", w, h, hz); return -1; }
    m = *f;
    int had = !dark && !mode_now(&om);
    if (rd(DSPCNTR(src_pipe)) & DSP_ENABLE) pic_cntr = rd(DSPCNTR(src_pipe));      /* (off: a change failed before; as it was then) */
    K->video_screen(&was, 0);
    if (!home_known) { home_known = 1; home_had = had; if (had) home_mode = om; }
    if (!w && !h) q = home;
    else if (picture_for(m.hdisp, m.vdisp, &q)) return -1;
    old = home; old.w = was.w; old.h = was.h;
    if (on_big(&was)) { old.phys = was.phys; old.pitch = was.pitch; old.surf = BIG_GTT; }
    busy = 1;
    if (KAPI_HAS(video_scaler)) K->video_scaler(&scaler);           /* the picture unscaled first */
    if (sc_on) scale_off();
    to = was;
    to.phys = q.phys; to.w = q.w; to.h = q.h; to.pitch = q.pitch;
    int e = K->video_screen(0, &to);
    if (e) say("vmdos can't draw at %ux%u", q.w, q.h);
    else if ((e = res_try(&m, &q)) != 0) {
        say("%ux%u@%u didn't come up: back to what it was", m.hdisp, m.vdisp, refresh(&m));
        K->video_screen(0, &was);
        if (had) res_try(&om, &old);
        else if (conf_edp()) panel_shows(&old);
    }
    busy = 0;
    if (KAPI_HAS(video_scaler)) K->video_scaler(&scaler);           /* vmdos lays its picture out again */
    screens_changed();
    if (!e) say("the resolution: %ux%u@%u", m.hdisp, m.vdisp, refresh(&m));
    return e ? -1 : 0;
}
static int res_modes(struct vmd_mode *v, int max)
{
    struct vmd_screen s;
    struct mode now;
    int n = res_list(), have = n && !mode_now(&now);
    if (n && K->video_screen(&s, 0)) return 0;
    for (int i = 0; i < n && i < max; i++) {
        const struct mode *m = &modes[i];
        v[i].w = m->hdisp; v[i].h = m->vdisp; v[i].hz = (u16)refresh(m);
        v[i].flags = (u16)((have && now.hdisp == m->hdisp && now.vdisp == m->vdisp && refresh(&now) == refresh(m) && s.w == m->hdisp && s.h == m->vdisp ? 1 : 0) |
                           (sink.have_pref && m->hdisp == sink.pref.hdisp && m->vdisp == sink.pref.vdisp && refresh(m) == refresh(&sink.pref) ? 2 : 0));
    }
    return n < max ? n : max;
}
static const struct vmd_modes moder = { "hswhdmi", res_modes, res_set };

/* ------------------------------------------------- HD Audio quirks */
/* Haswell's HDMI audio, on vmdos's HD Audio code (vmd_kapi.hda_quirk):
   - the HD Audio controller in the GPU (8086:0A0C, 0C0C, 0D0C; Broadwell
     160C) clocks its link from the display clock, through EM4/EM5 (Linux:
     snd_hdac_i915_set_bclk), set before its reset;
   - Intel's HDMI codec (8086:2807 on) hides its second and third pins and
     converters, and its per-pipe device lists, until its vendor widget
     (08h) is told (Linux: intel_haswell_enable_all_pins,
     intel_haswell_fixup_enable_dp12); before its widgets are read;
   - a pin just powered on wants 40 ms (Linux: haswell_verify_D0). */
static void hda_controller(u16 vendor, u16 device, volatile void *regs)
{
    if (vendor != 0x8086 || (device != 0x0A0C && device != 0x0C0C && device != 0x0D0C && device != 0x160C)) return;
    u16 m, n;
    switch (cdclk) {
    case 337500: m = 16; n = 225; break;
    case 540000: m = 4;  n = 90;  break;
    case 675000: m = 8;  n = 225; break;
    default:     m = 4;  n = 75;  break;                            /* 450 MHz */
    }
    *(volatile u16 *)((volatile u8 *)regs + 0x100C) = m;            /* EM4 */
    *(volatile u16 *)((volatile u8 *)regs + 0x1010) = n;            /* EM5 */
    say("HD Audio %04x: link clock from the display clock (%u kHz): M %u N %u", device, cdclk, m, n);
}
static void hda_codec(u32 id, int nid, u32 (*verb)(int nid, u32 v, u32 payload))
{
    if ((id >> 16) != 0x8086 || (id & 0xFFFF) < 0x2807 || (id & 0xFFFF) > 0x280C) return;
    if (nid) { mdelay(40); return; }
    u32 v = verb(0x08, 0xF81, 0);
    if (v == 0xFFFFFFFF) return;
    u32 want = v | 0x01 | 0x02;                                     /* all pins/converters, DP 1.2 */
    if (want != v) {
        verb(0x08, 0x781, want & 0xFF);
        say("HD Audio codec %04x: all pins on, device lists on (%02x -> %02x)", id & 0xFFFF, v & 0xFF,
            verb(0x08, 0xF81, 0) & 0xFF);
    }
}
static const struct vmd_hda_quirk hda_quirk = { hda_controller, hda_codec };

/* ----------------------------------------------------- the commands */
static int parse_args(const char *a)
{
    while (a && *a) {
        while (*a == ' ') a++;
        if (!strncmp(a, "port=", 5)) {
            char c = (char)toupper(a[5]);
            want_port = c == 'B' ? 1 : c == 'C' ? 2 : c == 'D' ? 3 : -1;
        } else if (!strncmp(a, "mode=", 5)) {
            char *e;
            want_w = (u16)strtoul(a + 5, &e, 10);
            want_h = (u16)(*e == 'x' || *e == 'X' ? strtoul(e + 1, &e, 10) : 0);
            want_hz = (u16)(*e == '@' ? strtoul(e + 1, &e, 10) : 0);
            if (!want_w || !want_h) want_w = want_h = want_hz = 0;
        } else if (!strncmp(a, "maxscaleb=", 10)) {
            u32 v = (u32)strtoul(a + 10, 0, 10);
            if (v >= 100 && v <= 800) max_scale_b = v;              /* pipes B/C */
        } else if (!strncmp(a, "maxscale=", 9)) {
            u32 v = (u32)strtoul(a + 9, 0, 10);
            if (v >= 100 && v <= 800) max_scale = v;                /* hundredths: 200 = 2x */
        } else if (!strncmp(a, "dvi", 3)) {
            want_dvi = 1;
        } else if (!strncmp(a, "noswap", 6)) {
            pipe_swap = 0;
        } else if (!strncmp(a, "noaudio", 7)) {
            want_noaudio = 1;
        } else if (!strncmp(a, "auto", 4)) {
            want_port = -1; want_w = want_h = want_hz = 0; want_dvi = want_noaudio = 0; pipe_swap = 1;
        }
        while (*a && *a != ' ') a++;
    }
    return 0;
}

static int control(int op, void *vbuf, unsigned len)
{
    char *buf = vbuf;
    if (op == VMD_CTL_STATUS) {
        int n = snprintf(buf, len, "hswhdmi: Intel %04x, display clock %u kHz, HDMI %s", gpu_dev, cdclk,
                         lit ? (adopted ? "on (the firmware's picture, our sound)" : "on") : "off");
        if (lit && n < (int)len)
            n += snprintf(buf + n, len - n, ": port %c pipe %c %ux%u@%u \"%s\"", port_name[lport], 'A' + lpipe,
                          cur.hdisp, cur.vdisp, refresh(&cur), sink.name);
        if (n < (int)len) n += snprintf(buf + n, len - n, "\r\n");
        for (const char *s = logbuf; *s && n + 3 < (int)len; s++) {
            if (*s == '\n') buf[n++] = '\r';
            buf[n++] = *s;
        }
        buf[n < (int)len ? n : (int)len - 1] = 0;
        return 0;
    }
    if (op == VMD_CTL_SCAN) { snprintf(buf, len, "hswhdmi: nothing to scan (VMMOD hswhdmi on | off | regs)"); return 0; }
    /* VMD_CTL_SET: "on [args]", "off", "regs", or just settings (then on) */
    char cmd[128];
    strncpy(cmd, buf, sizeof cmd - 1);
    cmd[sizeof cmd - 1] = 0;
    for (char *c = cmd; *c; c++) *c = (char)tolower(*c);           /* DOS users type in capitals */
    if (!strncmp(cmd, "off", 3)) {
        hdmi_off();
        snprintf(buf, len, "hswhdmi: HDMI off");
        return 0;
    }
    if (!strncmp(cmd, "res", 3)) {                                  /* "res": the modes; "res 1280x720[@60]" */
        char *a = cmd + 3, *e;
        while (*a == ' ' || *a == '=') a++;
        if (*a) {
            int w = (int)strtoul(a, &e, 10), h = *e == 'x' ? (int)strtoul(e + 1, &e, 10) : 0, hz = *e == '@' ? (int)strtoul(e + 1, &e, 10) : 0;
            int r = res_set(w, h, hz);
            snprintf(buf, len, "hswhdmi: %s (VMMOD hswhdmi shows the steps)", r ? "the resolution isn't changed" : "the resolution is changed");
            return r ? 1 : 0;
        }
        struct vmd_mode v[MAXMODES];
        int k = res_modes(v, MAXMODES), n = snprintf(buf, len, "hswhdmi: %s", k ? "the monitor's modes (* now):" : "no monitor whose resolution it can change");
        for (int i = 0; i < k && n < (int)len; i++) n += snprintf(buf + n, len - n, "%s%s%ux%u@%u", i % 5 ? "  " : "\r\n  ", v[i].flags & 1 ? "*" : "", v[i].w, v[i].h, v[i].hz);
        return 0;
    }
    if (!strncmp(cmd, "regs", 4)) {
        int p = lpipe < 0 ? 1 : lpipe, port = lport < 0 ? 1 : lport;
        snprintf(buf, len,
                 "PWR_WELL %08x LCPLL %08x WRPLL1 %08x WRPLL2 %08x\r\n"
                 "PORT_CLK_SEL %08x DDI_BUF_CTL %08x TRANS_CLK_SEL %08x\r\n"
                 "DDI_FUNC_CTL %08x PIPECONF %08x PIPESRC %08x PIPEDSL %04x\r\n"
                 "HTOTAL %08x VTOTAL %08x PF_CTL %08x PF_SZ %08x\r\n"
                 "DSPCNTR %08x DSPSURF %08x DIP_CTL %08x WM0 %08x WM_LP %08x %08x %08x\r\n"
                 "AUD_PIN_ELD_CP_VLD %08x AUD_CFG %08x  eDP FUNC %08x\r\n"
                 "pipe A: PIPECONF_EDP %08x PIPESRC %08x PF %08x %08x %08x DSPCNTR %08x OFFSET %08x STRIDE %u IPS %08x%s",
                 rd(PWR_WELL_CTL2), rd(LCPLL_CTL), rd(WRPLL_CTL(0)), rd(WRPLL_CTL(1)),
                 rd(PORT_CLK_SEL(port)), rd(DDI_BUF_CTL(port)), rd(TRANS_CLK_SEL(p)),
                 rd(TR(p, DDI_FUNC_CTL)), rd(PIPECONF(p)), rd(TR(p, PIPESRC)), rd(PIPEDSL(p)) & 0x1FFF,
                 rd(TR(p, HTOTAL)), rd(TR(p, VTOTAL)), rd(PF_CTL(p)), rd(PF_WIN_SZ(p)),
                 rd(DSPCNTR(p)), rd(DSPSURF(p)), rd(TR(p, DIP_CTL)), rd(WM0_PIPE(p)), rd(WM_LP(1)), rd(WM_LP(2)), rd(WM_LP(3)),
                 rd(AUD_PIN_ELD_CP_VLD), rd(AUD_CFG(p)), rd(DDI_FUNC_CTL_EDP),
                 rd(PIPECONF_EDP), rd(TR(0, PIPESRC)), rd(PF_CTL(0)), rd(PF_WIN_POS(0)), rd(PF_WIN_SZ(0)), rd(DSPCNTR(0)),
                 rd(DSPOFFSET(0)), rd(DSPSTRIDE(0)), rd(IPS_CTL), sc_on ? " (GPU scaling on)" : "");
        return 0;
    }
    parse_args(!strncmp(cmd, "on", 2) ? cmd + 2 : cmd);
    int e = hdmi_on();
    snprintf(buf, len, "hswhdmi: %s (VMMOD hswhdmi shows the steps)", e ? "couldn't light HDMI" : "HDMI on");
    return e ? 1 : 0;
}

/* ---------------------------------------------------------------- init */
static int hsw_init(const struct vmd_kapi *k)
{
    if (vmdlib_init(k, 64 << 10)) return 1;
    u32 id = K->pci_read(&gpu, 0);
    gpu_dev = (u16)(id >> 16);
    is_bdw = is_broadwell(gpu_dev);
    if ((id & 0xFFFF) != 0x8086 || !(is_haswell(gpu_dev) || is_bdw)) {
        printf("hswhdmi: 00:02.0 is %04x:%04x, not Haswell or Broadwell graphics\n", id & 0xFFFF, gpu_dev);
        vmdlib_exit();
        return VMD_ERR_NODEV;
    }
    mmio = (volatile u8 *)K->map_bar(&gpu, 0, 2 << 20);
    if (!mmio) { printf("hswhdmi: can't map the GPU's registers\n"); vmdlib_exit(); return 2; }
    K->pci_write(&gpu, 0x04, K->pci_read(&gpu, 0x04) | 0x06);      /* memory, bus master */
    cdclk = read_cdclk();
    say("Intel %04x (%s%s), display clock %u kHz", gpu_dev, is_bdw ? "Broadwell" : "Haswell", is_ult(gpu_dev) ? " ULT" : "", cdclk);
    read_vbt();
    if (KAPI_HAS(set_control)) K->set_control(control);
    if (KAPI_HAS(hda_quirk)) K->hda_quirk(&hda_quirk);             /* before any rescan */
    /* the load line's settings come through VMMOD's own command afterwards
       ("VMMOD hswhdmi on port=c"); at load, the defaults */
    if (hdmi_on()) say("not lit now; VMMOD hswhdmi on [port=b|c|d] [mode=WxH[@Hz]] [dvi] [noaudio] tries again");
    if (src_pipe < 0) src_pipe = find_source();
    if (KAPI_HAS(video_scaler) && src_pipe >= 0) K->video_scaler(&scaler);   /* scale=gpu: the panel fitter scales */
    if (KAPI_HAS(video_modes)) K->video_modes(&moder);
    screens_changed();
    return 0;                                                       /* loaded either way: it can try again */
}

const struct vmd_module vmd_module = { VMD_MAGIC, VMD_ABI, "hswhdmi", "Intel Haswell and Broadwell HDMI port, picture and sound", 0, hsw_init };
