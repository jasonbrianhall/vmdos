/* SKLHDMI.VMD: Intel Gen9 graphics: Skylake, Kaby Lake, Coffee Lake, Whiskey
   Lake, Amber Lake and Comet Lake (HD Graphics 510-530, HD/UHD 6xx, Iris
   540-655: 8086:19xx, 59xx, 3Exx, 87Cx, 9Bxx). Not Apollo/Gemini Lake.

   So far: what is lit, the card's scaler, and the modes of an HDMI port the
   firmware lit. Sound on it, and lighting a dark one, as hswhdmi does, are
   not here yet; "report" gathers what that needs.

     scaling    (vmd_kapi.video_scaler: scale=gpu, Ctrl+Shift+F8) Haswell has
                a fitter per pipe, which wants the pipe stopped to change its
                source. Gen9 has scalers (two on pipes A and B, one on C) that
                can be tied to a plane instead: the plane reads the small
                picture, the scaler puts it in a window of the pipe, the rest
                is the pipe's black. The pipe, its timings and the port are
                left alone, so the screen doesn't blink. From Linux's i915
                (v4.19: intel_sprite.c skl_update_plane, intel_atomic.c
                intel_atomic_setup_scalers, intel_display.c)
     screens    every pipe that shows vmdos's framebuffer is scaled: with the
                panel and a monitor cloned by the firmware, both
     fitter     the firmware may use a scaler itself (a mode smaller than the
                panel): the plane gets the other one, and the firmware's goes
                from high quality mode, which takes both, to the plain one
     watermarks the firmware's stay. They were set for the whole framebuffer's
                width; stretching up only makes the plane read less

     modes      (VMMOD sklhdmi modes) an HDMI or DVI port gets the mode of
                the picture DOS asked for, or the nearest the monitor has,
                and the scaler fits it into that (modes.h). The port stops
                for it, as in Linux: pipe, transcoder, port, PLL; then all
                of it again at the new clock (intel_ddi.c, intel_dpll_mgr.c
                skl_ddi_calculate_wrpll). The monitor is black for a second
                or two each time. Not on the panel, DisplayPort, two screens
                at once, or a port the firmware runs above 340 MHz. If the
                pipe doesn't start, the firmware's mode is put back and
                it isn't tried again
     resolution (vmd_kapi.video_modes: DESK's Settings, monitor=match, VMMOD
                sklhdmi res) the same port in another of the monitor's modes
                and vmdos drawing at that size, nothing scaled, as hswhdmi
                does it. The new picture is in the corner of the firmware's
                framebuffer, so none is bigger than the firmware's mode

   VMMOD LOAD sklhdmi       load it (it changes nothing by itself)
   VMMOD sklhdmi            what it found and did
   VMMOD sklhdmi regs       the registers of the pipes that are lit
   VMMOD sklhdmi report     all of it into the kernel log (DMESG > file)
   VMMOD sklhdmi on [hq|dyn] [maxscale=300]
                            again with these: the scaler's high quality mode
                            (hq, the default where it can be) or the plain one
                            (dyn); at most this stretch, in hundredths (800)
   VMMOD sklhdmi modes      the monitor's own mode for each DOS mode (with
                            scale=gpu or Ctrl+Shift+F8's GPU scaling)
   VMMOD sklhdmi modes off  the firmware's mode for all of them
   VMMOD sklhdmi res        the monitor's resolutions; res 1280x720[@60]: that
                            one, and vmdos draws at that size; res 0: back to
                            the firmware's
   VMMOD sklhdmi off        no GPU scaling (vmdos scales)

   The registers are Linux's (i915_reg.h); not yet tried on a real one.
   Every step goes to the kernel log (DMESG). */
#include "../vmdlib.h"
#include "../modes.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

/* ------------------------------------------------------------ registers */
#define PWR_WELL_CTL2           0x45404
#define  PWR_WELL_PW2_STATE     (1u << 30)          /* pipes B, C, DDI B-E, audio */
#define  PWR_WELL_PW1_STATE     (1u << 28)

/* pipe p (A, B, C = 0, 1, 2) */
#define PIPE(p, a)              ((a) + 0x1000u * (p))
#define PIPEDSL(p)              PIPE(p, 0x70000)
#define PIPECONF(p)             PIPE(p, 0x70008)
#define PIPECONF_EDP            0x7F008
#define  PIPECONF_ENABLE        (1u << 31)
#define  PIPECONF_ACTIVE        (1u << 30)
#define  PIPECONF_INTERLACE     (3u << 21)          /* Haswell on */
#define PIPE_FRMCOUNT(p)        PIPE(p, 0x70040)
#define PIPESRC(p)              PIPE(p, 0x6001C)
#define VTOTAL(p)               PIPE(p, 0x6000C)
#define VTOTAL_EDP              0x6F00C
#define DDI_FUNC_CTL(p)         PIPE(p, 0x60400)
#define DDI_FUNC_CTL_EDP        0x6F400
#define  DDI_FUNC_ENABLE        (1u << 31)
#define  DDI_FUNC_PORT(v)       (((v) >> 28) & 7)
#define  DDI_FUNC_MODE(v)       (((v) >> 24) & 7)
#define  DDI_FUNC_EDP_INPUT(v)  (((v) >> 12) & 7)
#define EDP_PSR_CTL             0x6F800
#define DE_PIPE_IMR(p)          (0x44404u + 0x10u * (p))
#define DE_PIPE_IIR(p)          (0x44408u + 0x10u * (p))
#define DE_PIPE_IER(p)          (0x4440Cu + 0x10u * (p))
#define  PIPE_UNDERRUN          (1u << 31)

/* its first plane */
#define PLANE_CTL(p)            PIPE(p, 0x70180)
#define  PLANE_ENABLE           (1u << 31)
#define  PLANE_FORMAT(v)        (((v) >> 24) & 0xF)
#define  PLANE_FORMAT_8888      4u
#define  PLANE_TILED(v)         (((v) >> 10) & 7)
#define  PLANE_ROTATE(v)        ((v) & 3)
#define PLANE_STRIDE(p)         PIPE(p, 0x70188)    /* linear: 64-byte units */
#define PLANE_POS(p)            PIPE(p, 0x7018C)
#define PLANE_SIZE(p)           PIPE(p, 0x70190)
#define PLANE_SURF(p)           PIPE(p, 0x7019C)    /* writing it arms the others */
#define PLANE_OFFSET(p)         PIPE(p, 0x701A4)
#define PLANE_WM(p, l)          (PIPE(p, 0x70240) + 4u * (l))
#define PLANE_BUF_CFG(p)        PIPE(p, 0x7027C)

/* scaler i (0, 1) of pipe p */
#define PS(p, i, a)             ((a) + 0x800u * (p) + 0x100u * (i))
#define PS_PWR_GATE(p, i)       PS(p, i, 0x68160)
#define PS_WIN_POS(p, i)        PS(p, i, 0x68170)
#define PS_WIN_SZ(p, i)         PS(p, i, 0x68174)   /* writing it arms the others */
#define PS_CTRL(p, i)           PS(p, i, 0x68180)
#define  PS_SCALER_EN           (1u << 31)
#define  PS_MODE_MASK           (3u << 28)
#define  PS_MODE_DYN            (0u << 28)
#define  PS_MODE_HQ             (1u << 28)
#define  PS_PLANE_SEL_1         (1u << 25)
#define PS_VPHASE(p, i)         PS(p, i, 0x68188)
#define PS_HPHASE(p, i)         PS(p, i, 0x68194)
#define  PS_PHASE_RGB           0x2000u             /* skl_scaler_calc_phase(1, false): half a pixel back */

#define DPFC_CONTROL            0x43208             /* framebuffer compression */
#define  DPFC_EN                (1u << 31)

/* the PLLs and the ports (A..E = 0..4) */
#define LCPLL1_CTL              0x46010
#define LCPLL2_CTL              0x46014
static const u32 pll_ctl[4] = { LCPLL1_CTL, LCPLL2_CTL, 0x46040, 0x46060 };    /* DPLL 0 (the display's clock too) .. 3 */
#define  PLL_ENABLE             (1u << 31)
#define DPLL_CTRL1              0x6C058
#define  CTRL1_HDMI(n)          (1u << ((n) * 6 + 5))
#define DPLL_CTRL2              0x6C05C
#define  CTRL2_CLK_OFF(port)    (1u << ((port) + 15))
#define  CTRL2_PLL_OF(v, port)  (((v) >> ((port) * 3 + 1)) & 3)
#define DPLL_STATUS             0x6C060
#define  DPLL_LOCK(n)           (1u << ((n) * 8))
#define DPLL_CFGCR1(n)          (0x6C040u + 8u * (n))   /* n: 0 is DPLL 1 */
#define DPLL_CFGCR2(n)          (0x6C044u + 8u * (n))
#define  CFGCR1_ENABLE          (1u << 31)
#define DDI_BUF_CTL(port)       (0x64000u + 0x100u * (port))
#define  DDI_BUF_ENABLE         (1u << 31)
#define  DDI_BUF_IDLE           (1u << 7)
#define TRANS_CLK_SEL(p)        (0x46140u + 4u * (p))
#define HTOTAL(p)               PIPE(p, 0x60000)        /* then HBLANK, HSYNC, VTOTAL, VBLANK, VSYNC */
#define PIPE_WM_LINETIME(p)     (0x45270u + 4u * (p))   /* 1/8 us */
#define CHICKEN_TRANS(port)     (0x420C0u + 4u * ((port) - 1))  /* the port's, whatever its name (WA 1143) */
#define  TRAINING_OVERRIDE      (3u << 18)
#define  DDI_FUNC_PVSYNC        (1u << 17)
#define  DDI_FUNC_PHSYNC        (1u << 16)
#define  DDI_FUNC_BPC           (7u << 20)              /* 0: 8 bits a color */
#define  DDI_FUNC_HDMI2         (0xD1u)                 /* scrambling, the 1/40 clock */
#define DIP_CTL(p)              PIPE(p, 0x60200)
#define  DIP_AVI                (1u << 12)
#define DIP_AVI_DATA(p, i)      (PIPE(p, 0x60220) + 4u * (i))

/* GMBUS (DDC), in the PCH */
#define GMBUS0                  0xC5100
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

/* only reported */
#define CDCLK_CTL               0x46000
#define DFSM                    0x51000
#define SFUSE_STRAP             0xC2014
#define AUD_PIN_ELD_CP_VLD      0x650C0

/* --------------------------------------------------------------- state */
static volatile u8 *mmio;
static const struct vmd_pci gpu = { 0, 2, 0 };
static u16 gpu_dev;
static u64 aperture;                                /* BAR 2: where the CPU sees graphics address 0 */

static u32 max_scale = 800;                         /* hundredths */
static int want_dyn, disabled;

/* a pipe while it's scaled: what it was */
static struct scaled {
    int on, id;                                     /* our scaler */
    int fw;                                         /* the firmware's, taken out of HQ (-1: none) */
    u32 o_size, o_pos, o_off;                       /* the plane */
    u32 o_gate, o_vph, o_hph, o_fw_ctrl;
    int imr;                                        /* underruns were masked: unmasked by us */
} sc[3];
static u32 underruns[3];

/* the port's own mode changed (VMMOD sklhdmi modes) */
static volatile int want_modes, ask_anew;           /* ask_anew: the monitor's list again, and what failed */
static int modes_failed;
static int mp = -1;                                 /* the pipe it's done on, once its monitor is known */
static int mcur = -1;                               /* the mode it is in: -1 the firmware's */
static int mbase = -1;                              /* the one vmdos's screen has the size of (res): what "modes" goes back to */
static volatile int busy;                           /* the resolution is being changed: no scaling meanwhile */
static struct vmode modes[VM_MAX + 1];
static int nmodes, nres;                            /* nres: with the VGA's 720x400 at 70 Hz, for the resolution only */
static struct vmode pref;                           /* the monitor's own (clock 0: it doesn't say) */
static struct {                                     /* the firmware's */
    int port, pll;
    u32 clock, func, clksel, cfg1, cfg2, t[6], src, linetime, dipctl, avi[8];
} nat;

static char logbuf[1200];
static unsigned loglen;

static void say(const char *fmt, ...)
{
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    printf("sklhdmi: %s\n", line);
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

#ifdef SKLHDMI_TEST                    /* tests/sklhdmi: a fake register file */
u32 test_rd(u32 r);
void test_wr(u32 r, u32 v);
static inline u32 rd(u32 r) { return test_rd(r); }
static inline void wr(u32 r, u32 v) { test_wr(r, v); }
#else
static inline u32 rd(u32 r) { return *(volatile u32 *)(mmio + r); }
static inline void wr(u32 r, u32 v) { *(volatile u32 *)(mmio + r) = v; }
#endif
static inline void wrp(u32 r, u32 v) { wr(r, v); (void)rd(r); }

static int kapi_has(size_t end) { return K->size >= end; }
#define KAPI_HAS(field) kapi_has(offsetof(struct vmd_kapi, field) + sizeof(void *))

/* ------------------------------------------------------------ the chip */
static const char *chip_name(u16 dev)               /* 0: not Gen9 */
{
    switch (dev >> 8) {
    case 0x19: return "Skylake";
    case 0x59: return "Kaby Lake";
    case 0x3E: return "Coffee Lake";
    case 0x87: return (dev & 0xF0) == 0xC0 ? "Amber Lake" : 0;
    case 0x9B: return "Comet Lake";
    }
    return 0;
}

/* ------------------------------------------------------------ the pipes */
static int pipe_powered(int p)                      /* B and C are in power well 2: reads are 0 without it */
{
    return p == 0 || (rd(PWR_WELL_CTL2) & PWR_WELL_PW2_STATE);
}
/* The eDP transcoder takes some pipe's picture, instead of that pipe's own */
static int on_edp(int p)
{
    u32 e = rd(DDI_FUNC_CTL_EDP);
    if (!(e & DDI_FUNC_ENABLE)) return 0;
    int in = (int)DDI_FUNC_EDP_INPUT(e);
    return (in == 5 ? 1 : in == 6 ? 2 : 0) == p;
}
static u32 conf_of(int p) { return on_edp(p) ? PIPECONF_EDP : PIPECONF(p); }
static int pipe_lit(int p)
{
    return pipe_powered(p) && (rd(conf_of(p)) & PIPECONF_ENABLE) && (rd(PLANE_CTL(p)) & PLANE_ENABLE);
}
static u32 src_w(int p) { return ((rd(PIPESRC(p)) >> 16) & 0x1FFF) + 1; }
static u32 src_h(int p) { return (rd(PIPESRC(p)) & 0xFFF) + 1; }

/* Does pipe p show the framebuffer vmdos draws on? Its plane reads graphics
   memory, which the CPU sees through BAR 2 */
static int shows(int p, const struct vmd_screen *s)
{
    if (!pipe_lit(p) || s->phys < aperture) return 0;
    u32 off = sc[p].on ? sc[p].o_off : rd(PLANE_OFFSET(p));
    u64 at = (u64)(rd(PLANE_SURF(p)) & ~0xFFFu) + (u64)(off >> 16) * s->pitch + (off & 0xFFFF) * 4u;
    return at == s->phys - aperture;
}

static void why(const char *w) { if (KAPI_HAS(scaler_why) && K->scaler_why) K->scaler_why(w); }

/* The registers a scaling needs land at the next vertical blank, each group
   at its arming write: don't straddle one. Waits for the top of the
   picture's lower half at most (a frame); a pipe that doesn't scan: goes on. */
static void clear_of_vblank(int p)
{
    u32 vdisp = (rd(on_edp(p) ? VTOTAL_EDP : VTOTAL(p)) & 0xFFF) + 1;
    for (int i = 0; i < 5000; i++) {                                /* 50 ms */
        if ((rd(PIPEDSL(p)) & 0x1FFF) < vdisp * 3 / 4) return;
        udelay(10);
    }
}
static int next_frame(int p)                                        /* 0: it came */
{
    u32 f = rd(PIPE_FRMCOUNT(p));
    for (int i = 0; i < 5000; i++) {
        if (rd(PIPE_FRMCOUNT(p)) != f) return 0;
        udelay(10);
    }
    return -1;
}

/* An underrun (the pipe ran out of pixels: a shifted or flashing picture) is
   kept in IIR once unmasked; without its IER bit it's no interrupt */
static void watch_underruns(int p)
{
    if (rd(DE_PIPE_IER(p)) & PIPE_UNDERRUN) return;                 /* not ours to unmask */
    u32 m = rd(DE_PIPE_IMR(p));
    if (m & PIPE_UNDERRUN) { sc[p].imr = 1; wrp(DE_PIPE_IMR(p), m & ~PIPE_UNDERRUN); }
    wrp(DE_PIPE_IIR(p), PIPE_UNDERRUN);
}
static void count_underruns(int p)
{
    if (!sc[p].on || !(rd(DE_PIPE_IIR(p)) & PIPE_UNDERRUN)) return;
    underruns[p]++;
    wrp(DE_PIPE_IIR(p), PIPE_UNDERRUN);
}

/* --------------------------------------------------------- the scaler */
/* Which scaler, and whether pipe p's plane can be scaled as it is now.
   Nothing is written. 0: yes */
static int can_scale(int p, const struct vmd_screen *s)
{
    if (sc[p].on) return 0;
    u32 c = rd(PLANE_CTL(p));
    if (PLANE_FORMAT(c) != PLANE_FORMAT_8888 || PLANE_TILED(c) || PLANE_ROTATE(c)) {
        say("pipe %c: plane %08x isn't a plain 32-bit framebuffer: not scaled", 'A' + p, c);
        why("the screen's format");
        return -1;
    }
    if (src_w(p) != s->w || src_h(p) != s->h || rd(PLANE_POS(p)) ||
        rd(PLANE_SIZE(p)) != ((s->h - 1) << 16 | (s->w - 1))) {
        say("pipe %c is %ux%u, its plane %08x at %08x: not the whole %ux%u framebuffer: not scaled", 'A' + p,
            src_w(p), src_h(p), rd(PLANE_SIZE(p)), rd(PLANE_POS(p)), s->w, s->h);
        why("the screen's size");
        return -1;
    }
    if (rd(conf_of(p)) & PIPECONF_INTERLACE) { why("an interlaced screen"); return -1; }
    if (rd(DPFC_CONTROL) & DPFC_EN) {                               /* tied to the plane's size */
        say("framebuffer compression is on (%08x): not scaled", rd(DPFC_CONTROL));
        why("framebuffer compression is on");
        return -1;
    }
    int id = -1, fw = -1;
    for (int i = 0; i < (p == 2 ? 1 : 2); i++)
        if (rd(PS_CTRL(p, i)) & PS_SCALER_EN) fw = i; else if (id < 0) id = i;
    if (id < 0) {
        say("pipe %c: no scaler left (%08x %08x)", 'A' + p, rd(PS_CTRL(p, 0)), p == 2 ? 0 : rd(PS_CTRL(p, 1)));
        why("its scaler is taken");
        return -1;
    }
    sc[p].id = id;
    sc[p].fw = fw;
    return 0;
}

/* Linux: skl_update_plane with a scaler. a: sx sy sw sh dx dy dw dh */
static void scale_pipe(int p, const u32 *a)
{
    struct scaled *s = &sc[p];
    int id = s->id, first = !s->on;
    if (first) {
        s->o_size = rd(PLANE_SIZE(p)); s->o_pos = rd(PLANE_POS(p)); s->o_off = rd(PLANE_OFFSET(p));
        s->o_gate = rd(PS_PWR_GATE(p, id)); s->o_vph = rd(PS_VPHASE(p, id)); s->o_hph = rd(PS_HPHASE(p, id));
        s->o_fw_ctrl = s->fw >= 0 ? rd(PS_CTRL(p, s->fw)) : 0;
        s->imr = 0;
        underruns[p] = 0;
        watch_underruns(p);
    }
    int plain = a[2] == a[6] && a[3] == a[7] && !a[4] && !a[5] && a[6] == src_w(p) && a[7] == src_h(p);   /* a mode of the picture's size */
    /* Linux: high quality takes both of the pipe's scalers, and only scaler
       0 does it; pipe C has one */
    u32 mode = p != 2 && s->fw < 0 && !want_dyn ? PS_MODE_HQ : PS_MODE_DYN;
    clear_of_vblank(p);
    if (first && s->fw >= 0 && (s->o_fw_ctrl & PS_MODE_MASK) == PS_MODE_HQ) {
        wr(PS_CTRL(p, s->fw), (s->o_fw_ctrl & ~PS_MODE_MASK) | PS_MODE_DYN);
        wr(PS_WIN_SZ(p, s->fw), rd(PS_WIN_SZ(p, s->fw)));
    }
    wr(PLANE_OFFSET(p), s->o_off + (a[1] << 16 | a[0]));
    wr(PLANE_SIZE(p), (a[3] - 1) << 16 | (a[2] - 1));
    wr(PS_CTRL(p, id), plain ? 0 : PS_SCALER_EN | PS_PLANE_SEL_1 | mode);
    wr(PS_PWR_GATE(p, id), 0);
    wr(PS_VPHASE(p, id), PS_PHASE_RGB);
    wr(PS_HPHASE(p, id), PS_PHASE_RGB);
    wr(PS_WIN_POS(p, id), plain ? 0 : a[4] << 16 | a[5]);
    wr(PS_WIN_SZ(p, id), plain ? 0 : a[6] << 16 | a[7]);
    wr(PLANE_POS(p), 0);                                            /* the scaler's window places it */
    wr(PLANE_CTL(p), rd(PLANE_CTL(p)) | PLANE_ENABLE);              /* (off after a mode change) */
    wrp(PLANE_SURF(p), rd(PLANE_SURF(p)));
    s->on = 1;
    int e = next_frame(p);
    if (plain) say("pipe %c: %ux%u as it is, no scaler%s", 'A' + p, a[2], a[3], e ? "; no new frame: is the pipe running?" : "");
    else say("GPU scaling: pipe %c %ux%u -> %ux%u at %u,%u, scaler %d%s%s", 'A' + p, a[2], a[3], a[6], a[7], a[4], a[5],
        id + 1, mode == PS_MODE_HQ ? " (HQ)" : "", e ? "; no new frame: is the pipe running?" : "");
}

/* Linux: skl_detach_scaler, and the plane as it was */
static void unscale_pipe(int p)
{
    struct scaled *s = &sc[p];
    if (!s->on) return;
    int id = s->id;
    count_underruns(p);
    clear_of_vblank(p);
    wr(PLANE_OFFSET(p), s->o_off);
    wr(PLANE_SIZE(p), s->o_size);
    wr(PLANE_POS(p), s->o_pos);
    wr(PS_CTRL(p, id), 0);
    wr(PS_PWR_GATE(p, id), s->o_gate);
    wr(PS_VPHASE(p, id), s->o_vph);
    wr(PS_HPHASE(p, id), s->o_hph);
    wr(PS_WIN_POS(p, id), 0);
    wr(PS_WIN_SZ(p, id), 0);
    if (s->fw >= 0 && rd(PS_CTRL(p, s->fw)) != s->o_fw_ctrl) {
        wr(PS_CTRL(p, s->fw), s->o_fw_ctrl);
        wr(PS_WIN_SZ(p, s->fw), rd(PS_WIN_SZ(p, s->fw)));
    }
    wrp(PLANE_SURF(p), rd(PLANE_SURF(p)));
    if (s->imr) wrp(DE_PIPE_IMR(p), rd(DE_PIPE_IMR(p)) | PIPE_UNDERRUN);
    s->on = 0;
    next_frame(p);
    say("GPU scaling off (pipe %c)%s", 'A' + p, underruns[p] ? ": there were underruns" : "");
}
static void unscale(void) { for (int p = 0; p < 3; p++) unscale_pipe(p); }

/* --------------------------------------------------- the port's own mode */
static int wait_bits(u32 reg, u32 m, u32 v, u32 us)
{
    for (u32 t = 0; t < us; t += 10) {
        if ((rd(reg) & m) == v) return 0;
        udelay(10);
    }
    return (rd(reg) & m) == v ? 0 : -1;
}

/* Linux: do_gmbus_xfer with an index transfer, as hswhdmi's */
static int gmbus_wait(u32 bit)
{
    for (int i = 0; i < 5000; i++) {                                /* 50 ms */
        u32 s = rd(GMBUS2);
        if (s & GMBUS_SATOER) return -2;                            /* NAK */
        if (s & bit) return 0;
        udelay(10);
    }
    return -1;
}
static int ddc_read(u32 pin, u32 off, u8 *buf, u32 len)
{
    for (int attempt = 0; attempt < 2; attempt++) {
        wr(GMBUS4, 0);
        wr(GMBUS5, 0);
        wr(GMBUS0, pin);                                            /* 100 kHz */
        wr(GMBUS1, GMBUS_CYCLE_INDEX | GMBUS_CYCLE_WAIT | len << 16 | off << 8 | 0x50u << 1 | 1 | GMBUS_SW_RDY);
        u32 n = 0;
        int err = 0;
        while (n < len) {
            if ((err = gmbus_wait(GMBUS_HW_RDY))) break;
            u32 v = rd(GMBUS3);
            for (int k = 0; k < 4 && n < len; k++, v >>= 8) buf[n++] = (u8)v;
        }
        if (!err) err = gmbus_wait(GMBUS_HW_WAIT_PHASE);
        if (!err) wr(GMBUS1, GMBUS_CYCLE_STOP | GMBUS_SW_RDY);
        wait_bits(GMBUS2, GMBUS_ACTIVE, 0, 10000);
        if (err) { wr(GMBUS1, GMBUS_SW_CLR_INT); wr(GMBUS1, 0); }
        wr(GMBUS0, 0);
        if (!err) return 0;
        if (err == -1) break;                                       /* a timeout won't get better */
    }
    return -1;
}
static int read_edid(u32 pin, u8 *e)                                /* its blocks (2 at most), 0: none answers */
{
    memset(e, 0, 256);
    for (int b = 0; b < 2; b++) {
        u8 s = 0;
        if (ddc_read(pin, 128u * (u32)b, e + 128 * b, 128)) return b;
        for (int i = 0; i < 128; i++) s += e[128 * b + i];
        if (s || (!b && memcmp(e, "\x00\xFF\xFF\xFF\xFF\xFF\xFF\x00", 8))) return b;
        if (!e[126]) return 1;
    }
    return 2;
}
/* Port B..D's monitor. The DDC pins are wired in one order with the 100
   and 200 series' chips, in another with the 300 and 400 series' (Linux:
   g4x_, cnp_port_to_ddc_pin); a board may do as it likes (the VBT says):
   then whichever pin has the one monitor there is */
static int port_edid(int port, u8 *e)
{
    static const struct vmd_pci isa = { 0, 0x1F, 0 };
    static const u8 pins[2][4] = { { 0, 5, 4, 6 }, { 0, 1, 2, 4 } };
    u32 id = K->pci_read(&isa, 0) >> 16 & 0xFF80;
    int cnp = id == 0xA300 || id == 0x9D80 || id == 0x0280 || id == 0x0680 || id == 0xA380, n = read_edid(pins[cnp][port], e);
    if (n) return n;
    u32 found = 0;
    for (u32 pin = 1; pin <= 6; pin++) if (pin != pins[cnp][port] && read_edid(pin, e)) { if (found) return 0; found = pin; }
    return found ? read_edid(found, e) : 0;
}

/* Linux: skl_ddi_calculate_wrpll: cfgcr1 and cfgcr2 for a TMDS clock */
static int pll_calc(u32 khz, u32 *cfg1, u32 *cfg2)
{
    static const u8 divs[] = { 4, 6, 8, 10, 12, 14, 16, 18, 20, 24, 28, 30, 32, 36, 40, 42, 44, 48, 52, 54, 56, 60, 64, 66, 68,
                               70, 72, 76, 78, 80, 84, 88, 90, 92, 96, 98 };
    static const struct { u32 mhz, code; } central[3] = { { 8400, 3 }, { 9000, 1 }, { 9600, 0 } };
    u64 afe = (u64)khz * 5000, best = ~0ull, dco = 0;
    u32 p = 0, code = 0;
    for (int c = 0; c < 3; c++)
        for (unsigned i = 0; i < sizeof divs; i++) {
            u64 f = divs[i] * afe, m = central[c].mhz * 1000000ull, dev = 10000 * (f > m ? f - m : m - f) / m;
            if (dev >= (f >= m ? 100 : 600) || dev >= best) continue;       /* +1%, -6% of the middle */
            best = dev; dco = f; p = divs[i]; code = central[c].code;
        }
    if (!p) return -1;                                              /* (Linux's odd dividers fill gaps at 194-197, 242-263 and past 323 MHz) */
    u32 half = p / 2, p0, p1, p2;
    if (half == 1 || half == 2 || half == 3 || half == 5) { p0 = 2; p1 = 1; p2 = half; }
    else if (half % 2 == 0) { p0 = 2; p1 = half / 2; p2 = 2; }
    else if (half % 3 == 0) { p0 = 3; p1 = half / 3; p2 = 2; }
    else { p0 = 7; p1 = half / 7; p2 = 2; }
    u32 pdiv = p0 == 2 ? 1 : p0 == 3 ? 2 : 4, kdiv = p2 == 5 ? 0 : p2 == 2 ? 1 : p2 == 3 ? 2 : 3;
    u32 whole = (u32)(dco / 24000000), frac = (u32)((dco / 24 - whole * 1000000ull) * 0x8000 / 1000000);
    *cfg1 = CFGCR1_ENABLE | frac << 9 | whole;
    *cfg2 = p1 << 8 | (p1 != 1 ? 1u << 7 : 0) | kdiv << 5 | pdiv << 2 | code;
    return 0;
}
static u32 pll_khz(u32 cfg1, u32 cfg2)                              /* Linux: skl_calc_wrpll_link */
{
    static const u8 pd[8] = { 1, 2, 3, 0, 7, 0, 0, 0 }, kd[4] = { 5, 2, 3, 1 };
    u32 p = pd[cfg2 >> 2 & 7] * kd[cfg2 >> 5 & 3] * (cfg2 & 1u << 7 ? cfg2 >> 8 & 0xFF : 1);
    return p ? ((cfg1 & 0x1FF) * 24000 + (cfg1 >> 9 & 0x7FFF) * 24000 / 0x8000) / (p * 5) : 0;
}

/* What a VGA puts out for text and 320x200 (VESA DMT) */
static const struct vmode vga70 = { 28320, 720, 738, 846, 900, 400, 412, 414, 449, 0, 1, 0, 4, 3 };

/* Can pipe p's port change its mode? The firmware's is noted, and the
   monitor's modes. 0: no, why() said */
static int modes_ready(int p)
{
    static u8 e[256];
    if (mp == p) return 1;
    u32 f = rd(DDI_FUNC_CTL(p)), c2 = rd(DPLL_CTRL2);
    int port = (int)DDI_FUNC_PORT(f), pll = (int)CTRL2_PLL_OF(c2, port);
    const char *no = 0;
    if (on_edp(p) || DDI_FUNC_MODE(f) > 1 || port < 1 || port > 3) no = "only HDMI ports change modes";
    else if (f & DDI_FUNC_HDMI2) no = "the port is past 340 MHz";
    else if (f & DDI_FUNC_BPC) no = "the port has deep color on";
    else if ((rd(HTOTAL(p)) & 0x1FFF) + 1 != src_w(p) || (rd(VTOTAL(p)) & 0xFFF) + 1 != src_h(p)) no = "the firmware scales already";
    else if (!pll || !(rd(pll_ctl[pll]) & PLL_ENABLE) || !(rd(DPLL_CTRL1) & CTRL1_HDMI(pll))) no = "the port's PLL isn't its own";
    for (int q = 0; q < 5 && !no; q++)
        if (q != port && !(c2 & CTRL2_CLK_OFF(q)) && (rd(DDI_BUF_CTL(q)) & DDI_BUF_ENABLE) && (int)CTRL2_PLL_OF(c2, q) == pll)
            no = "two ports share a PLL";
    if (!no) {
        nat.port = port; nat.pll = pll; nat.func = f;
        nat.cfg1 = rd(DPLL_CFGCR1(pll - 1)); nat.cfg2 = rd(DPLL_CFGCR2(pll - 1));
        nat.clock = pll_khz(nat.cfg1, nat.cfg2);
        if (nat.clock < 25000 || nat.clock > 340000) no = "the port's clock can't be read";
    }
    int n = no ? 0 : port_edid(port, e);
    if (!no && !n) no = "no EDID from the monitor";
    static const char *said;
    if (no) {                                                       /* (the resolution's list asks each time: said once) */
        if (no != said) say("modes: pipe %c (DDI_FUNC %08x, CTRL1 %08x, CTRL2 %08x): %s", 'A' + p, f, rd(DPLL_CTRL1), c2, no);
        said = no;
        return 0;
    }
    said = 0;
    nat.clksel = rd(TRANS_CLK_SEL(p)); nat.src = rd(PIPESRC(p)); nat.linetime = rd(PIPE_WM_LINETIME(p)); nat.dipctl = rd(DIP_CTL(p));
    for (u32 i = 0; i < 6; i++) nat.t[i] = rd(HTOTAL(p) + 4 * i);
    for (u32 i = 0; i < 8; i++) nat.avi[i] = rd(DIP_AVI_DATA(p, i));
    int all = vm_from_edid(e, n, modes);
    nmodes = 0;
    for (int i = 0; i < all; i++) { u32 a, b; if (!pll_calc(modes[i].clock, &a, &b)) modes[nmodes++] = modes[i]; }
    nres = nmodes;
    u32 a, b;
    if ((e[35] & 0x80) && !pll_calc(vga70.clock, &a, &b)) modes[nres++] = vga70;
    pref.clock = 0;
    vm_add_dtd(&pref, 0, e + 54);
    mp = p; mcur = mbase = -1;
    say("modes: port %c, DPLL %d, %u kHz; the monitor lists %d it knows", 'A' + port, pll, nat.clock, nmodes);
    for (int i = 0; i < nmodes; i++)
        printf("sklhdmi: mode %ux%u@%u, %u kHz%s\n", modes[i].hdisp, modes[i].vdisp, vm_hz(&modes[i]), modes[i].clock, modes[i].clock > nat.clock ? " (too fast)" : "");
    return 1;
}

/* Port and pipe off, then on in modes[i] (-1: as the firmware had it). The
   plane is left off: scale_pipe or plane_on follows. Linux:
   haswell_crtc_disable, haswell_crtc_enable. 0: frames come */
static int port_mode(int p, int i)
{
    const struct vmode *m = i < 0 ? 0 : &modes[i];
    int port = nat.port, pll = nat.pll, bad = 0;
    u32 cfg1 = nat.cfg1, cfg2 = nat.cfg2, func = nat.func, src = nat.src, lt = nat.linetime, t[6], avi[8];
    memcpy(t, nat.t, sizeof t);
    memcpy(avi, nat.avi, sizeof avi);
    if (m) {
        if (pll_calc(m->clock, &cfg1, &cfg2)) return -1;            /* nothing touched yet */
        t[0] = t[1] = (m->htot - 1u) << 16 | (m->hdisp - 1u);
        t[2] = (m->hse - 1u) << 16 | (m->hss - 1u);
        t[3] = t[4] = (m->vtot - 1u) << 16 | (m->vdisp - 1u);
        t[5] = (m->vse - 1u) << 16 | (m->vss - 1u);
        src = (m->hdisp - 1u) << 16 | (m->vdisp - 1u);
        func = (func & ~(DDI_FUNC_PVSYNC | DDI_FUNC_PHSYNC)) | (m->pvsync ? DDI_FUNC_PVSYNC : 0) | (m->phsync ? DDI_FUNC_PHSYNC : 0);
        lt = (m->htot * 8000u + m->clock - 1) / m->clock;
        u8 *b = (u8 *)avi, *pb = b + 4, s = 0;                      /* b[3]: the hole; pb[0]: the checksum */
        u32 ax = m->ax ? m->ax : m->hdisp, ay = m->ax ? m->ay : m->vdisp;
        pb[2] = (u8)((pb[2] & 0xC0) | (ax * 9 == ay * 16 ? 2 : ax * 3 == ay * 4 ? 1 : 0) << 4 | 8);
        pb[4] = m->vic;
        pb[0] = 0;
        for (int k = 0; k < 32; k++) if (k != 3) s += b[k];
        pb[0] = (u8)(0x100 - s);
    }
    /* off */
    wr(PLANE_CTL(p), rd(PLANE_CTL(p)) & ~PLANE_ENABLE);
    wrp(PLANE_SURF(p), rd(PLANE_SURF(p)));
    next_frame(p);
    unscale_pipe(p);
    wrp(PIPECONF(p), rd(PIPECONF(p)) & ~PIPECONF_ENABLE);
    if (wait_bits(PIPECONF(p), PIPECONF_ACTIVE, 0, 100000)) { say("pipe %c won't stop (%08x)", 'A' + p, rd(PIPECONF(p))); bad = 1; }
    wrp(DDI_FUNC_CTL(p), rd(DDI_FUNC_CTL(p)) & ~(DDI_FUNC_ENABLE | 7u << 28));
    if (nat.dipctl & DIP_AVI) wrp(DIP_CTL(p), rd(DIP_CTL(p)) & ~DIP_AVI);
    wrp(TRANS_CLK_SEL(p), 0);
    wrp(DDI_BUF_CTL(port), rd(DDI_BUF_CTL(port)) & ~DDI_BUF_ENABLE);
    if (wait_bits(DDI_BUF_CTL(port), DDI_BUF_IDLE, DDI_BUF_IDLE, 1000)) say("port %c doesn't go idle", 'A' + port);
    wrp(DPLL_CTRL2, rd(DPLL_CTRL2) | CTRL2_CLK_OFF(port));
    wrp(pll_ctl[pll], rd(pll_ctl[pll]) & ~PLL_ENABLE);
    /* on */
    wrp(DPLL_CFGCR1(pll - 1), cfg1);
    wrp(DPLL_CFGCR2(pll - 1), cfg2);
    wrp(pll_ctl[pll], rd(pll_ctl[pll]) | PLL_ENABLE);
    if (wait_bits(DPLL_STATUS, DPLL_LOCK(pll), DPLL_LOCK(pll), 5000)) {    /* no pipe on a clock that isn't there */
        say("DPLL %d doesn't lock (%08x %08x)", pll, cfg1, cfg2);
        mcur = i;
        return -1;
    }
    wrp(DPLL_CTRL2, rd(DPLL_CTRL2) & ~CTRL2_CLK_OFF(port));         /* (which PLL: as it was) */
    wrp(TRANS_CLK_SEL(p), nat.clksel);
    if (nat.dipctl & DIP_AVI) {
        for (u32 k = 0; k < 8; k++) wr(DIP_AVI_DATA(p, k), avi[k]);
        wrp(DIP_CTL(p), nat.dipctl);
    }
    for (u32 k = 0; k < 6; k++) wr(HTOTAL(p) + 4 * k, t[k]);
    wr(PIPESRC(p), src);
    wr(PIPE_WM_LINETIME(p), lt);
    wrp(DDI_FUNC_CTL(p), func);
    wrp(PIPECONF(p), rd(PIPECONF(p)) | PIPECONF_ENABLE);
    wrp(CHICKEN_TRANS(port), rd(CHICKEN_TRANS(port)) | TRAINING_OVERRIDE);
    udelay(1);
    wrp(CHICKEN_TRANS(port), rd(CHICKEN_TRANS(port)) & ~TRAINING_OVERRIDE);
    wrp(DDI_BUF_CTL(port), rd(DDI_BUF_CTL(port)) | DDI_BUF_ENABLE);
    if (wait_bits(PIPECONF(p), PIPECONF_ACTIVE, PIPECONF_ACTIVE, 100000) || next_frame(p) || next_frame(p)) {
        say("pipe %c doesn't run (%08x)", 'A' + p, rd(PIPECONF(p)));
        bad = 1;
    }
    mcur = i;
    if (m) say("port %c: %ux%u@%u, %u kHz%s", 'A' + port, m->hdisp, m->vdisp, vm_hz(m), m->clock, bad ? ": FAILED" : "");
    else say("port %c: the firmware's mode again%s", 'A' + port, bad ? ": FAILED" : "");
    return bad ? -1 : 0;
}
static void plane_on(int p)
{
    wr(PLANE_CTL(p), rd(PLANE_CTL(p)) | PLANE_ENABLE);
    wrp(PLANE_SURF(p), rd(PLANE_SURF(p)));
}
static void mode_back(void)                                         /* the mode of vmdos's screen, and all of the framebuffer on it */
{
    if (mcur == mbase) return;
    if (port_mode(mp, mbase)) modes_failed = 1;
    plane_on(mp);
}
/* The picture (a: as scale_pipe's) in a mode for it. 0: shown; 1: not
   done, the mode of vmdos's screen is on */
static int mode_show(int p, const struct vmd_screen *s, const u32 *a)
{
    if (!modes_ready(p)) { modes_failed = 1; return 1; }            /* (VMMOD sklhdmi modes asks again) */
    u32 b[8] = { a[0], a[1], a[2], a[3] };
    int i = vm_pick(modes, nmodes, nat.clock, a[2], a[3], s->w, s->h, a[6], a[7], b + 4);
    if (i < 0) { mode_back(); return 1; }
    if (i != mcur && port_mode(p, i)) {
        why("the monitor's mode didn't start");
        modes_failed = 1;
        mode_back();
        return 1;
    }
    scale_pipe(p, b);
    return 0;
}

static int offer(void);
static int scaler_show(u32 sx, u32 sy, u32 sw, u32 sh, u32 dx, u32 dy, u32 dw, u32 dh)
{
    if (sx == dx && sy == dy && sw == dw && sh == dh) { mode_back(); unscale(); return 0; }   /* back to normal */
    if (busy) return -1;                                            /* (asked again when it's done) */
    struct vmd_screen s;
    if (K->video_screen(&s, 0)) return -1;
    int on[3], n = 0;
    for (int p = 0; p < 3; p++) n += on[p] = shows(p, &s);
    if (!n) return -1;                                              /* another card's screen (status says) */
    if (disabled) { why("off (VMMOD sklhdmi on)"); return -1; }
    /* stretching up, inside the screen; Linux's limits: SKL_MIN/MAX_SRC/DST */
    if (s.bpp != 32 || sw < 8 || sh < 8 || dw < sw || dh < sh || sx + sw > s.w || sy + sh > s.h ||
        dx + dw > s.w || dy + dh > s.h || dw > 4096 || dh > 4096) { why("past the scaler's sizes"); return -1; }
    u32 a[8] = { sx, sy, sw, sh, dx, dy, dw, dh };
    if (ask_anew) { ask_anew = modes_failed = 0; if (mcur < 0) mp = -1; }     /* (the firmware's mode is noted from the registers) */
    if (want_modes && !modes_failed && n == 1) {
        int p = on[0] ? 0 : on[1] ? 1 : 2;
        if (mcur == mbase && can_scale(p, &s)) return -1;
        if (sc[p].fw < 0 && !mode_show(p, &s, a)) return 0;
    }
    if (dw * 100 > sw * max_scale || dh * 100 > sh * max_scale) { why("past maxscale"); return -1; }
    for (int p = 0; p < 3; p++) if (on[p] && can_scale(p, &s)) return -1;       /* all or none */
    for (int p = 0; p < 3; p++) if (on[p]) scale_pipe(p, a);
    return 0;
}
static const struct vmd_scaler scaler = { "sklhdmi (Intel Gen9 plane scaler)", scaler_show };

/* ------------------------------------------------- the resolution */
/* The monitor in another of its modes and vmdos drawing at that size
   (vmd_kapi.video_modes), as hswhdmi's and bswhdmi's. The framebuffer stays
   the firmware's, a smaller mode has its corner; so do the clocks and
   watermarks, which are enough for anything smaller and slower (modes.h). */
static int dark;                                                    /* a change failed and so did the way back: still the monitor's pipe */
static void size_of(int i, u32 *w, u32 *h, u32 *hz)                 /* mode i; -1: the firmware's */
{
    u32 ht = (nat.t[0] >> 16 & 0x1FFF) + 1, vt = (nat.t[3] >> 16 & 0x1FFF) + 1;
    *w = i < 0 ? (nat.src >> 16 & 0x1FFF) + 1 : modes[i].hdisp;
    *h = i < 0 ? (nat.src & 0xFFF) + 1 : modes[i].vdisp;
    *hz = i < 0 ? (nat.clock * 1000u + ht * vt / 2) / (ht * vt) : vm_hz(&modes[i]);
}
static int res_ok(int i)                                            /* one to offer (the firmware's own is listed as -1) */
{
    u32 w, h, hz, W, H, HZ;
    size_of(i, &w, &h, &hz);
    size_of(-1, &W, &H, &HZ);
    return w <= W && h <= H && hz >= 50 && modes[i].clock >= 25000 && modes[i].clock <= nat.clock && !(w == W && h == H && hz == HZ);
}
/* The pipe whose monitor can change, with vmdos's screen; -1: none */
static int res_pipe(struct vmd_screen *s)
{
    int p = -1, n = 0;
    if (!KAPI_HAS(video_screen) || K->video_screen(s, 0) || s->bpp != 32) return -1;
    if (dark) return mp;
    for (int q = 0; q < 3; q++) if (shows(q, s)) { p = q; n++; }
    if (n != 1 || !modes_ready(p) || can_scale(p, s)) return -1;    /* (can_scale: a plain framebuffer, all of it, no compression) */
    return p;
}
static int res_try(int p, int i)
{
    u32 w, h, hz;
    size_of(i, &w, &h, &hz);
    int e = port_mode(p, i);                                        /* the plane is off now */
    wr(PLANE_SIZE(p), (h - 1) << 16 | (w - 1));
    plane_on(p);
    mbase = i;
    dark = e != 0;
    return e;
}
static int res_set(int w, int h, int hz)
{
    struct vmd_screen was, to;
    int p = res_pipe(&was), to_i = -1, old = mbase;
    u32 a, b, c;
    if (p < 0) { say("the resolution can't be changed here"); return -1; }
    if (w || h) {
        size_of(-1, &a, &b, &c);
        if ((int)a != w || (int)b != h || (hz && (int)c != hz)) {
            for (int i = 0; i < nres && to_i < 0; i++) {
                if (!res_ok(i)) continue;
                size_of(i, &a, &b, &c);
                if ((int)a == w && (int)b == h && (!hz || (int)c == hz)) to_i = i;
            }
            if (to_i < 0) { say("%dx%d@%d isn't one of the monitor's modes", w, h, hz); return -1; }
        }
    }
    if (to_i == mbase && !dark) return 0;
    busy = 1;
    offer();                                                        /* the picture unscaled first */
    mode_back();
    unscale();
    size_of(to_i, &a, &b, &c);
    to = was;
    to.w = a; to.h = b;
    int e = K->video_screen(0, &to);
    if (e) say("vmdos can't draw at %ux%u", a, b);
    else if ((e = res_try(p, to_i)) != 0) {
        say("%ux%u@%u didn't come up: back to what it was", a, b, c);
        if (to_i != old) { K->video_screen(0, &was); res_try(p, old); }
        if (dark && mbase >= 0) {                                   /* nor did that: the firmware's */
            size_of(-1, &to.w, &to.h, &c);
            K->video_screen(0, &to);
            res_try(p, -1);
        }
    }
    busy = 0;
    offer();                                                        /* vmdos lays its picture out again */
    if (!e) say("the resolution: %ux%u@%u", a, b, c);
    return e ? -1 : 0;
}
static int res_modes(struct vmd_mode *v, int max)
{
    struct vmd_screen s;
    int n = 0;
    if (res_pipe(&s) < 0) return 0;
    for (int pass = 0; pass < 2; pass++)                            /* the monitor's own first */
        for (int i = -1; i < nres && n < max; i++) {
            u32 w, h, hz;
            if (i >= 0 && !res_ok(i)) continue;
            size_of(i, &w, &h, &hz);
            int own = pref.clock && w == pref.hdisp && h == pref.vdisp && hz == vm_hz(&pref);
            if (own == pass) continue;
            v[n].w = (u16)w; v[n].h = (u16)h; v[n].hz = (u16)hz;
            v[n++].flags = (u16)((i == mbase && !dark ? 1 : 0) | (own ? 2 : 0));
        }
    return n;
}
static const struct vmd_modes moder = { "sklhdmi", res_modes, res_set };

/* ----------------------------------------------------------- reporting */
static const char *const mode_name[8] = { "HDMI", "DVI", "DP", "DP MST", "FDI", "?", "?", "?" };

static int pipe_line(char *b, unsigned len, int p)                  /* "pipe A: 1920x1080 on port B (HDMI)..." */
{
    u32 f = rd(on_edp(p) ? DDI_FUNC_CTL_EDP : DDI_FUNC_CTL(p));
    struct vmd_screen s;
    int ours = KAPI_HAS(video_screen) && !K->video_screen(&s, 0) && shows(p, &s);
    return snprintf(b, len, "pipe %c: %ux%u on %s%c (%s)%s%s", 'A' + p, src_w(p), src_h(p),
                    on_edp(p) ? "the panel, port " : "port ", (char)(on_edp(p) ? 'A' : 'A' + (int)DDI_FUNC_PORT(f)),
                    on_edp(p) ? "eDP" : mode_name[DDI_FUNC_MODE(f)], ours ? ", vmdos's screen" : "",
                    sc[p].on ? ", scaled" : "");
}

static int pipe_regs(char *b, unsigned len, int p, const char *nl)
{
    int e = on_edp(p), i2 = p == 2 ? 0 : 1;                         /* pipe C: one scaler, shown twice */
    return snprintf(b, len,
        "pipe %c: CONF %08x SRC %08x VTOTAL %08x FUNC %08x DSL %04x%s"
        " PLANE CTL %08x STRIDE %u POS %08x SIZE %08x SURF %08x OFFSET %08x%s"
        " WM0 %08x WM1 %08x BUF %08x IMR %08x IER %08x%s"
        " PS1 %08x %08x %08x PS2 %08x %08x %08x%s",
        'A' + p, rd(conf_of(p)), rd(PIPESRC(p)), rd(e ? VTOTAL_EDP : VTOTAL(p)), rd(e ? DDI_FUNC_CTL_EDP : DDI_FUNC_CTL(p)),
        rd(PIPEDSL(p)) & 0x1FFF, nl,
        rd(PLANE_CTL(p)), rd(PLANE_STRIDE(p)), rd(PLANE_POS(p)), rd(PLANE_SIZE(p)), rd(PLANE_SURF(p)), rd(PLANE_OFFSET(p)), nl,
        rd(PLANE_WM(p, 0)), rd(PLANE_WM(p, 1)), rd(PLANE_BUF_CFG(p)), rd(DE_PIPE_IMR(p)), rd(DE_PIPE_IER(p)), nl,
        rd(PS_CTRL(p, 0)), rd(PS_WIN_POS(p, 0)), rd(PS_WIN_SZ(p, 0)),
        rd(PS_CTRL(p, i2)), rd(PS_WIN_POS(p, i2)), rd(PS_WIN_SZ(p, i2)), nl);
}

static void report(void)                                            /* reads only; what the HDMI part will need too */
{
    static char b[700];
    struct vmd_screen s;
    printf("sklhdmi report: Intel %04x (%s) revision %02x, aperture %08x%08x\n", gpu_dev, chip_name(gpu_dev),
           K->pci_read(&gpu, 8) & 0xFF, (u32)(aperture >> 32), (u32)aperture);
    if (KAPI_HAS(video_screen) && !K->video_screen(&s, 0))
        printf(" vmdos draws at %08x%08x, %ux%u, %u bpp, pitch %u\n", (u32)(s.phys >> 32), (u32)s.phys, s.w, s.h, s.bpp, s.pitch);
    printf(" PWR_WELL %08x CDCLK %08x LCPLL1 %08x LCPLL2 %08x DFSM %08x SFUSE %08x\n", rd(PWR_WELL_CTL2), rd(CDCLK_CTL),
           rd(LCPLL1_CTL), rd(LCPLL2_CTL), rd(DFSM), rd(SFUSE_STRAP));
    printf(" DPLL CTRL1 %08x CTRL2 %08x STATUS %08x CFGCR %08x %08x, %08x %08x, %08x %08x\n", rd(DPLL_CTRL1), rd(DPLL_CTRL2),
           rd(DPLL_STATUS), rd(DPLL_CFGCR1(0)), rd(DPLL_CFGCR2(0)), rd(DPLL_CFGCR1(1)), rd(DPLL_CFGCR2(1)),
           rd(DPLL_CFGCR1(2)), rd(DPLL_CFGCR2(2)));
    printf(" DDI_BUF A-E %08x %08x %08x %08x %08x\n", rd(DDI_BUF_CTL(0)), rd(DDI_BUF_CTL(1)), rd(DDI_BUF_CTL(2)),
           rd(DDI_BUF_CTL(3)), rd(DDI_BUF_CTL(4)));
    printf(" eDP FUNC %08x PSR %08x FBC %08x ELD %08x\n", rd(DDI_FUNC_CTL_EDP), rd(EDP_PSR_CTL), rd(DPFC_CONTROL),
           pipe_powered(1) ? rd(AUD_PIN_ELD_CP_VLD) : 0);
    for (int p = 0; p < 3; p++) {
        if (!pipe_powered(p)) { printf(" pipe %c: no power\n", 'A' + p); continue; }
        pipe_regs(b, sizeof b, p, "\n");
        for (char *l = b, *e; *l; l = e + 1) {                      /* a line at a time: the log's lines are short */
            if (!(e = strchr(l, '\n'))) break;
            *e = 0;
            printf(" %s\n", l);
        }
    }
}

/* ----------------------------------------------------- the commands */
static void parse_args(const char *a)
{
    while (*a) {
        while (*a == ' ') a++;
        if (!strncmp(a, "maxscale=", 9)) {
            u32 v = (u32)strtoul(a + 9, 0, 10);
            if (v >= 100 && v <= 800) max_scale = v;
        } else if (!strncmp(a, "dyn", 3)) want_dyn = 1;
        else if (!strncmp(a, "hq", 2)) want_dyn = 0;
        while (*a && *a != ' ') a++;
    }
}
static int offer(void)                                              /* vmdos lays its picture out again (asks show() anew) */
{
    if (!KAPI_HAS(video_screen) || !K->video_scaler || !K->video_screen) return -1;
    K->video_scaler(&scaler);
    return 0;
}

static int control(int op, void *vbuf, unsigned len)
{
    char *buf = vbuf;
    unsigned n = 0;
#define ADD(...) do { if (n < len) n += (unsigned)snprintf(buf + n, len - n, __VA_ARGS__); } while (0)
    if (op == VMD_CTL_STATUS) {
        ADD("sklhdmi: Intel %04x (%s), GPU scaling %s\r\n", gpu_dev, chip_name(gpu_dev),
            disabled ? "off" : sc[0].on || sc[1].on || sc[2].on ? "in use" : "ready (Ctrl+Shift+F8)");
        if (want_modes) ADD("modes: %s\r\n", modes_failed ? "given up, see below (VMMOD sklhdmi modes tries again)" : mcur != mbase ? "the monitor is in one of its own" : "on");
        for (int p = 0; p < 3; p++) if (pipe_lit(p)) {
            count_underruns(p);
            char line[120];
            pipe_line(line, sizeof line, p);
            ADD("%s%s\r\n", line, sc[p].on && underruns[p] ? ", UNDERRUNS (try VMMOD sklhdmi on dyn)" : "");
        }
        for (const char *s = logbuf; *s && n + 3 < len; s++) {
            if (*s == '\n') buf[n++] = '\r';
            buf[n++] = *s;
        }
        buf[n < len ? n : len - 1] = 0;
        return 0;
    }
    if (op == VMD_CTL_SCAN) { ADD("sklhdmi: nothing to scan (VMMOD sklhdmi on | off | res | modes | regs | report)"); return 0; }
    /* VMD_CTL_SET: "on [args]", "off", "regs", "report", or just settings (then on) */
    char cmd[128];
    strncpy(cmd, buf, sizeof cmd - 1);
    cmd[sizeof cmd - 1] = 0;
    for (char *c = cmd; *c; c++) *c = (char)tolower(*c);           /* DOS users type in capitals */
    if (!strncmp(cmd, "report", 6)) {
        report();
        ADD("sklhdmi: in the kernel log (DMESG > file)");
        return 0;
    }
    if (!strncmp(cmd, "regs", 4)) {
        ADD("PWR_WELL %08x eDP FUNC %08x PSR %08x FBC %08x\r\n", rd(PWR_WELL_CTL2), rd(DDI_FUNC_CTL_EDP), rd(EDP_PSR_CTL), rd(DPFC_CONTROL));
        for (int p = 0; p < 3; p++) if (pipe_lit(p) && n < len) n += (unsigned)pipe_regs(buf + n, len - n, p, "\r\n");
        return 0;
    }
    if (!strncmp(cmd, "res", 3)) {                                  /* "res": the modes; "res 1280x720[@60]"; "res 0" */
        char *a = cmd + 3, *e;
        while (*a == ' ' || *a == '=') a++;
        if (*a) {
            int w = (int)strtoul(a, &e, 10), h = *e == 'x' ? (int)strtoul(e + 1, &e, 10) : 0, hz = *e == '@' ? (int)strtoul(e + 1, &e, 10) : 0;
            int r = res_set(w, h, hz);
            ADD("sklhdmi: %s (VMMOD sklhdmi shows the steps)", r ? "the resolution isn't changed" : "the resolution is changed");
            return r ? 1 : 0;
        }
        struct vmd_mode v[32];
        int k = res_modes(v, 32);
        ADD("sklhdmi: %s", k ? "the monitor's modes (* now):" : "no monitor whose resolution it can change (VMMOD sklhdmi says why)");
        for (int i = 0; i < k; i++) ADD("%s%s%ux%u@%u", i % 5 ? "  " : "\r\n  ", v[i].flags & 1 ? "*" : "", v[i].w, v[i].h, v[i].hz);
        return 0;
    }
    if (!strncmp(cmd, "modes", 5)) {
        want_modes = !strstr(cmd, "off");
        ask_anew = 1;
        offer();                                                    /* (the firmware's mode first) */
        ADD(want_modes ? "sklhdmi: the monitor's own modes, with GPU scaling (Ctrl+Shift+F8 or scale=gpu)" : "sklhdmi: the firmware's mode for everything");
        return 0;
    }
    if (!strncmp(cmd, "off", 3)) disabled = 1;
    else { disabled = 0; parse_args(!strncmp(cmd, "on", 2) ? cmd + 2 : cmd); }
    int e = offer();
    if (e) ADD("sklhdmi: this vmdos has no GPU scaling for modules");
    else if (disabled) ADD("sklhdmi: GPU scaling off");
    else ADD("sklhdmi: GPU scaling %s, up to %u.%02ux (scale=gpu or Ctrl+Shift+F8)", want_dyn ? "plain" : "high quality",
             max_scale / 100, max_scale % 100);
    return e ? 1 : 0;
#undef ADD
}

/* ---------------------------------------------------------------- init */
static int skl_init(const struct vmd_kapi *k)
{
    if (vmdlib_init(k, 16 << 10)) return 1;
    u32 id = K->pci_read(&gpu, 0);
    gpu_dev = (u16)(id >> 16);
    if ((id & 0xFFFF) != 0x8086 || !chip_name(gpu_dev)) {
        printf("sklhdmi: 00:02.0 is %04x:%04x, not Intel Gen9 graphics\n", id & 0xFFFF, gpu_dev);
        vmdlib_exit();
        return VMD_ERR_NODEV;
    }
    mmio = (volatile u8 *)K->map_bar(&gpu, 0, 2 << 20);
    if (!mmio) { printf("sklhdmi: can't map the GPU's registers\n"); vmdlib_exit(); return 2; }
    u32 lo = K->pci_read(&gpu, 0x18);
    aperture = (lo & ~0xFu) | ((lo & 6) == 4 ? (u64)K->pci_read(&gpu, 0x1C) << 32 : 0);
    say("Intel %04x (%s)", gpu_dev, chip_name(gpu_dev));
    if (KAPI_HAS(set_control)) K->set_control(control);
    struct vmd_screen s;
    int lit = 0, ours = 0;
    int have = KAPI_HAS(video_screen) && K->video_screen && !K->video_screen(&s, 0);
    for (int p = 0; p < 3; p++) if (pipe_lit(p)) {
        char line[120];
        pipe_line(line, sizeof line, p);
        say("%s", line);
        lit++;
        if (have) ours += shows(p, &s);
    }
    if (!lit) say("no pipe is lit");
    else if (have && !ours)
        say("vmdos's screen (%08x%08x) isn't on this card's pipes: no GPU scaling (VMMOD sklhdmi report)",
            (u32)(s.phys >> 32), (u32)s.phys);
    offer();                                                        /* asked at each layout: it may move here later */
    if (KAPI_HAS(video_modes)) K->video_modes(&moder);              /* DESK's Settings, monitor=match */
    return 0;
}

const struct vmd_module vmd_module = { VMD_MAGIC, VMD_ABI, "sklhdmi", "Intel Gen9 (Skylake to Comet Lake) GPU scaling, HDMI resolutions", 0, skl_init };
