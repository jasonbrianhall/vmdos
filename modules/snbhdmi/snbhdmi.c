/* SNBHDMI.VMD: Intel Sandy Bridge and Ivy Bridge graphics (HD Graphics
   2000/3000, 2500/4000: 8086:0102-0126, 0152-016A), on a 6 or 7 series
   chipset.

     scaling    (vmd_kapi.video_scaler: scale=gpu, Ctrl+Shift+F8) a panel
                fitter per pipe, as Haswell's: the pipe reads the small
                picture, the fitter puts it in a window of the screen. The
                HDMI, DVI, VGA and DisplayPort ports are in the chipset, over
                a link (FDI) that must be trained again when its pipe has
                stopped. So the pipe isn't stopped: its source size, the
                plane and the fitter change between two frames, as Linux
                does when it takes over the firmware's picture (i915 v4.19:
                intel_display.c intel_update_pipe_config, ironlake_pfit_*)
     screens    every pipe that shows vmdos's framebuffer is scaled: the
                panel and a monitor cloned by the firmware, both
     sound      an HDMI port the firmware lit in HDMI mode: the monitor's
                ELD written, the port's audio on; the codec is on the PC's HD
                Audio controller (00:1B.0), which vmdos looks at again
                (vmd_kapi.audio_rescan). From intel_audio.c
                ilk_audio_codec_enable. A port lit in DVI mode has no room
                for sound: it is left as it is

   It doesn't light a dark port, nor change a port's mode: both need the
   link trained.

   VMMOD LOAD snbhdmi       load it: sound on a lit HDMI port
   VMMOD snbhdmi            what it found and did
   VMMOD snbhdmi on [port=b|c|d] [noaudio] [maxscale=300] [auto]
                            again with these: only that port; no sound; GPU
                            scaling stretches at most this much, in hundredths
                            (200, where Haswell's fitter began to shear: past
                            it vmdos draws the picture larger); auto forgets them
   VMMOD snbhdmi off        no GPU scaling, no sound
   VMMOD snbhdmi regs       the registers of the pipes that are lit
   VMMOD snbhdmi report     all of it into the kernel log (DMESG > file)

   The registers are Linux's (i915_reg.h); not yet tried on a real one.
   Every step goes to the kernel log (DMESG). */
#include "../vmdlib.h"
#include "../modes.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

/* ------------------------------------------------------------ registers */
#define PIPE(p, a)              ((a) + 0x1000u * (p))       /* A, B, C = 0, 1, 2 (C: Ivy Bridge) */
#define HTOTAL(p)               PIPE(p, 0x60000)
#define VTOTAL(p)               PIPE(p, 0x6000C)
#define PIPESRC(p)              PIPE(p, 0x6001C)
#define FDI_TX_CTL(p)           PIPE(p, 0x60100)            /* 31: the link to the chipset is on */
#define PIPEDSL(p)              PIPE(p, 0x70000)
#define PIPECONF(p)             PIPE(p, 0x70008)
#define  PIPECONF_ENABLE        (1u << 31)
#define  PIPECONF_INTERLACE     (7u << 21)
#define PIPE_FRMCOUNT(p)        PIPE(p, 0x70040)
#define DSPCNTR(p)              PIPE(p, 0x70180)
#define  DSP_ENABLE             (1u << 31)
#define  DSP_FORMAT(v)          (((v) >> 26) & 0xF)
#define  DSP_FORMAT_8888        6u
#define  DSP_ROTATE             (1u << 15)
#define  DSP_TILED              (1u << 10)
#define DSPLINOFF(p)            PIPE(p, 0x70184)
#define DSPSTRIDE(p)            PIPE(p, 0x70188)
#define DSPSURF(p)              PIPE(p, 0x7019C)            /* writing it arms the plane's others */
#define PF_CTL(p)               (0x68080u + 0x800u * (p))
#define  PF_ENABLE              (1u << 31)
#define  PF_PIPE_SEL(p)         ((u32)(p) << 29)            /* Ivy Bridge */
#define  PF_FILTER_MED_3x3      (1u << 23)
#define PF_WIN_POS(p)           (0x68070u + 0x800u * (p))
#define PF_WIN_SZ(p)            (0x68074u + 0x800u * (p))   /* writing it arms the others */
#define DPFC_CONTROL            0x43208                     /* framebuffer compression */
#define  DPFC_EN                (1u << 31)
#define DP_A                    0x64000                     /* the panel's own port */

/* the chipset's ports B, C, D = 1, 2, 3 */
#define PCH_HDMI(port)          (0xE1130u + 0x10u * (port))
#define  PORT_ENABLE            (1u << 31)
#define  PORT_PIPE_OF(v)        (((v) >> 29) & 3)
#define  PORT_HDMI_MODE         (1u << 9)
#define  PORT_AUDIO             (1u << 6)
#define PCH_LVDS                0xE1180
#define PCH_DP(port)            (0xE4000u + 0x100u * (port))

/* audio, per pipe; "ELD valid" per port */
#define AUD_CFG(p)              (0xE5000u + 0x100u * (p))
#define  AUD_N_VALUE_INDEX      (1u << 29)
#define  AUD_N_PROG_ENABLE      (1u << 28)
#define  AUD_N_MASK             (0xFFu << 20 | 0xFFFu << 4)
#define  AUD_PIXCLK_MASK        (0xFu << 16)
#define AUD_ELD_DATA(p)         (0xE5050u + 0x100u * (p))
#define AUD_CNTL_ST(p)          (0xE50B4u + 0x100u * (p))
#define  ELD_ADDRESS_MASK       (0x1Fu << 5)
#define AUD_CNTL_ST2            0xE50C0
#define  ELD_VALID(port)        (1u << (((port) - 1) * 4))

/* GMBUS (DDC), in the chipset */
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

/* --------------------------------------------------------------- state */
static volatile u8 *mmio;
static const struct vmd_pci gpu = { 0, 2, 0 }, isa = { 0, 0x1F, 0 }, hda = { 0, 0x1B, 0 };
static u16 gpu_dev;
static int ivb, npipes, chipset;                    /* chipset: 6, 7 (series), 0: another */
static u64 aperture;                                /* BAR 2: where the CPU sees graphics address 0 */

static u32 max_scale = 200;                         /* hundredths */
static int want_port = -1, want_noaudio, disabled;

static struct scaled {                              /* a pipe while it's scaled: what it was */
    int on;
    u32 src, lin, ctl, pos, sz;
} sc[3];

static struct {                                     /* the HDMI port whose sound is on */
    int on, port, pipe;
    char name[14];
    u8 eld[84];
    int eld_len, hdmi, audio;
} snd;

static char logbuf[1200];
static unsigned loglen;

static void say(const char *fmt, ...)
{
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    printf("snbhdmi: %s\n", line);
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

#ifdef SNBHDMI_TEST                    /* tests/snbhdmi: a fake register file */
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
static const char *chip_name(u16 dev)               /* Linux: INTEL_SNB_*, INTEL_IVB_* (not Valley View's 0155, 0157) */
{
    switch (dev) {
    case 0x0102: case 0x0106: case 0x010A: case 0x0112: case 0x0116: case 0x0122: case 0x0126: return "Sandy Bridge";
    case 0x0152: case 0x0156: case 0x015A: case 0x0162: case 0x0166: case 0x016A: return "Ivy Bridge";
    }
    return 0;
}

/* ------------------------------------------------------------ the pipes */
static int pipe_lit(int p) { return (rd(PIPECONF(p)) & PIPECONF_ENABLE) && (rd(DSPCNTR(p)) & DSP_ENABLE); }
static u32 src_w(int p) { return ((sc[p].on ? sc[p].src : rd(PIPESRC(p))) >> 16 & 0xFFF) + 1; }     /* before scaling */
static u32 src_h(int p) { return ((sc[p].on ? sc[p].src : rd(PIPESRC(p))) & 0xFFF) + 1; }
static u32 scr_w(int p) { return (rd(HTOTAL(p)) & 0x1FFF) + 1; }
static u32 scr_h(int p) { return (rd(VTOTAL(p)) & 0x1FFF) + 1; }

/* Does pipe p show the framebuffer vmdos draws on? */
static int shows(int p, const struct vmd_screen *s)
{
    if (!pipe_lit(p) || s->phys < aperture) return 0;
    return (u64)(rd(DSPSURF(p)) & ~0xFFFu) + (sc[p].on ? sc[p].lin : rd(DSPLINOFF(p))) == s->phys - aperture;
}

static void why(const char *w) { if (KAPI_HAS(scaler_why) && K->scaler_why) K->scaler_why(w); }

/* What is written takes effect at the next vertical blank, the plane at its
   arming write, the fitter at its own: not across one */
static void clear_of_vblank(int p)
{
    u32 h = scr_h(p);
    for (int i = 0; i < 5000; i++) {                                /* 50 ms */
        if ((rd(PIPEDSL(p)) & 0x1FFF) < h * 3 / 4) return;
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

/* --------------------------------------------------------- the fitter */
/* Pipe p's window for the box a (sx sy sw sh dx dy dw dh, framebuffer
   pixels) into w: x y w h on its screen. Nothing is written. 0: it can */
static int can_scale(int p, const struct vmd_screen *s, const u32 *a, u32 *w)
{
    u32 c = rd(DSPCNTR(p)), W = scr_w(p), H = scr_h(p);
    u32 ctl = sc[p].on ? sc[p].ctl : rd(PF_CTL(p)), pos = sc[p].on ? sc[p].pos : rd(PF_WIN_POS(p)), sz = sc[p].on ? sc[p].sz : rd(PF_WIN_SZ(p));
    if (DSP_FORMAT(c) != DSP_FORMAT_8888 || (c & (DSP_TILED | DSP_ROTATE))) {
        say("pipe %c: plane %08x isn't a plain 32-bit framebuffer: not scaled", 'A' + p, c);
        why("the screen's format");
        return -1;
    }
    if (rd(PIPECONF(p)) & PIPECONF_INTERLACE) { why("an interlaced screen"); return -1; }
    if (rd(DPFC_CONTROL) & DPFC_EN) { why("framebuffer compression is on"); return -1; }
    /* where the whole framebuffer is on the screen: all of it, or as the firmware's fitter puts it */
    u32 bx = 0, by = 0, bw = W, bh = H;
    if (ctl & PF_ENABLE) { bx = pos >> 16; by = pos & 0xFFFF; bw = sz >> 16; bh = sz & 0xFFFF; }
    if (src_w(p) != s->w || src_h(p) != s->h || !bw || !bh || bx + bw > W || by + bh > H || (!(ctl & PF_ENABLE) && (W != s->w || H != s->h))) {
        say("pipe %c shows %ux%u at %u,%u, %ux%u, on %ux%u: not the whole %ux%u framebuffer: not scaled", 'A' + p,
            src_w(p), src_h(p), bx, by, bw, bh, W, H, s->w, s->h);
        why("the screen's size");
        return -1;
    }
    w[0] = bx + a[4] * bw / s->w;    w[1] = by + a[5] * bh / s->h;
    w[2] = (a[6] * bw / s->w) & ~1u; w[3] = (a[7] * bh / s->h) & ~1u;
    if (w[2] < a[2] || w[3] < a[3]) { why("the firmware shrinks the screen"); return -1; }
    if (w[2] * 100 > a[2] * max_scale || w[3] * 100 > a[3] * max_scale) { why("past maxscale"); return -1; }
    return 0;
}

/* Linux: intel_update_pipe_config (PIPESRC, then the fitter), i9xx_update_plane */
static void set_pipe(int p, u32 src, u32 lin, u32 ctl, u32 pos, u32 sz)
{
    clear_of_vblank(p);
    wr(PIPESRC(p), src);
    wr(PF_CTL(p), ctl);
    wr(PF_WIN_POS(p), pos);
    wrp(PF_WIN_SZ(p), sz);
    wr(DSPLINOFF(p), lin);
    wrp(DSPSURF(p), rd(DSPSURF(p)));
}
static int scale_pipe(int p, const u32 *a, const u32 *w)
{
    struct scaled *s = &sc[p];
    int first = !s->on;
    if (first) {
        s->src = rd(PIPESRC(p)); s->lin = rd(DSPLINOFF(p));
        s->ctl = rd(PF_CTL(p)); s->pos = rd(PF_WIN_POS(p)); s->sz = rd(PF_WIN_SZ(p));
        s->on = 1;
    }
    set_pipe(p, (a[2] - 1) << 16 | (a[3] - 1), s->lin + a[1] * rd(DSPSTRIDE(p)) + a[0] * 4,
             PF_ENABLE | PF_FILTER_MED_3x3 | (ivb ? PF_PIPE_SEL(p) : 0), w[0] << 16 | w[1], w[2] << 16 | w[3]);
    int e = next_frame(p);
    if (e || first) say("GPU scaling: pipe %c %ux%u -> %ux%u at %u,%u%s", 'A' + p, a[2], a[3], w[2], w[3], w[0], w[1],
                        e ? ": no new frame comes" : "");
    return e;
}
static void unscale(void)
{
    for (int p = 0; p < npipes; p++) {
        struct scaled *s = &sc[p];
        if (!s->on) continue;
        set_pipe(p, s->src, s->lin, s->ctl, s->pos, s->sz);
        s->on = 0;
        next_frame(p);
        say("GPU scaling off (pipe %c)", 'A' + p);
    }
}

static int scaler_show(u32 sx, u32 sy, u32 sw, u32 sh, u32 dx, u32 dy, u32 dw, u32 dh)
{
    if (sx == dx && sy == dy && sw == dw && sh == dh) { unscale(); return 0; }  /* back to normal */
    struct vmd_screen s;
    if (K->video_screen(&s, 0)) return -1;
    int on[3] = { 0, 0, 0 }, n = 0;
    for (int p = 0; p < npipes; p++) n += on[p] = shows(p, &s);
    if (!n) return -1;                                              /* another card's screen (status says) */
    if (disabled) { why("off (VMMOD snbhdmi on)"); return -1; }
    if (s.bpp != 32 || sw < 64 || sh < 64 || dw < sw || dh < sh || sx + sw > s.w || sy + sh > s.h ||
        dx + dw > s.w || dy + dh > s.h) { why("past the fitter's sizes"); return -1; }
    u32 a[8] = { sx, sy, sw, sh, dx, dy, dw, dh }, w[3][4];
    for (int p = 0; p < npipes; p++) if (on[p] && can_scale(p, &s, a, w[p])) return -1;    /* all or none */
    for (int p = 0; p < npipes; p++)
        if (on[p] && scale_pipe(p, a, w[p])) { why("the pipe stopped"); unscale(); return -1; }
    return 0;
}
static const struct vmd_scaler scaler = { "snbhdmi (Sandy/Ivy Bridge panel fitter)", scaler_show };

/* ---------------------------------------------------------- the monitor */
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
/* Linux: do_gmbus_xfer with an index transfer, as hswhdmi's */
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
        for (int i = 0; i < 1000 && (rd(GMBUS2) & GMBUS_ACTIVE); i++) udelay(10);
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
/* The port's usual pin (Linux: g4x_port_to_ddc_pin), else the one pin that
   has a monitor (4: port C, 5: B, 6: D, 2: VGA, 3: the panel: not those) */
static int port_edid(int port, u8 *e)
{
    static const u8 pins[4] = { 0, 5, 4, 6 };
    int n = read_edid(pins[port], e);
    if (n) return n;
    u32 found = 0;
    for (u32 pin = 4; pin <= 6; pin++) if (pin != pins[port] && read_edid(pin, e)) { if (found) return 0; found = pin; }
    return found ? read_edid(found, e) : 0;
}

/* Linux: drm_detect_hdmi_monitor, drm_detect_monitor_audio, drm_edid_to_eld */
static void parse_edid(const u8 *e, int blocks)
{
    const u8 *c = blocks > 1 && e[128] == 0x02 ? e + 128 : 0;
    u8 *eld = snd.eld;
    int mnl = 0, sads = 0;
    snd.hdmi = snd.audio = snd.eld_len = 0;
    memset(snd.name, 0, sizeof snd.name);
    memset(eld, 0, sizeof snd.eld);
    for (int d = 54; d <= 108; d += 18)
        if (!e[d] && !e[d + 1] && e[d + 3] == 0xFC) {               /* the monitor's name */
            for (mnl = 0; mnl < 13 && e[d + 5 + mnl] != 0x0A; mnl++) snd.name[mnl] = (char)e[d + 5 + mnl];
            while (mnl && snd.name[mnl - 1] == ' ') snd.name[--mnl] = 0;
        }
    memcpy(eld + 20, snd.name, (size_t)mnl);
    if (!c) return;                                                 /* no CTA block: DVI */
    if (c[3] & 0x40) snd.audio = 1;                                 /* basic audio */
    if (c[1] >= 3 && c[2] >= 4 && c[2] <= 127)
        for (int i = 4; i < c[2]; i += (c[i] & 0x1F) + 1) {
            int tag = c[i] >> 5, len = c[i] & 0x1F;
            const u8 *db = c + i;
            if (i + len >= c[2]) break;
            if (tag == 1) {                                         /* sound formats, 3 bytes each */
                int n = len / 3;
                if (n > 15 - sads) n = 15 - sads;
                memcpy(eld + 20 + mnl + sads * 3, db + 1, (size_t)n * 3);
                sads += n;
                if (n) snd.audio = 1;
            } else if (tag == 3 && len >= 5 && db[1] == 0x03 && db[2] == 0x0C && !db[3]) snd.hdmi = 1;
            else if (tag == 4 && len >= 1) eld[7] = db[1];          /* speakers */
        }
    if (snd.audio && !sads) { memcpy(eld + 20 + mnl, "\x09\x07\x01", 3); sads = 1; }    /* basic audio alone: stereo */
    eld[0] = 2 << 3;                                                /* ELD version: CEA-861-D */
    eld[4] = (u8)(c[1] << 5 | mnl);
    eld[5] = (u8)(sads << 4);                                       /* connection type 0: HDMI */
    memcpy(eld + 16, e + 8, 4);                                     /* manufacturer, product */
    eld[2] = (u8)((16 + mnl + sads * 3 + 3) / 4);
    snd.eld_len = 4 + eld[2] * 4;
    if (snd.eld_len > 84) snd.eld_len = 84;
}

/* --------------------------------------------------------------- sound */
/* The port's pixel clock as the audio side's code: from the timings (the
   chipset's PLL isn't read: 59.94 Hz is taken for 60, and the hardware
   counts the CTS itself). Linux: audio_config_hdmi_pixel_clock */
static u32 pixclk_code(int p)
{
    static const u32 c[] = { 25175, 25200, 27000, 27027, 54000, 54054, 74176, 74250, 148352, 148500 };
    u32 ht = (rd(HTOTAL(p)) >> 16 & 0x1FFF) + 1, vt = (rd(VTOTAL(p)) >> 16 & 0x1FFF) + 1;
    for (int i = 0; i < VM_KNOWN; i++) {
        const struct vmode *m = &vm_known[i].m;
        if (m->hdisp != scr_w(p) || m->vdisp != scr_h(p) || m->htot != ht || m->vtot != vt) continue;
        for (u32 k = 0; k < sizeof c / sizeof c[0]; k++) if (c[k] == m->clock) return k << 16;
    }
    return 1u << 16;                                                /* 25.2 MHz: bspec's default */
}
static void sound_off(void)                                         /* Linux: ilk_audio_codec_disable */
{
    if (!snd.on) return;
    wr(AUD_CFG(snd.pipe), (rd(AUD_CFG(snd.pipe)) & ~(AUD_N_VALUE_INDEX | AUD_N_MASK)) | AUD_N_PROG_ENABLE);
    wrp(AUD_CNTL_ST2, rd(AUD_CNTL_ST2) & ~ELD_VALID(snd.port));
    wrp(PCH_HDMI(snd.port), rd(PCH_HDMI(snd.port)) & ~PORT_AUDIO);
    snd.on = 0;
    say("HDMI sound off (port %c)", 'A' + snd.port);
    if (KAPI_HAS(audio_rescan)) K->audio_rescan();
}
static int sound_on(void)
{
    static u8 e[256];
    sound_off();
    if (want_noaudio) return -1;
    if (!chipset) { say("sound: not a 6 or 7 series chipset (%08x)", K->pci_read(&isa, 0)); return -1; }
    for (int port = 1; port <= 3; port++) {
        u32 v = rd(PCH_HDMI(port));
        if (!(v & PORT_ENABLE) || (want_port >= 0 && port != want_port)) continue;
        int p = (int)PORT_PIPE_OF(v), n;
        if (p >= npipes) { say("port %c is on, on no pipe (%08x)", 'A' + port, v); continue; }
        if (!(v & PORT_HDMI_MODE)) { say("port %c: the firmware lit it in DVI mode, which has no sound", 'A' + port); continue; }
        if (!(n = port_edid(port, e))) { say("port %c: no EDID from the monitor: no sound", 'A' + port); continue; }
        parse_edid(e, n);
        say("port %c: \"%s\" on pipe %c, %ux%u: %s, %s", 'A' + port, snd.name[0] ? snd.name : "?", 'A' + p, scr_w(p), scr_h(p),
            snd.hdmi ? "HDMI" : "DVI", snd.audio ? "takes sound" : "no sound");
        if (!snd.hdmi || !snd.audio || !snd.eld_len) continue;
        /* Linux: ilk_audio_codec_enable */
        wrp(PCH_HDMI(port), v | PORT_AUDIO);
        wr(AUD_CNTL_ST2, rd(AUD_CNTL_ST2) & ~ELD_VALID(port));
        wr(AUD_CNTL_ST(p), rd(AUD_CNTL_ST(p)) & ~ELD_ADDRESS_MASK);
        for (int i = 0; i < snd.eld_len; i += 4)                    /* the address steps by itself */
            wr(AUD_ELD_DATA(p), (u32)(snd.eld[i] | snd.eld[i + 1] << 8 | snd.eld[i + 2] << 16 | (u32)snd.eld[i + 3] << 24));
        wr(AUD_CNTL_ST2, rd(AUD_CNTL_ST2) | ELD_VALID(port));
        wrp(AUD_CFG(p), (rd(AUD_CFG(p)) & ~(AUD_N_VALUE_INDEX | AUD_N_PROG_ENABLE | AUD_PIXCLK_MASK)) | pixclk_code(p));
        snd.on = 1; snd.port = port; snd.pipe = p;
        say("HDMI sound on: port %c, ELD %d bytes, pixel clock code %u (Ctrl+Shift+F2 picks it)", 'A' + port, snd.eld_len, pixclk_code(p) >> 16);
        if ((K->pci_read(&hda, 0) & 0xFFFF) != 0x8086) say("sound: no HD Audio controller at 00:1b.0 (off in the firmware's setup?)");
        if (KAPI_HAS(audio_rescan)) K->audio_rescan();
        return 0;
    }
    return -1;
}

/* ----------------------------------------------------------- reporting */
static int pipe_line(char *b, unsigned len, int p)
{
    struct vmd_screen s;
    int ours = KAPI_HAS(video_screen) && !K->video_screen(&s, 0) && shows(p, &s);
    return snprintf(b, len, "pipe %c: %ux%u on %ux%u%s%s%s", 'A' + p, src_w(p), src_h(p), scr_w(p), scr_h(p),
                    rd(FDI_TX_CTL(p)) >> 31 ? " (a chipset port)" : " (the panel's own port)", ours ? ", vmdos's screen" : "",
                    sc[p].on ? ", scaled" : "");
}
static int pipe_regs(char *b, unsigned len, int p, const char *nl)
{
    return snprintf(b, len, "pipe %c: CONF %08x SRC %08x HTOTAL %08x VTOTAL %08x DSL %04x FDI %08x%s"
                    " DSPCNTR %08x STRIDE %u SURF %08x LINOFF %08x PF %08x %08x %08x%s",
                    'A' + p, rd(PIPECONF(p)), rd(PIPESRC(p)), rd(HTOTAL(p)), rd(VTOTAL(p)), rd(PIPEDSL(p)) & 0x1FFF, rd(FDI_TX_CTL(p)), nl,
                    rd(DSPCNTR(p)), rd(DSPSTRIDE(p)), rd(DSPSURF(p)), rd(DSPLINOFF(p)), rd(PF_CTL(p)), rd(PF_WIN_POS(p)), rd(PF_WIN_SZ(p)), nl);
}
static int port_regs(char *b, unsigned len, const char *nl)
{
    return snprintf(b, len, "HDMI B %08x C %08x D %08x LVDS %08x DP A %08x B %08x C %08x D %08x%s"
                    "FBC %08x AUD ST2 %08x CFG %08x %08x %08x%s",
                    rd(PCH_HDMI(1)), rd(PCH_HDMI(2)), rd(PCH_HDMI(3)), rd(PCH_LVDS), rd(DP_A), rd(PCH_DP(1)), rd(PCH_DP(2)), rd(PCH_DP(3)), nl,
                    rd(DPFC_CONTROL), rd(AUD_CNTL_ST2), rd(AUD_CFG(0)), rd(AUD_CFG(1)), rd(AUD_CFG(2)), nl);
}
static void report(void)                                            /* reads only */
{
    static char b[1200];
    struct vmd_screen s;
    printf("snbhdmi report: Intel %04x (%s), chipset %08x, aperture %08x%08x\n", gpu_dev, chip_name(gpu_dev), K->pci_read(&isa, 0),
           (u32)(aperture >> 32), (u32)aperture);
    if (KAPI_HAS(video_screen) && !K->video_screen(&s, 0))
        printf(" vmdos draws at %08x%08x, %ux%u, %u bpp, pitch %u\n", (u32)(s.phys >> 32), (u32)s.phys, s.w, s.h, s.bpp, s.pitch);
    int n = port_regs(b, sizeof b, "\n");
    for (int p = 0; p < npipes && n < (int)sizeof b; p++) n += pipe_regs(b + n, sizeof b - (unsigned)n, p, "\n");
    for (char *l = b, *e; (e = strchr(l, '\n')); l = e + 1) { *e = 0; printf(" %s\n", l); }     /* the log's lines are short */
}

/* ----------------------------------------------------- the commands */
static void parse_args(const char *a)
{
    while (*a) {
        while (*a == ' ') a++;
        if (!strncmp(a, "port=", 5)) want_port = a[5] >= 'b' && a[5] <= 'd' ? a[5] - 'a' : -1;
        else if (!strncmp(a, "maxscale=", 9)) {
            u32 v = (u32)strtoul(a + 9, 0, 10);
            if (v >= 100 && v <= 800) max_scale = v;
        } else if (!strncmp(a, "noaudio", 7)) want_noaudio = 1;
        else if (!strncmp(a, "auto", 4)) { want_port = -1; want_noaudio = 0; max_scale = 200; }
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
        ADD("snbhdmi: Intel %04x (%s), GPU scaling %s, HDMI sound %s\r\n", gpu_dev, chip_name(gpu_dev),
            disabled ? "off" : sc[0].on || sc[1].on || sc[2].on ? "in use" : "ready (Ctrl+Shift+F8)", snd.on ? "on" : "off");
        for (int p = 0; p < npipes; p++) if (pipe_lit(p)) {
            char line[120];
            pipe_line(line, sizeof line, p);
            ADD("%s\r\n", line);
        }
        for (const char *s = logbuf; *s && n + 3 < len; s++) {
            if (*s == '\n') buf[n++] = '\r';
            buf[n++] = *s;
        }
        buf[n < len ? n : len - 1] = 0;
        return 0;
    }
    if (op == VMD_CTL_SCAN) { ADD("snbhdmi: nothing to scan (VMMOD snbhdmi on | off | regs | report)"); return 0; }
    /* VMD_CTL_SET: "on [args]", "off", "regs", "report", or just settings (then on) */
    char cmd[128];
    strncpy(cmd, buf, sizeof cmd - 1);
    cmd[sizeof cmd - 1] = 0;
    for (char *c = cmd; *c; c++) *c = (char)tolower(*c);           /* DOS users type in capitals */
    if (!strncmp(cmd, "report", 6)) {
        report();
        ADD("snbhdmi: in the kernel log (DMESG > file)");
        return 0;
    }
    if (!strncmp(cmd, "regs", 4)) {
        n = (unsigned)port_regs(buf, len, "\r\n");
        for (int p = 0; p < npipes; p++) if (pipe_lit(p) && n < len) n += (unsigned)pipe_regs(buf + n, len - n, p, "\r\n");
        return 0;
    }
    disabled = !strncmp(cmd, "off", 3);
    if (!disabled) parse_args(!strncmp(cmd, "on", 2) ? cmd + 2 : cmd);
    int e = offer();
    if (disabled) sound_off(); else sound_on();
    if (disabled) ADD("snbhdmi: GPU scaling and HDMI sound off");
    else ADD("snbhdmi: HDMI sound %s; GPU scaling %s (VMMOD snbhdmi shows the steps)", snd.on ? "on" : "off",
             e ? "needs a newer vmdos" : "ready (scale=gpu or Ctrl+Shift+F8)");
    return 0;
#undef ADD
}

/* ---------------------------------------------------------------- init */
static int snb_init(const struct vmd_kapi *k)
{
    if (vmdlib_init(k, 16 << 10)) return 1;
    u32 id = K->pci_read(&gpu, 0);
    gpu_dev = (u16)(id >> 16);
    if ((id & 0xFFFF) != 0x8086 || !chip_name(gpu_dev)) {
        printf("snbhdmi: 00:02.0 is %04x:%04x, not Sandy or Ivy Bridge graphics\n", id & 0xFFFF, gpu_dev);
        vmdlib_exit();
        return VMD_ERR_NODEV;
    }
    ivb = gpu_dev >= 0x0150;
    npipes = ivb ? 3 : 2;
    mmio = (volatile u8 *)K->map_bar(&gpu, 0, 2 << 20);
    if (!mmio) { printf("snbhdmi: can't map the GPU's registers\n"); vmdlib_exit(); return 2; }
    u32 lo = K->pci_read(&gpu, 0x18), pch = K->pci_read(&isa, 0) >> 16 & 0xFF80;    /* Linux: intel_pch_type */
    aperture = (lo & ~0xFu) | ((lo & 6) == 4 ? (u64)K->pci_read(&gpu, 0x1C) << 32 : 0);
    chipset = pch == 0x1C00 ? 6 : pch == 0x1E00 ? 7 : 0;
    say("Intel %04x (%s), %s series chipset", gpu_dev, chip_name(gpu_dev), chipset == 6 ? "6" : chipset == 7 ? "7" : "unknown");
    if (KAPI_HAS(set_control)) K->set_control(control);
    struct vmd_screen s;
    int lit = 0, ours = 0, have = KAPI_HAS(video_screen) && K->video_screen && !K->video_screen(&s, 0);
    for (int p = 0; p < npipes; p++) if (pipe_lit(p)) {
        char line[120];
        pipe_line(line, sizeof line, p);
        say("%s", line);
        lit++;
        if (have) ours += shows(p, &s);
    }
    if (!lit) say("no pipe is lit");
    else if (have && !ours) say("vmdos's screen (%08x%08x) isn't on this card's pipes: no GPU scaling (VMMOD snbhdmi report)", (u32)(s.phys >> 32), (u32)s.phys);
    sound_on();
    offer();                                                        /* asked at each layout: it may move here later */
    return 0;
}

const struct vmd_module vmd_module = { VMD_MAGIC, VMD_ABI, "snbhdmi", "Intel Sandy/Ivy Bridge GPU scaling, HDMI sound", 0, snb_init };
