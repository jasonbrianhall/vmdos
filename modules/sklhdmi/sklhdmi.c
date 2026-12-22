/* SKLHDMI.VMD: Intel Gen9 graphics: Skylake, Kaby Lake, Coffee Lake, Whiskey
   Lake, Amber Lake and Comet Lake (HD Graphics 510-530, HD/UHD 6xx, Iris
   540-655: 8086:19xx, 59xx, 3Exx, 87Cx, 9Bxx). Not Apollo/Gemini Lake.

   So far: what is lit, and the card's scaler. The HDMI port (sound on a lit
   one, lighting a dark one, as hswhdmi does) is not here yet; "report"
   gathers what that needs.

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

   VMMOD LOAD sklhdmi       load it (it changes nothing by itself)
   VMMOD sklhdmi            what it found and did
   VMMOD sklhdmi regs       the registers of the pipes that are lit
   VMMOD sklhdmi report     all of it into the kernel log (DMESG > file)
   VMMOD sklhdmi on [hq|dyn] [maxscale=300]
                            again with these: the scaler's high quality mode
                            (hq, the default where it can be) or the plain one
                            (dyn); at most this stretch, in hundredths (800)
   VMMOD sklhdmi off        no GPU scaling (vmdos scales)

   The registers are Linux's (i915_reg.h); not yet tried on a real one.
   Every step goes to the kernel log (DMESG). */
#include "../vmdlib.h"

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

/* only reported */
#define CDCLK_CTL               0x46000
#define LCPLL1_CTL              0x46010
#define LCPLL2_CTL              0x46014
#define DFSM                    0x51000
#define DPLL_CTRL1              0x6C058
#define DPLL_CTRL2              0x6C05C
#define DPLL_STATUS             0x6C060
#define DPLL_CFGCR1(n)          (0x6C040u + 8u * (n))
#define DPLL_CFGCR2(n)          (0x6C044u + 8u * (n))
#define DDI_BUF_CTL(port)       (0x64000u + 0x100u * (port))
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
    wr(PS_CTRL(p, id), PS_SCALER_EN | PS_PLANE_SEL_1 | mode);
    wr(PS_PWR_GATE(p, id), 0);
    wr(PS_VPHASE(p, id), PS_PHASE_RGB);
    wr(PS_HPHASE(p, id), PS_PHASE_RGB);
    wr(PS_WIN_POS(p, id), a[4] << 16 | a[5]);
    wr(PS_WIN_SZ(p, id), a[6] << 16 | a[7]);
    wr(PLANE_POS(p), 0);                                            /* the scaler's window places it */
    wrp(PLANE_SURF(p), rd(PLANE_SURF(p)));
    s->on = 1;
    int e = next_frame(p);
    say("GPU scaling: pipe %c %ux%u -> %ux%u at %u,%u, scaler %d%s%s", 'A' + p, a[2], a[3], a[6], a[7], a[4], a[5],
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

static int scaler_show(u32 sx, u32 sy, u32 sw, u32 sh, u32 dx, u32 dy, u32 dw, u32 dh)
{
    if (sx == dx && sy == dy && sw == dw && sh == dh) { unscale(); return 0; }   /* back to normal */
    struct vmd_screen s;
    if (K->video_screen(&s, 0)) return -1;
    int on[3], n = 0;
    for (int p = 0; p < 3; p++) n += on[p] = shows(p, &s);
    if (!n) return -1;                                              /* another card's screen (status says) */
    if (disabled) { why("off (VMMOD sklhdmi on)"); return -1; }
    /* stretching up, inside the screen; Linux's limits: SKL_MIN/MAX_SRC/DST */
    if (s.bpp != 32 || sw < 8 || sh < 8 || dw < sw || dh < sh || sx + sw > s.w || sy + sh > s.h ||
        dx + dw > s.w || dy + dh > s.h || dw > 4096 || dh > 4096) { why("past the scaler's sizes"); return -1; }
    if (dw * 100 > sw * max_scale || dh * 100 > sh * max_scale) { why("past maxscale"); return -1; }
    for (int p = 0; p < 3; p++) if (on[p] && can_scale(p, &s)) return -1;       /* all or none */
    u32 a[8] = { sx, sy, sw, sh, dx, dy, dw, dh };
    for (int p = 0; p < 3; p++) if (on[p]) scale_pipe(p, a);
    return 0;
}
static const struct vmd_scaler scaler = { "sklhdmi (Intel Gen9 plane scaler)", scaler_show };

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
    if (op == VMD_CTL_SCAN) { ADD("sklhdmi: nothing to scan (VMMOD sklhdmi on | off | regs | report)"); return 0; }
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
    return 0;
}

const struct vmd_module vmd_module = { VMD_MAGIC, VMD_ABI, "sklhdmi", "Intel Gen9 (Skylake to Comet Lake) GPU scaling", 0, skl_init };
