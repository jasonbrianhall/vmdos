/* Host test for modules/bswhdmi: the module's own source, on a fake
   Cherryview: registers (rd/wr through test_rd/test_wr), the sideband with
   its PHYs, power unit and clocks, an OpRegion/VBT, a monitor on one port's
   DDC. Its register numbers, PLL settings and PHY writes are compared with
   Linux's (refs.h). Build:
     make -C tests/bswhdmi (gcc -m32: needs the 32-bit libc, gcc-multilib) */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>

/* vmdlib's names are libc's; the module only needs its declarations */
#include "vmdlib.h"
#include "refs.h"

static uint8_t regs[2 << 20];
static uint8_t opregion[8192];
static uint8_t fake_edid[256];
static int gm_pos, gm_pin, monitor_pin = 5, vbt_port = 1;
static uint32_t dpio[2][0x10000], punit[0x200], cck[0x100];
static int sb_dead, no_lock;
static uint16_t chip = 0x22B1;
static struct vmd_screen screen = { 0x80000000u, 1366, 768, 5504, 32, 16, 8, 0 };

static void k_log(const char *f, ...) { va_list ap; va_start(ap, f); vprintf(f, ap); va_end(ap); }
static void k_logv(const char *f, __builtin_va_list ap) { vprintf(f, ap); }
static void k_udelay(uint32_t us) { (void)us; }
static uint32_t k_pci_read(const struct vmd_pci *d, int off)
{
    if (d->dev == 0) return off == 0 ? 0x22808086 : off == 8 ? 0x06000035 : 0;
    if (d->dev == 0x1B) return off == 0 ? 0x22848086 : 0;
    return off == 0 ? (uint32_t)chip << 16 | 0x8086 : off == 8 ? 0x03000035 : off == 0x18 ? 0x8000000C : off == 0x5C ? 0x7C000001 :
           off == 0xFC ? 0xDAF4B018 : off == 0x10 ? 0x90000004 : off == 0x50 ? 0x0100 : 0;
}
static void k_pci_write(const struct vmd_pci *d, int off, uint32_t v) { (void)d; (void)off; (void)v; }
static int k_d0(const struct vmd_pci *d) { (void)d; return 0; }
static volatile void *k_map_bar(const struct vmd_pci *d, int bar, uint32_t len) { (void)d; (void)bar; (void)len; return regs; }
static uint64_t gtt[1 << 18];                       /* 2 MB: 1 GB of addresses */
static volatile void *k_map_phys(uint64_t p, uint32_t len)
{
    if (p >= 0x90800000u && p + len <= 0x90A00000u) return (uint8_t *)gtt + (p - 0x90800000u);
    return opregion;
}
static void *k_alloc(uint32_t n) { void *p = 0; return posix_memalign(&p, 4096, n) ? 0 : memset(p, 0, n); }
static void k_free(void *p, uint32_t n) { (void)n; free(p); }
static const struct vmd_modes *moder_got;
static int k_modes(const struct vmd_modes *m) { moder_got = m; return 0; }
static int screen_bad;
static int (*ctl_fn)(int, void *, unsigned);
static int k_set_control(int (*fn)(int, void *, unsigned)) { ctl_fn = fn; return 0; }
static int rescans, quirks;
static int k_quirk(const struct vmd_hda_quirk *q) { (void)q; quirks++; return 0; }
static int k_rescan(void) { rescans++; return 3; }
/* as src/video.c's: a new scaler puts the old picture back first */
static const struct vmd_scaler *scaler_got; static int gpu_now, relayouts;
static int k_scaler(const struct vmd_scaler *s)
{
    if (gpu_now) scaler_got->show(0, 0, screen.w, screen.h, 0, 0, screen.w, screen.h);
    gpu_now = 0; scaler_got = s; relayouts++;
    return 0;
}
static int k_screen(struct vmd_screen *now, const struct vmd_screen *to) { if (now) *now = screen; if (to) { if (screen_bad) return -1; screen = *to; } return 0; }
static volatile uint32_t tk;
static struct vmd_kapi kapi = { sizeof(struct vmd_kapi), VMD_ABI, k_log, k_logv, k_alloc, k_free, k_udelay, &tk,
    k_pci_read, k_pci_write, k_map_bar, k_d0, 0, 0, 0, 0, k_map_phys, k_set_control, k_quirk, k_rescan, k_scaler, k_screen, 0, 0, 0, 0, 0, k_modes };
const struct vmd_kapi *K;
int vmdlib_init(const struct vmd_kapi *k, uint32_t h) { (void)h; K = k; return 0; }
void vmdlib_exit(void) {}

static uint32_t R(uint32_t r) { return *(uint32_t *)(regs + r); }
static void W(uint32_t r, uint32_t v) { *(uint32_t *)(regs + r) = v; }
static struct lx_w wlog[16384]; static int nw;
static void note(uint32_t what, uint32_t r, uint32_t v) { if (nw < 16384) { wlog[nw].what = what; wlog[nw].reg = r; wlog[nw].val = v; nw++; } }

uint32_t test_rd(uint32_t r);
void test_wr(uint32_t r, uint32_t v);
#include "bswhdmi/bswhdmi.c"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int pipe_of(uint32_t r, uint32_t a) { for (int p = 0; p < 3; p++) if (r == PI(p, a)) return p; return -1; }
uint32_t test_rd(uint32_t r)
{
    static uint32_t n;
    CHECK(r != PHY_CONTROL, "PHY_CONTROL read (that can corrupt it)");
    if (r == GMBUS2) return gm_pin == monitor_pin ? GMBUS_HW_RDY | GMBUS_HW_WAIT_PHASE : GMBUS_SATOER;
    if (r == GMBUS3) { uint32_t v = 0; for (int k = 0; k < 4; k++) v |= (uint32_t)fake_edid[(gm_pos + k) & 255] << (8 * k); gm_pos += 4; return v; }
    if (pipe_of(r, PIPEDSL) >= 0) return n++ & 0x1FFF;
    if (pipe_of(r, FRMCOUNT) >= 0) return n++;
    if (pipe_of(r, PIPECONF) >= 0) return R(r) & PIPE_ENABLE ? R(r) | PIPE_ACTIVE : R(r) & ~PIPE_ACTIVE;
    if (r == IOSF_DOORBELL) return sb_dead ? IOSF_BUSY : 0;
    for (int p = 0; p < 3; p++) if (r == DPLL(p)) return R(r) | ((R(r) & DPLL_VCO) && !no_lock ? DPLL_LOCK : 0);
    return R(r);
}
void test_wr(uint32_t r, uint32_t v)
{
    if (r == IOSF_DOORBELL) {
        uint32_t port = (v >> 8) & 0xFF, op = (v >> 16) & 0xFF, a = R(IOSF_ADDR), d = R(IOSF_DATA);
        CHECK((v >> 24) == 0 && (v & 0xFF) == 0xF0, "doorbell %08x", v);
        int phy = port == L_IOSF_PORT_DPIO;
        if (port == L_IOSF_PORT_DPIO || port == L_IOSF_PORT_DPIO_2) {
            CHECK(op < 2 && a < 0x10000, "DPIO op %u %x", op, a);
            CHECK(!(punit[0x61] & (phy ? 3u << 24 : 3u << 10)), "PHY %d used without power", phy);
            if (op) { dpio[phy][a] = d; note((uint32_t)phy, a, d); } else W(IOSF_DATA, dpio[phy][a]);
        } else if (port == L_IOSF_PORT_PUNIT) {
            CHECK((op == 6 || op == 7) && a < 0x200, "punit op %u %x", op, a);
            if (op == 7) {
                if (a == 0x139) d &= ~DDR_REQ_ACK;                   /* taken */
                punit[a] = d;
                if (a == 0x60) punit[0x61] = d;
                if (a == 0x36) punit[a] = (d & ~DP_SSS_MASK_A) | (d & 3) << 16;
                note(4, a, d);
            } else W(IOSF_DATA, punit[a]);
        } else if (port == L_IOSF_PORT_CCK) { CHECK(op == 6, "cck written"); W(IOSF_DATA, cck[a & 0xFF]); }
        else CHECK(0, "sideband port %02x", port);
        return;
    }
    if (r == IOSF_ADDR || r == IOSF_DATA) { W(r, v); return; }
    note(2, r, v);
    if (r == GMBUS0) gm_pin = (int)(v & 0xFF);
    if (r == GMBUS1 && (v & GMBUS_SW_RDY) && (v & GMBUS_CYCLE_INDEX)) gm_pos = (int)((v >> 8) & 0xFF);
    int p = pipe_of(r, PIPECONF);
    if (p >= 0) {
        CHECK(!(v & PIPE_ACTIVE), "double wide written");
        if (!(v & PIPE_ENABLE)) CHECK(!(R(PI(p, DSPCNTR)) & DSP_ENABLE) && !(R(SP(p, SPCNTR)) & DSP_ENABLE), "pipe %d stopped under a plane", p);
        else CHECK(R(DPLL(p)) & DPLL_VCO, "pipe %d started without its PLL", p);
    }
    if ((p = pipe_of(r, PIPESTAT)) >= 0) v = v & 0x7FFF0000;         /* status: 1 clears */
    if (r == PFIT_CONTROL || r == TR(0, PIPESRC) || r == TR(1, PIPESRC) || r == TR(2, PIPESRC)) {
        p = r == PFIT_CONTROL ? (int)PFIT_PIPE_OF(v ? v : R(r)) : r == TR(0, PIPESRC) ? 0 : r == TR(1, PIPESRC) ? 1 : 2;
        CHECK(!(R(PI(p, PIPECONF)) & PIPE_ENABLE), "%06x changed with pipe %d running", r, p);
    }
    for (p = 0; p < 3; p++) if (r == DPLL(p) && !(v & DPLL_VCO)) CHECK(!(R(PI(p, PIPECONF)) & PIPE_ENABLE), "PLL %d off under its pipe", p);
    for (int q = 1; q <= 3; q++) if (r == HDMI_PORT(q) && (v & PORT_ENABLE) && !(R(r) & PORT_ENABLE)) CHECK(R(DPLL(PORT_PIPE_OF(v))) & DPLL_VCO, "port without a PLL");
    W(r, v);
}

static void fix_sum(uint8_t *b) { uint8_t s = 0; for (int i = 0; i < 127; i++) s += b[i]; b[127] = (uint8_t)(0x100 - s); }

static void make_edid(void)
{
    uint8_t *e = fake_edid;
    memset(e, 0, 256);
    memcpy(e, "\x00\xFF\xFF\xFF\xFF\xFF\xFF\x00", 8);
    e[8] = 0x4C; e[9] = 0x2D;                       /* "SAM" */
    e[10] = 0x34; e[11] = 0x12;                     /* product */
    e[18] = 1; e[19] = 3;
    /* DTD 1: 1920x1080@60, 148.5 MHz, +h +v */
    uint8_t d[18] = { 0x02, 0x3A, 0x80, 0x18, 0x71, 0x38, 0x2D, 0x40, 0x58, 0x2C, 0x45, 0x00, 0, 0, 0, 0, 0, 0x1E };
    memcpy(e + 54, d, 18);
    /* name descriptor */
    uint8_t n[18] = { 0, 0, 0, 0xFC, 0, 'T', 'E', 'S', 'T', ' ', 'T', 'V', 0x0A, ' ', ' ', ' ', ' ', ' ' };
    memcpy(e + 72, n, 18);
    e[126] = 1;
    fix_sum(e);
    uint8_t *c = e + 128;
    c[0] = 2; c[1] = 3; c[3] = 0x40 | 0x30;         /* basic audio, YCbCr */
    int i = 4;
    uint8_t vdb[] = { 0x43, 0x90, 0x04, 0x1F };     /* video: VIC 16 (native), 4, 31 */
    uint8_t adb[] = { 0x23, 0x09, 0x07, 0x07 };     /* audio: LPCM 2ch 32/44.1/48 kHz, 16/20/24 bit */
    uint8_t sdb[] = { 0x83, 0x01, 0x00, 0x00 };     /* speakers: FL/FR */
    uint8_t vsdb[] = { 0x65, 0x03, 0x0C, 0x00, 0x10, 0x00 };   /* HDMI, 1.0.0.0 */
    uint8_t vcdb[] = { 0xE2, 0x00, 0x40 };          /* video capability: QS */
    memcpy(c + i, vdb, sizeof vdb); i += sizeof vdb;
    memcpy(c + i, adb, sizeof adb); i += sizeof adb;
    memcpy(c + i, sdb, sizeof sdb); i += sizeof sdb;
    memcpy(c + i, vsdb, sizeof vsdb); i += sizeof vsdb;
    memcpy(c + i, vcdb, sizeof vcdb); i += sizeof vcdb;
    c[2] = (uint8_t)i;
    fix_sum(c);
}


static void make_vbt(void)
{
    memcpy(opregion, "IntelGraphicsMem", 16);
    uint8_t *v = opregion + 0x400;
    memcpy(v, "$VBT CHERRYVIEW     ", 20);
    v[28] = 0x30;                                    /* BDB at +30h */
    uint8_t *b = v + 0x30;
    memcpy(b, "BIOS_DATA_BLOCK ", 16);
    b[16] = 180; b[17] = 0;                          /* version 180 */
    b[18] = 22; b[19] = 0;                           /* header size */
    int i = 22;
    b[i++] = 1; b[i++] = 4; b[i++] = 0; i += 4;      /* section 1, 4 bytes */
    int csize = 33, nchild = 3;
    b[i++] = 2; b[i] = (uint8_t)(5 + nchild * csize); b[i + 1] = 0; i += 2;
    uint8_t *defs = b + i;
    defs[4] = (uint8_t)csize;
    uint8_t *ch = defs + 5;
    /* nothing in the first */
    /* HDMI on port B, C or D (vbt_port): type 60D2h */
    ch += csize; ch[2] = 0xD2; ch[3] = 0x60; ch[16] = (uint8_t)vbt_port; ch[19] = vbt_port == 1 ? 5 : vbt_port == 2 ? 4 : 3;
    /* eDP on port C, else B */
    ch += csize; ch[2] = 0xC6; ch[3] = 0x78; ch[16] = vbt_port == 2 ? 7 : 8; ch[19] = 4;
    i += 5 + nchild * csize;
    b[20] = (uint8_t)i; b[21] = (uint8_t)(i >> 8);
}


static uint32_t pat(uint32_t r) { return (r * 2654435761u) ^ 0x5A5AA5A5u; }
static void fresh(void)                              /* the module as just loaded */
{
    lit = adopted = 0; lport = lpipe = src_pipe = -1; sc_on = 0; mem_taken = 0; phy_ctl_made = 0; phy_ctl = 0; sb_bad = 0; gpu_now = 0;
    want_port = -1; want_w = want_h = want_hz = 0; want_dvi = want_noaudio = 0; max_scale = 800; loglen = 0; logbuf[0] = 0;
    nw = 0; rescans = 0; relayouts = 0; no_lock = sb_dead = 0;
    mon_port = -1; mem_keep = 0; dark = 0; home_known = home_had = 0; home.w = 0; big = 0; memset(gtt, 0, sizeof gtt);
}
/* A lit pipe: mode, source size, the framebuffer on its plane */
static void light_pipe(int p, const struct mode *m, uint32_t w, uint32_t h)
{
    W(TR(p, HTOTAL), (m->hdisp - 1u) | (m->htot - 1u) << 16); W(TR(p, VTOTAL), (m->vdisp - 1u) | (m->vtot - 1u) << 16);
    W(TR(p, HSYNC), (m->hss - 1u) | (m->hse - 1u) << 16);     W(TR(p, VSYNC), (m->vss - 1u) | (m->vse - 1u) << 16);
    W(TR(p, PIPESRC), (w - 1) << 16 | (h - 1));
    W(PI(p, PIPECONF), PIPE_ENABLE);
    W(PI(p, DSPCNTR), DSP_ENABLE | DSP_GAMMA | 6u << 26); W(PI(p, DSPSTRIDE), (w * 4 + 63) & ~63u); W(PI(p, DSPSURF), 0);
    W(DPLL(p), pll_base(p) | DPLL_VCO);
    struct pll c = { 0, 0, 0, 0 };
    pll_calc(m->clock, &c);
    int phy = p == 2, ch = p == 1;
    dpio[phy][CMN_DW13(ch)] = 5u << 21 | c.p1 << 13 | c.p2 << 8 | 1u << 4;
    dpio[phy][PLLDW(ch, 0)] = c.m2 >> 22; dpio[phy][PLLDW(ch, 1)] = 0x100;
    dpio[phy][PLLDW(ch, 2)] = c.m2 & 0x3FFFFF; dpio[phy][PLLDW(ch, 3)] = FRAC_DIV_EN | 2;
    screen.w = w; screen.h = h; screen.pitch = (w * 4 + 63) & ~63u; screen.phys = 0x80000000u;
}
static void make_chip(void)
{
    memset(regs, 0, sizeof regs); memset(punit, 0, sizeof punit);
    for (uint32_t i = 0; i < 0x10000; i++) dpio[0][i] = dpio[1][i] = pat(i);
    cck[0x08] = 1; cck[0x6B] = 9;                    /* 1600 MHz VCO x2 / 10 = 320 MHz */
    punit[0x60] = punit[0x61] = 0;                   /* PHYs on */
    punit[0x36] = DSP_MAXFIFO_PM5;
    W(FW_SELF, FW_CSPWRDWN);
    W(DSPARB, 0x80008000); W(DSPARB2, 0x1011); W(DSPFW1, 0x3F8F0F0F); W(DSPHOWM, 0x01000001); W(DDL(0), 0x01020304);
    fresh();
}
static int cmd(const char *s, char *out)
{
    static char buf[4096];
    strcpy(buf, s);
    int r = ctl_fn(VMD_CTL_SET, buf, sizeof buf);
    if (out) strcpy(out, buf);
    return r;
}
static int show(uint32_t sw, uint32_t sh, uint32_t dx, uint32_t dy, uint32_t dw, uint32_t dh)
{
    int e = scaler_got->show(0, 0, sw, sh, dx, dy, dw, dh);
    gpu_now = !e;
    return e;
}
static int unshow(void) { gpu_now = 0; return scaler_got->show(0, 0, screen.w, screen.h, 0, 0, screen.w, screen.h); }
static int at(uint32_t what, uint32_t reg, uint32_t mask, uint32_t val, int from)   /* first such write from there, or -1 */
{
    for (int i = from; i < nw; i++) if (wlog[i].what == what && wlog[i].reg == reg && (wlog[i].val & mask) == val) return i;
    return -1;
}
static int video_writes(void)
{
    int n = 0;
    for (int i = 0; i < nw; i++) {
        uint32_t a = wlog[i].reg;
        int aud = (a >= V + 0x62000 && a < V + 0x62400) || a == HDMI_PORT(1) || a == HDMI_PORT(2) || a == HDMI_PORT(3);
        int ddc = a >= GMBUS0 && a <= GMBUS5;
        if (wlog[i].what != 2 || (!aud && !ddc && a != GMBUSFREQ)) { n++; printf("  write %u %05x = %08x\n", wlog[i].what, a, wlog[i].val); }
    }
    return n;
}

/* ---- the numbers are Linux's */
static void test_refs(void)
{
#define EQ(a, l) CHECK((uint32_t)(a) == L_##l, #a " %x, Linux's %x", (uint32_t)(a), L_##l)
    EQ(DPLL(0), DPLL_0); EQ(DPLL(1), DPLL_1); EQ(DPLL(2), DPLL_2); EQ(DPLL_MD(0), DPLL_MD_0); EQ(DPLL_MD(1), DPLL_MD_1); EQ(DPLL_MD(2), DPLL_MD_2);
    EQ(TR(0, HTOTAL), HTOTAL_0); EQ(TR(1, HTOTAL), HTOTAL_1); EQ(TR(2, HTOTAL), HTOTAL_2); EQ(TR(2, HBLANK), HBLANK_2); EQ(TR(2, HSYNC), HSYNC_2);
    EQ(TR(2, VTOTAL), VTOTAL_2); EQ(TR(2, VBLANK), VBLANK_2); EQ(TR(2, VSYNC), VSYNC_2); EQ(TR(2, VSYNCSHIFT), VSYNCSHIFT_2);
    EQ(TR(0, PIPESRC), PIPESRC_0); EQ(TR(2, PIPESRC), PIPESRC_2); EQ(TR(0, BCLRPAT), BCLRPAT_0); EQ(TR(2, BCLRPAT), BCLRPAT_2);
    EQ(PI(0, PIPECONF), PIPECONF_0); EQ(PI(1, PIPECONF), PIPECONF_1); EQ(PI(2, PIPECONF), PIPECONF_2); EQ(PI(2, PIPEDSL), PIPEDSL_2);
    EQ(PI(0, DSPCNTR), DSPCNTR_0); EQ(PI(1, DSPCNTR), DSPCNTR_1); EQ(PI(2, DSPCNTR), DSPCNTR_2); EQ(PI(1, DSPLINOFF), DSPLINOFF_1);
    EQ(PI(2, DSPLINOFF), DSPLINOFF_2); EQ(PI(2, DSPSTRIDE), DSPSTRIDE_2); EQ(PI(1, DSPSURF), DSPSURF_1); EQ(PI(2, DSPSURF), DSPSURF_2); EQ(PI(2, DSPTILEOFF), DSPTILEOFF_2);
    EQ(PRIMPOS_B, PRIMPOS_1); EQ(PRIMSIZE_B, PRIMSIZE_1); EQ(PRIMALPHA_B, PRIMCNSTALPHA_1); EQ(CURCNTR(0), CURCNTR_0); EQ(CURCNTR(1), CURCNTR_1);
    EQ(CURCNTR(2), CURCNTR_2); EQ(CURCNTR(1) + 4, CURBASE_1); EQ(CHV_BLEND_B, CHV_BLEND_1); EQ(CHV_CANVAS_B, CHV_CANVAS_1);
    EQ(PFIT_CONTROL, PFIT_CONTROL); EQ(PFIT_RATIOS, PFIT_PGM_RATIOS); EQ(PFIT_ENABLE, PFIT_ENABLE); EQ(PFIT_PIPE(3), PFIT_PIPE_MASK);
    EQ(PFIT_AUTO, PFIT_SCALING_AUTO); EQ(PFIT_PILLAR, PFIT_SCALING_PILLAR); EQ(PFIT_LETTER, PFIT_SCALING_LETTER);
    EQ(HDMI_PORT(1), VLV_HDMIB); EQ(HDMI_PORT(2), VLV_HDMIC); EQ(HDMI_PORT(3), CHV_HDMID); EQ(DP_PORT(1), VLV_DP_B); EQ(DP_PORT(2), VLV_DP_C); EQ(DP_PORT(3), CHV_DP_D);
    EQ(SP(0, SPCNTR), SPCNTR_0_PLANE_SPRITE0); EQ(SP(1, SPCNTR), SPCNTR_1_PLANE_SPRITE0); EQ(SP(2, SPCNTR), SPCNTR_2_PLANE_SPRITE0);
    EQ(SP(2, SPLINOFF), SPLINOFF_2_PLANE_SPRITE0); EQ(SP(2, SPSTRIDE), SPSTRIDE_2_PLANE_SPRITE0); EQ(SP(2, SPPOS), SPPOS_2_PLANE_SPRITE0);
    EQ(SP(2, SPSIZE), SPSIZE_2_PLANE_SPRITE0); EQ(SP(2, SPSURF), SPSURF_2_PLANE_SPRITE0); EQ(SP(2, SPTILEOFF), SPTILEOFF_2_PLANE_SPRITE0);
    EQ(SP(2, SPCONSTALPHA), SPCONSTALPHA_2_PLANE_SPRITE0); EQ(SP(2, SPCLRC0), SPCLRC0_2_PLANE_SPRITE0); EQ(SP(2, SPCLRC1), SPCLRC1_2_PLANE_SPRITE0);
    EQ(64u << 18, SP_CONTRAST_64); EQ(128, SP_SH_COS_128); EQ(DSP_ENABLE, SP_ENABLE); EQ(DSP_GAMMA, SP_GAMMA_ENABLE); EQ(6u << 26, SP_FORMAT_BGRX8888); EQ(DSP_TILED, SP_TILED);
    EQ(DSP_ENABLE, DISPLAY_PLANE_ENABLE); EQ(DSP_GAMMA, DISPPLANE_GAMMA_ENABLE); EQ(DSP_FORMAT_MASK, DISPPLANE_PIXFORMAT_MASK); EQ(6u << 26, DISPPLANE_BGRX888); EQ(DSP_TILED, DISPPLANE_TILED);
    for (int p = 0; p < 3; p++) {
        static const uint32_t c[3] = { L_VLV_TVIDEO_DIP_CTL_0, L_VLV_TVIDEO_DIP_CTL_1, L_VLV_TVIDEO_DIP_CTL_2 }, d[3] = { L_VLV_TVIDEO_DIP_DATA_0, L_VLV_TVIDEO_DIP_DATA_1, L_VLV_TVIDEO_DIP_DATA_2 },
                              g[3] = { L_VLV_TVIDEO_DIP_GCP_0, L_VLV_TVIDEO_DIP_GCP_1, L_VLV_TVIDEO_DIP_GCP_2 }, a[3] = { L_VLV_AUD_CFG_0, L_VLV_AUD_CFG_1, L_VLV_AUD_CFG_2 };
        CHECK(DIP_CTL(p) == c[p] && DIP_DATA(p) == d[p] && DIP_GCP(p) == g[p] && AUD_CFG(p) == a[p], "DIP/audio of pipe %d", p);
    }
    EQ(AUD_CNTL_ST(2), VLV_AUD_CNTL_ST_2); EQ(AUD_CNTL_ST2, VLV_AUD_CNTL_ST2); EQ(AUD_ELD_DATA(1), VLV_HDMIW_HDMIEDID_1); EQ(AUD_ELD_DATA(2), VLV_HDMIW_HDMIEDID_2);
    EQ(ELD_VALID(1), IBX_ELD_VALID_1); EQ(ELD_VALID(3), IBX_ELD_VALID_3); EQ(ELD_ADDRESS_MASK, IBX_ELD_ADDRESS_MASK); EQ(AUD_N_VALUE_INDEX, AUD_CONFIG_N_VALUE_INDEX);
    EQ(AUD_N_PROG_ENABLE, AUD_CONFIG_N_PROG_ENABLE); EQ(AUD_PIXCLK_MASK, AUD_CONFIG_PIXEL_CLOCK_HDMI_MASK); EQ(aud_pixclk(148500), AUD_CONFIG_PIXEL_CLOCK_HDMI_148500);
    EQ(0xFFu << 20, AUD_CONFIG_UPPER_N_MASK); EQ(0xFFFu << 4, AUD_CONFIG_LOWER_N_MASK);
    EQ(DSPARB, DSPARB); EQ(DSPARB2, DSPARB2); EQ(DSPARB3, DSPARB3); EQ(DSPFW1, DSPFW1); EQ(DSPFW2, DSPFW2); EQ(DSPFW7, DSPFW7_CHV); EQ(DSPFW8, DSPFW8_CHV); EQ(DSPFW9, DSPFW9_CHV);
    EQ(DSPHOWM, DSPHOWM); EQ(DDL(0), VLV_DDL_0); EQ(DDL(2), VLV_DDL_2); EQ(FW_SELF, FW_BLC_SELF_VLV); EQ(FW_CSPWRDWN, FW_CSPWRDWNEN); EQ(CBR1, CBR1_VLV); EQ(CBR4, CBR4_VLV);
    EQ(MI_ARB, MI_ARB_VLV); EQ(MI_ARB_NO_TRICKLE, MI_ARB_DISPLAY_TRICKLE_FEED_DISABLE); EQ(PHY_CONTROL, DISPLAY_PHY_CONTROL); EQ(PHY_STATUS, DISPLAY_PHY_STATUS); EQ(DPIO_PHY_STATUS, DPIO_PHY_STATUS);
    EQ(GMBUSFREQ, GMBUSFREQ_VLV); EQ(GMBUS0, GMBUS0); EQ(GMBUS1, GMBUS1); EQ(GMBUS2, GMBUS2); EQ(GMBUS3, GMBUS3); EQ(GMBUS4, GMBUS4); EQ(GMBUS5, GMBUS5);
    EQ(IOSF_DOORBELL, VLV_IOSF_DOORBELL_REQ); EQ(IOSF_DATA, VLV_IOSF_DATA); EQ(IOSF_ADDR, VLV_IOSF_ADDR); EQ(PI(1, FRMCOUNT), PIPE_FRMCOUNT_G4X_1);
    EQ(PI(0, PIPESTAT), PIPESTAT_0); EQ(PI(2, PIPESTAT), PIPESTAT_2); EQ(PIPE_UNDERRUN, PIPE_FIFO_UNDERRUN_STATUS); EQ(PIPE_ENABLE, PIPECONF_ENABLE); EQ(PIPE_ACTIVE, I965_PIPECONF_ACTIVE);
    EQ(PUNIT_DSPFREQ, PUNIT_REG_DSPFREQ); EQ(PUNIT_PWRGT_CTRL, PUNIT_REG_PWRGT_CTRL); EQ(PUNIT_PWRGT_STATUS, PUNIT_REG_PWRGT_STATUS); EQ(PUNIT_DDR_SETUP2, PUNIT_REG_DDR_SETUP2);
    EQ(DDR_HIGH, FORCE_DDR_HIGH_FREQ); EQ(DDR_LOW, FORCE_DDR_LOW_FREQ); EQ(DDR_REQ_ACK, FORCE_DDR_FREQ_REQ_ACK); EQ(DSP_MAXFIFO_PM5, DSP_MAXFIFO_PM5_ENABLE);
    EQ(DP_SSS_MASK_A, DP_SSS_MASK_0); EQ(DP_SSC_MASK_A, DP_SSC_MASK_0); EQ(0, DP_SSS_PWR_ON_0); EQ(PWRGT_CMN(0), PUNIT_PWRGT_MASK_PUNIT_POWER_WELL_DPIO_CMN_BC); EQ(PWRGT_CMN(1), PUNIT_PWRGT_MASK_PUNIT_POWER_WELL_DPIO_CMN_D);
    EQ(0, PUNIT_PWRGT_PWR_ON_PUNIT_POWER_WELL_DPIO_CMN_BC); EQ(SB_PUNIT, IOSF_PORT_PUNIT); EQ(SB_CCK, IOSF_PORT_CCK); EQ(CCK_FUSE, CCK_FUSE_REG); EQ(CCK_CDCLK, CCK_DISPLAY_CLOCK_CONTROL);
    EQ(SB_DPIO_PHY(0), IOSF_PORT_DPIO_2); EQ(SB_DPIO_PHY(1), IOSF_PORT_DPIO);
    EQ(PHY_GOOD(0), PHY_POWERGOOD_0); EQ(PHY_GOOD(1), PHY_POWERGOOD_1); EQ(PHY_DEASSERT(1), PHY_COM_LANE_RESET_DEASSERT_1); EQ(PHY_OVRD_EN(0, 0), PHY_CH_POWER_DOWN_OVRD_EN_0_0);
    EQ(PHY_OVRD_EN(0, 1), PHY_CH_POWER_DOWN_OVRD_EN_0_1); EQ(PHY_OVRD_EN(1, 0), PHY_CH_POWER_DOWN_OVRD_EN_1_0); EQ(PHY_OVRD(0xF, 0, 0), PHY_CH_POWER_DOWN_OVRD_0xf_0_0);
    EQ(PHY_OVRD(0xF, 0, 1), PHY_CH_POWER_DOWN_OVRD_0xf_0_1); EQ(PHY_OVRD(0xF, 1, 0), PHY_CH_POWER_DOWN_OVRD_0xf_1_0);
    CHECK(PHY_INITIAL == (L_PHY_LDO_SEQ_DELAY_PHY_LDO_DELAY_600NS_0 | L_PHY_LDO_SEQ_DELAY_PHY_LDO_DELAY_600NS_1 | L_PHY_CH_POWER_MODE_PHY_CH_DEEP_PSR_0_0 |
          L_PHY_CH_POWER_MODE_PHY_CH_DEEP_PSR_0_1 | L_PHY_CH_POWER_MODE_PHY_CH_DEEP_PSR_1_0), "PHY_INITIAL");
    CHECK((1u << 22 | 1u << 23 | 3) == (L_DPIO_DYNPWRDOWNEN_CH0 | L_DPIO_CL1POWERDOWNEN | L_DPIO_SUS_CLK_CONFIG_GATE_CLKREQ) && 1u << 28 == L_DPIO_DYNPWRDOWNEN_CH1 &&
          1u << 6 == L_DPIO_CL2_LDOFUSE_PWRENB && CMN_DW28 == L_CHV_CMN_DW28 && CMN_DW30 == L_CHV_CMN_DW30 && CMN_DW6_CH1 == L__CHV_CMN_DW6_CH1, "PHY power on bits");
    EQ(PORT_ENABLE, SDVO_ENABLE); EQ(PORT_PIPE(1), SDVO_PIPE_SEL_CHV_1); EQ(PORT_PIPE(3), SDVO_PIPE_SEL_MASK_CHV); EQ(PORT_ENC_HDMI, SDVO_ENCODING_HDMI); EQ(PORT_HDMI_MODE, HDMI_MODE_SELECT_HDMI);
    EQ(PORT_AUDIO, SDVO_AUDIO_ENABLE); EQ(PORT_PVSYNC, SDVO_VSYNC_ACTIVE_HIGH); EQ(PORT_PHSYNC, SDVO_HSYNC_ACTIVE_HIGH); EQ(PORT_ENABLE, DP_PORT_EN); CHECK(DP_PIPE_OF(L_DP_PIPE_SEL_CHV_1) == 1, "DP pipe");
    EQ(DIP_ENABLE, VIDEO_DIP_ENABLE); EQ(DIP_PORT(1), VIDEO_DIP_PORT_1); EQ(DIP_PORT_MASK, VIDEO_DIP_PORT_MASK); EQ(DIP_EN_AVI, VIDEO_DIP_ENABLE_AVI); EQ(DIP_SELECT_MASK, VIDEO_DIP_SELECT_MASK);
    EQ(DIP_FREQ_MASK, VIDEO_DIP_FREQ_MASK); EQ(DIP_FREQ_VSYNC, VIDEO_DIP_FREQ_VSYNC);
    CHECK(DIP_EN_ALL == (L_VIDEO_DIP_ENABLE_GCP | L_VIDEO_DIP_ENABLE_AVI | L_VIDEO_DIP_ENABLE_VENDOR | L_VIDEO_DIP_ENABLE_GAMUT | L_VIDEO_DIP_ENABLE_SPD), "DIP_EN_ALL");
}
/* ---- the PLLs and the PHYs' writes are Linux's, one by one */
static void same(const char *what, int run, const struct lx_w *l, int n)
{
    CHECK(nw == n, "run %d %s: %d writes, Linux %d", run, what, nw, n);
    for (int i = 0; i < n && i < nw; i++)
        if (wlog[i].what != l[i].what || wlog[i].reg != l[i].reg || wlog[i].val != l[i].val) {
            CHECK(0, "run %d %s write %d: %u %05x = %08x, Linux %u %05x = %08x", run, what, i, wlog[i].what, wlog[i].reg, wlog[i].val, l[i].what, l[i].reg, l[i].val);
            return;
        }
}
static void test_linux(void)
{
    for (unsigned i = 0; i < sizeof lx_pll / sizeof lx_pll[0]; i++) {
        struct pll c = { 0, 0, 0, 0 };
        int e = pll_calc(lx_pll[i].clock, &c);
        CHECK(!e && c.p1 == lx_pll[i].p1 && c.p2 == lx_pll[i].p2 && c.m2 == lx_pll[i].m2 && c.vco == lx_pll[i].vco, "PLL for %u: %u %u %u %u", lx_pll[i].clock, c.p1, c.p2, c.m2, c.vco);
        double khz = 200000.0 * c.m2 / 4194304 / (c.p1 * c.p2) / 5, ppm = (khz - lx_pll[i].clock) / lx_pll[i].clock * 1e6;
        CHECK(ppm > -5 && ppm < 5, "%u off by %f ppm", lx_pll[i].clock, ppm);
    }
    struct pll c;
    CHECK(pll_calc(230000, &c), "230 MHz is in the PLL's hole");
    for (unsigned i = 0; i < sizeof lx_run / sizeof lx_run[0]; i++) {
        int port = lx_run[i].port, p = lx_run[i].pipe;
        make_chip();
        phy_ctl = PHY_INITIAL | PHY_DEASSERT(0) | (port == 3 ? PHY_DEASSERT(1) : 0); phy_ctl_made = 1;
        struct pll q = { 0, 0, 0, 0 };
        pll_calc(lx_run[i].clock, &q);
        nw = 0;
        int held = lanes_pre_pll(port, p);
        pll_on(p, &q);
        lanes_on(phy_of(p), port_ch(port), lx_run[i].clock);
        if (held) phy_ch_override(0, 1, 0);
        same("on", (int)i, lx_run[i].on, lx_run[i].non);
        CHECK(pll_read(p) + 1 >= lx_run[i].clock && pll_read(p) <= lx_run[i].clock + 1, "read back: %u", pll_read(p));
        nw = 0;
        lanes_reset(phy_of(p), port_ch(port), 1);
        pll_off(p);
        if (p != 1) dpio_mod(phy_of(p), CMN_DW5_CH0, 0xFu << 20, 0); else dpio_mod(0, CMN_DW1_CH1, 0xFu << 17, 0);
        phy_lanes(port, 0);
        same("off", (int)i, lx_run[i].off, lx_run[i].noff);
    }
}

static const struct mode panel = { 72000, 1366, 1414, 1446, 1526, 768, 771, 777, 787, 0, 0, 0, 0 };
static uint8_t snap[sizeof regs]; static uint32_t snap_p[0x200];
static void snapshot(void) { memcpy(snap, regs, sizeof regs); memcpy(snap_p, punit, sizeof punit); }
static void unchanged(const char *what, int port_too)
{
    for (uint32_t r = V; r < sizeof regs; r += 4) {
        if (r == IOSF_ADDR || r == IOSF_DATA || (r >= GMBUS0 && r <= GMBUS5) || r == GMBUSFREQ || r == PHY_CONTROL || (r >= V + 0x72000 && r < V + 0x72600)) continue;
        if (!port_too && (r == HDMI_PORT(1) || r == CHV_BLEND_B)) continue;
        CHECK(R(r) == *(uint32_t *)(snap + r), "%s: %06x is %08x, was %08x", what, r, R(r), *(uint32_t *)(snap + r));
    }
    CHECK(!memcmp(snap_p, punit, sizeof punit), "%s: the power unit's registers", what);
}

/* ---- the resolution (vmd_kapi.video_modes) */
static const char *listing(void)
{
    static char b[2048]; struct vmd_mode v[32]; int n = moder_got->list(v, 32), k = 0;
    b[0] = 0;
    for (int i = 0; i < n; i++) k += sprintf(b + k, "%ux%u@%u%s%s ", v[i].w, v[i].h, v[i].hz, v[i].flags & 1 ? "*" : "", v[i].flags & 2 ? "+" : "");
    return b;
}
static void test_res(void)
{
    static const struct mode xga = { 65000, 1024, 1048, 1184, 1344, 768, 771, 777, 806, 0, 0, 0, 0 };
    vbt_port = 1; monitor_pin = 5; make_edid(); make_vbt();
    fake_edid[35] = 0xA1; fake_edid[36] = 0x0C; memset(fake_edid + 38, 1, 16); fake_edid[38] = 0x81; fake_edid[39] = 0x80;
    fix_sum(fake_edid);

    /* a laptop: the panel on pipe A, HDMI its mirror through the one fitter */
    make_chip(); light_pipe(0, &panel, 1366, 768); W(DP_PORT(2), PORT_ENABLE);
    CHECK(cmd("on auto", 0) == 0 && lit && lpipe == 1 && src_pipe == 0, "laptop lit");
    printf("laptop: %s\n", listing());
    CHECK(!strncmp(listing(), "1920x1080@60+ ", 14) && strstr(listing(), "1024x768@70") && strstr(listing(), "720x400@70") && strstr(listing(), "1280x1024@60") && !strchr(listing(), '*'), "its modes");
    CHECK(moder_got->set(1920, 1080, 60) == 0 && screen.w == 1920 && screen.phys == (uintptr_t)big && screen.pitch == 7680, "1080p: %ux%u", screen.w, screen.h);
    {   uint32_t at = BIG_GTT >> 12, pages = big_len >> 12; int ok = 1;
        for (uint32_t i = 0; i < pages; i++) if (gtt[at + i] != ((uint64_t)((uint32_t)(uintptr_t)big + i * 4096) | 0x1B)) ok = 0;
        CHECK(ok && !gtt[at - 1] && !gtt[at + pages], "the GTT"); }
    for (int p = 0; p < 2; p++) CHECK(R(PI(p, DSPSURF)) == BIG_GTT && R(PI(p, DSPSTRIDE)) == 7680 && R(TR(p, PIPESRC)) == (1919u << 16 | 1079u) &&
                                      (R(PI(p, PIPECONF)) & PIPE_ENABLE) && (R(PI(p, DSPCNTR)) & DSP_ENABLE), "pipe %d shows it", p);
    CHECK((R(PFIT_CONTROL) & (PFIT_ENABLE | PFIT_PIPE(3))) == PFIT_ENABLE, "the fitter is the panel's now: %08x", R(PFIT_CONTROL));
    CHECK(R(PRIMSIZE_B) == (1079u << 16 | 1919u), "plane B's size");
    CHECK(!strncmp(listing(), "1920x1080@60*+ ", 15), "it is the one now: %s", listing());
    CHECK(moder_got->set(0, 0, 0) == 0 && screen.w == 1366 && cur.clock == 148500 && (R(PFIT_CONTROL) & PFIT_ENABLE) && (int)PFIT_PIPE_OF(R(PFIT_CONTROL)) == 1 &&
          R(TR(0, PIPESRC)) == (1365u << 16 | 767u) && !strchr(listing(), '*'), "as the firmware had it, the fitter HDMI's: %08x", R(PFIT_CONTROL));
    CHECK(moder_got->set(1024, 768, 70) == 0 && screen.w == 1024 && screen.phys == 0x80000000u && screen.pitch == 5504 && cur.clock == 75000 &&
          R(PI(1, DSPSURF)) == 0 && R(PI(1, DSPSTRIDE)) == 5504, "1024x768@70 in the firmware's framebuffer");
    no_lock = 1;
    CHECK(moder_got->set(1280, 720, 60) != 0 && screen.w == 1024 && !busy && R(TR(0, PIPESRC)) == (1023u << 16 | 767u) && (R(PI(0, DSPCNTR)) & DSP_ENABLE), "a dead PLL: the panel as it was");
    no_lock = 0;
    CHECK(moder_got->set(1280, 720, 60) == 0 && screen.w == 1280 && cur.vic == 4, "then 720p");
    cmd("off", 0);
    CHECK(!lit && R(TR(0, PIPESRC)) == (1279u << 16 | 719u) && !(R(FW_SELF) & FW_CSPWRDWN), "off: the panel keeps the size, the memory awake");
    CHECK(show(640, 400, 160, 0, 960, 720) == 0 && sc_on, "the panel scales it");
    CHECK(unshow() == 0 && !sc_on && (R(DSPARB) & 0xFFFF) == 0xFFFF, "and back, the FIFO the plane's again: %08x", R(DSPARB));
    CHECK(cmd("RES 1280X1024", 0) == 0 && lit && cur.clock == 108000, "the command");
    char buf[4096]; cmd("res", buf); printf("%s\n", buf);

    /* a mini PC: the firmware lit the monitor at 1024x768 */
    for (int hd = 0; hd < 2; hd++) {
        make_chip(); light_pipe(1, &xga, 1024, 768);
        W(HDMI_PORT(1), PORT_ENABLE | PORT_PIPE(1) | PORT_ENC_HDMI | (hd ? PORT_HDMI_MODE : 0));
        cmd("on auto", 0);
        CHECK(lit && adopted && src_pipe == 1 && mon_port == 1, "mini PC: lit %d adopted %d", lit, adopted);
        printf("mini PC: %s\n", listing());
        CHECK(strstr(listing(), "1024x768@60*") && strstr(listing(), "1920x1080@60+"), "its modes, and now");
        CHECK(moder_got->set(1920, 1080, 60) == 0 && lit && !adopted && lpipe == 1 && src_pipe == 1 && screen.w == 1920, "1080p on the same pipe");
        CHECK(R(TR(1, HTOTAL)) == (1919u | 2199u << 16) && R(TR(1, VTOTAL)) == (1079u | 1124u << 16) && R(TR(1, PIPESRC)) == (1919u << 16 | 1079u) && !R(PFIT_CONTROL), "timings");
        CHECK(R(PI(1, DSPSURF)) == BIG_GTT && R(PI(1, DSPSTRIDE)) == 7680 && R(PI(1, DSPCNTR)) == (DSP_ENABLE | DSP_GAMMA | 6u << 26), "plane %08x", R(PI(1, DSPCNTR)));
        CHECK((R(HDMI_PORT(1)) & (PORT_ENABLE | PORT_HDMI_MODE | PORT_AUDIO)) == (PORT_ENABLE | PORT_HDMI_MODE | PORT_AUDIO) && pll_read(1) == 148500, "port %08x, %u kHz", R(HDMI_PORT(1)), pll_read(1));
        CHECK(show(960, 600, 240, 0, 1440, 1080) == 0 && sc_on, "the card scales at 1080p");
        CHECK(moder_got->set(720, 400, 70) == 0 && !sc_on && screen.w == 720 && screen.pitch == 4096 && pll_read(1) == 28320, "the VGA's 70 Hz, changed while scaled");
        static int once; no_lock = 1;
        CHECK(moder_got->set(1280, 720, 60) != 0 && screen.w == 720 && !busy, "a dead PLL: refused");
        no_lock = 0; once++;
        CHECK(moder_got->set(1280, 720, 60) == 0 && screen.w == 1280 && cur.clock == 74250 && (R(PI(1, PIPECONF)) & PIPE_ENABLE) && (R(PI(1, DSPCNTR)) & DSP_ENABLE), "and it comes up when it can");
        monitor_pin = 9;
        CHECK(moder_got->set(1920, 1080, 60) != 0 && screen.w == 1280 && (R(PI(1, PIPECONF)) & PIPE_ENABLE), "the monitor doesn't answer: as it was");
        monitor_pin = 5;
        CHECK(moder_got->set(0, 0, 0) == 0 && screen.w == 1024 && cur.clock == 65000, "back to the firmware's");
        CHECK(moder_got->set(1920, 1080, 60) == 0, "there again");
        cmd("off", 0);
        CHECK(!lit && (R(PI(1, PIPECONF)) & PIPE_ENABLE) && (R(HDMI_PORT(1)) & (PORT_ENABLE | PORT_AUDIO)) == PORT_ENABLE, "off: only the sound");
        cmd("on", 0);
        CHECK(lit && adopted && cur.clock == 148500, "on: the sound back: lit %d adopted %d %u src %d", lit, adopted, cur.clock, src_pipe);
    }
    screen.phys = 0xC0000000u;
    CHECK(!*listing() && moder_got->set(1280, 720, 60) != 0, "another card's screen");
}

int main(void)
{
    char buf[8192];
    setvbuf(stdout, 0, _IONBF, 0);
    K = &kapi;
    test_refs();
    test_linux();

    /* ---- another chip */
    make_edid(); make_vbt(); make_chip();
    chip = 0x0A16;
    CHECK(vmd_module.init(&kapi) == VMD_ERR_NODEV && nw == 0, "Haswell refused");
    chip = 0x22B1;

    /* ---- a laptop: the panel (eDP, port C) on pipe A, HDMI dark on port B */
    light_pipe(0, &panel, 1366, 768); W(DP_PORT(2), PORT_ENABLE);
    snapshot();
    int e = vmd_module.init(&kapi);
    CHECK(e == 0 && lit && !adopted && lport == 1 && lpipe == 1 && src_pipe == 0, "laptop: %d lit %d port %d pipe %d", e, lit, lport, lpipe);
    CHECK(cdclk == 320000 && max_rate() == 304000, "cdclk %u", cdclk);
    CHECK(R(HDMI_PORT(1)) == (PORT_ENABLE | PORT_PIPE(1) | PORT_ENC_HDMI | PORT_HDMI_MODE | PORT_AUDIO | PORT_PVSYNC | PORT_PHSYNC), "port B %08x", R(HDMI_PORT(1)));
    CHECK(R(TR(1, HTOTAL)) == (1919u | 2199u << 16) && R(TR(1, VTOTAL)) == (1079u | 1124u << 16) && R(TR(1, HSYNC)) == (2007u | 2051u << 16) && R(TR(1, VSYNC)) == (1083u | 1088u << 16), "1080p60");
    CHECK(R(TR(1, PIPESRC)) == (1365u << 16 | 767u) && R(PFIT_CONTROL) == (PFIT_ENABLE | PFIT_PIPE(1) | PFIT_LETTER), "fitter %08x", R(PFIT_CONTROL));
    CHECK(R(PI(1, DSPCNTR)) == (DSP_ENABLE | 6u << 26) && R(PI(1, DSPSTRIDE)) == R(PI(0, DSPSTRIDE)) && R(PRIMSIZE_B) == (767u << 16 | 1365u), "plane B");
    CHECK(R(AUD_CNTL_ST2) == ELD_VALID(1) && R(AUD_CFG(1)) == 9u << 16 && rescans == 1 && !quirks, "audio %08x %08x rescans %d", R(AUD_CNTL_ST2), R(AUD_CFG(1)), rescans);
    { int n = 0; uint32_t first = 0;
      for (int i = 0; i < nw; i++) if (wlog[i].what == 2 && wlog[i].reg == AUD_ELD_DATA(1)) { if (!n++) first = wlog[i].val; }
      CHECK(n == sink.eld_len / 4 && first == (uint32_t)(sink.eld[0] | sink.eld[1] << 8 | sink.eld[2] << 16 | sink.eld[3] << 24), "ELD dwords %d", n); }
    { uint8_t ab[32]; int n = 0;
      for (int i = 0; i < nw; i++) if (wlog[i].what == 2 && wlog[i].reg == DIP_DATA(1) && n < 8) memcpy(ab + 4 * n++, &wlog[i].val, 4);
      uint8_t s = 0; for (int i = 0; i < 32; i++) s += ab[i];
      CHECK(n == 8 && s == 0 && ab[0] == 0x82 && ab[1] == 2 && ab[2] == 13 && ab[5] == 0x10 && ab[6] == 0x28 && ab[7] == 8 && ab[8] == 16, "AVI"); }
    CHECK(R(DIP_CTL(1)) == (DIP_ENABLE | DIP_PORT(1) | DIP_EN_AVI | DIP_FREQ_VSYNC), "DIP %08x", R(DIP_CTL(1)));
    {   /* valleyview_crtc_enable's order */
        int t = at(2, TR(1, HTOTAL), 0, 0, 0), pl = at(2, DPLL(1), DPLL_VCO, DPLL_VCO, 0), po = at(2, HDMI_PORT(1), PORT_ENABLE, PORT_ENABLE, 0),
            pf = at(2, PFIT_CONTROL, PFIT_ENABLE, PFIT_ENABLE, 0), pi = at(2, PI(1, PIPECONF), PIPE_ENABLE, PIPE_ENABLE, 0), pn = at(2, PI(1, DSPCNTR), DSP_ENABLE, DSP_ENABLE, 0);
        CHECK(t >= 0 && t < pl && pl < po && po < pf && pf < pi && pi < pn, "order %d %d %d %d %d %d", t, pl, po, pf, pi, pn);
    }
    CHECK(!(R(FW_SELF) & FW_CSPWRDWN) && !(punit[0x36] & DSP_MAXFIFO_PM5) && (punit[0x139] & DDR_HIGH), "memory sleeps off");
    CHECK((R(DSPARB) & 0xFFFF) == (*(uint32_t *)(snap + DSPARB) & 0xFFFF) && R(DSPARB) >> 16 == 0xFFFF && (R(DSPARB2) >> 8 & 0x11) == 0x11, "FIFO B %08x %08x", R(DSPARB), R(DSPARB2));
    { uint32_t w = (R(DSPFW1) >> 8 & 0xFF) | (R(DSPHOWM) >> 12 & 1) << 8, want = 511 - (30u * 148500 / (2200 * 10000) + 1) * 1366 * 4 / 64 - 1;
      CHECK(w == want, "watermark B %u, %u", w, want); }
    /* scaling: refused with two screens */
    CHECK(scaler_got && scaler_got->show(0, 0, 640, 400, 171, 0, 1024, 768) != 0 && !sc_on, "one fitter, two screens");
    ctl_fn(VMD_CTL_STATUS, buf, sizeof buf); printf("--- status:\n%s\n", buf);
    cmd("regs", buf); printf("--- regs:\n%s\n", buf);
    CHECK(strlen(buf) < 1900, "regs text %u", (unsigned)strlen(buf));
    relayouts = 0;
    cmd("OFF", 0);
    CHECK(!lit && !(R(HDMI_PORT(1)) & PORT_ENABLE) && !(R(PI(1, PIPECONF)) & PIPE_ENABLE) && !(R(DPLL(1)) & DPLL_VCO) && !R(PFIT_CONTROL) && !R(AUD_CNTL_ST2) && !(R(DIP_CTL(1)) & DIP_ENABLE), "off");
    CHECK(R(FW_SELF) == FW_CSPWRDWN && (punit[0x36] & DSP_MAXFIFO_PM5) && !(punit[0x139] & 3) && R(DSPARB) == 0x80008000 && R(DSPFW1) == 0x3F8F0F0F, "memory as it was");
    CHECK(relayouts == 1, "vmdos asked to lay out again");
    CHECK(R(PI(0, PIPECONF)) == PIPE_ENABLE && R(PI(0, DSPCNTR)) == (DSP_ENABLE | DSP_GAMMA | 6u << 26), "the panel untouched");
    /* now the panel alone can scale: the 4:3 box of 1366x768 */
    snapshot();
    CHECK(show(640, 400, 171, 0, 1024, 768) == 0 && sc_on, "scaling on the panel");
    CHECK(R(TR(0, PIPESRC)) == (853u << 16 | 399u) && R(PFIT_CONTROL) == (PFIT_ENABLE | PFIT_AUTO), "854x400 to the screen: %08x %08x", R(TR(0, PIPESRC)), R(PFIT_CONTROL));
    CHECK(!(R(PI(0, DSPCNTR)) & DSP_ENABLE) && R(SP(0, SPCNTR)) == (DSP_ENABLE | DSP_GAMMA | 6u << 26) && R(SP(0, SPPOS)) == 107 && R(SP(0, SPSIZE)) == (399u << 16 | 639u) &&
          R(SP(0, SPSTRIDE)) == screen.pitch, "sprite %08x pos %08x size %08x", R(SP(0, SPCNTR)), R(SP(0, SPPOS)), R(SP(0, SPSIZE)));
    CHECK((R(DSPARB) & 0xFFFF) == 0xFF00 && (R(DSPARB2) & 0x11) == 0x10, "the FIFO all the sprite's %08x %08x", R(DSPARB), R(DSPARB2));
    CHECK(unshow() == 0 && !sc_on, "back");
    unchanged("scaling and back", 1);
    /* HDMI on while scaled: scaling off first, the mirror shows the whole screen */
    show(640, 400, 171, 0, 1024, 768);
    CHECK(cmd("on auto", 0) == 0 && lit && !sc_on && !gpu_now && R(TR(1, PIPESRC)) == (1365u << 16 | 767u) && R(TR(0, PIPESRC)) == (1365u << 16 | 767u), "HDMI on while scaled");
    /* other modes */
    CHECK(cmd("on mode=1280x720", 0) == 0 && cur.hdisp == 1280 && cur.clock == 74250 && (R(AUD_CFG(1)) & AUD_PIXCLK_MASK) == 7u << 16, "720p");
    CHECK(cmd("on auto dvi", 0) == 0 && !(R(HDMI_PORT(1)) & (PORT_HDMI_MODE | PORT_AUDIO)) && !(R(DIP_CTL(1)) & DIP_ENABLE) && !R(AUD_CNTL_ST2), "DVI");
    monitor_pin = 9;
    CHECK(cmd("on auto", 0) != 0 && !lit && !(R(PI(1, PIPECONF)) & PIPE_ENABLE) && R(FW_SELF) == FW_CSPWRDWN, "no monitor");
    monitor_pin = 5;
    no_lock = 1;
    CHECK(cmd("on auto", 0) != 0 && !lit && !(R(HDMI_PORT(1)) & PORT_ENABLE) && !(R(DPLL(1)) & DPLL_VCO) && !mem_taken, "a PLL that won't lock: undone");
    no_lock = 0;
    /* the panel in the monitor's size: no fitter */
    make_chip(); light_pipe(0, &known[0], 1920, 1080);
    CHECK(cmd("on auto", 0) == 0 && lit && !R(PFIT_CONTROL), "no fitter at the same size");

    /* ---- HDMI on port D: pipe C, the other PHY, asleep */
    vbt_port = 3; make_vbt(); monitor_pin = 3;
    make_chip(); light_pipe(0, &panel, 1366, 768); punit[0x60] = punit[0x61] = 3u << 24;
    for (int i = 0; i < 5; i++) memset(&vports[i], 0, sizeof vports[i]);
    read_vbt();
    CHECK(cmd("on auto", 0) == 0 && lport == 3 && lpipe == 2 && !(punit[0x61] & 3u << 24), "port D: %d pipe %d", lport, lpipe);
    CHECK(R(HDMI_PORT(3)) & PORT_ENABLE && PORT_PIPE_OF(R(HDMI_PORT(3))) == 2 && R(TR(2, HTOTAL)) == (1919u | 2199u << 16) && R(AUD_CNTL_ST2) == ELD_VALID(3) && PFIT_PIPE_OF(R(PFIT_CONTROL)) == 2, "port D's registers");
    CHECK(R(DSPARB3) == 0xFFFF && (R(DSPARB2) >> 16 & 0x11) == 0x11, "FIFO C %08x", R(DSPARB3));
    cmd("off", 0);
    CHECK(!(R(PI(2, PIPECONF)) & PIPE_ENABLE) && !(R(DPLL(2)) & DPLL_VCO), "port D off");
    /* ---- port C: channel 1 of PHY 0 */
    vbt_port = 2; make_vbt(); monitor_pin = 4; make_chip(); light_pipe(0, &panel, 1366, 768);
    for (int i = 0; i < 5; i++) memset(&vports[i], 0, sizeof vports[i]);
    read_vbt();
    CHECK(cmd("on auto", 0) == 0 && lport == 2 && lpipe == 1 && R(AUD_CNTL_ST2) == ELD_VALID(2), "port C: %d pipe %d", lport, lpipe);
    vbt_port = 1; make_vbt(); monitor_pin = 5;
    for (int i = 0; i < 5; i++) memset(&vports[i], 0, sizeof vports[i]);
    read_vbt();

    /* ---- a mini PC: the firmware lit HDMI itself, in HDMI mode */
    make_chip(); light_pipe(0, &known[0], 1920, 1080);
    W(HDMI_PORT(1), PORT_ENABLE | PORT_PIPE(0) | PORT_ENC_HDMI | PORT_HDMI_MODE | PORT_PVSYNC | PORT_PHSYNC); W(DPLL(1), pll_base(1)); W(DPLL(2), pll_base(2));
    CHECK(cmd("on auto", 0) == 0 && lit && adopted && lport == 1 && lpipe == 0, "adopted");
    CHECK(cur.clock == 148500 && cur.vic == 16, "its clock, from the PLL: %u vic %u", cur.clock, cur.vic);
    CHECK((R(HDMI_PORT(1)) & (PORT_ENABLE | PORT_AUDIO)) == (PORT_ENABLE | PORT_AUDIO) && R(AUD_CNTL_ST2) == ELD_VALID(1) && R(AUD_CFG(0)) == 9u << 16, "sound on pipe A");
    { int n = video_writes(); CHECK(n == 0, "the picture untouched (%d writes)", n); }
    for (int i = 0; i < nw; i++) if (wlog[i].reg == HDMI_PORT(1)) CHECK(wlog[i].val & PORT_ENABLE, "the port never off");
    /* and scaling, the sound going on: every size vmdos would ask */
    snapshot();
    static const struct { uint32_t sw, sh, dx, dw; } box[] = { { 640, 400, 240, 1440 }, { 960, 600, 240, 1440 }, { 1280, 800, 240, 1440 }, { 640, 480, 240, 1440 }, { 720, 400, 240, 1440 },
                                                               { 800, 600, 240, 1440 }, { 1024, 768, 240, 1440 }, { 640, 350, 240, 1440 }, { 640, 400, 0, 1920 } };
    for (unsigned i = 0; i < sizeof box / sizeof box[0]; i++) {
        CHECK(show(box[i].sw, box[i].sh, box[i].dx, 0, box[i].dw, 1080) == 0 && sc_on, "scale %ux%u", box[i].sw, box[i].sh);
        double vw = (R(TR(0, PIPESRC)) >> 16) + 1, vh = (R(TR(0, PIPESRC)) & 0xFFFF) + 1, px = R(SP(0, SPPOS)) & 0xFFFF, py = R(SP(0, SPPOS)) >> 16;
        double x = px * 1920 / vw, w = box[i].sw * 1920 / vw, y = py * 1080 / vh, h = box[i].sh * 1080 / vh;
        printf("  %ux%u in %.0fx%.0f at %.0f,%.0f: on the screen %.1f,%.1f %.1fx%.1f (asked %u,0 %ux1080)\n", box[i].sw, box[i].sh, vw, vh, px, py, x, y, w, h, box[i].dx, box[i].dw);
        CHECK(px + box[i].sw <= vw && py + box[i].sh <= vh, "inside the pipe");
        CHECK(x > box[i].dx - 3.0 && x < box[i].dx + 3.0 && w > box[i].dw - 3.0 && w < box[i].dw + 3.0 && y < 1 && h > 1079, "in the box");
        CHECK((R(HDMI_PORT(1)) & (PORT_ENABLE | PORT_AUDIO)) == (PORT_ENABLE | PORT_AUDIO) && R(AUD_CNTL_ST2) == ELD_VALID(1), "sound still on");
    }
    CHECK(unshow() == 0, "back"); unchanged("the mini PC, scaled and back", 1);
    CHECK(show(640, 480, 240, 0, 1440, 1080) == 0 && scaler_got->show(0, 0, 1920, 1080, 0, 0, 1024, 768) != 0 && !sc_on, "shrinking refused, and back"); gpu_now = 0;
    unchanged("after a refusal", 1);
    screen.phys = 0xC0000000u; CHECK(show(640, 400, 240, 0, 1440, 1080) != 0 && !sc_on, "another card's screen"); screen.phys = 0x80000000u;
    max_scale = 200; CHECK(show(640, 400, 240, 0, 1440, 1080) != 0 && show(960, 600, 240, 0, 1440, 1080) == 0, "maxscale=200"); unshow(); max_scale = 800;
    CHECK(cmd("on mode=1280x720", 0) == 0 && adopted && cur.hdisp == 1920, "the screen's own mode stays");
    cmd("on auto", 0); cmd("off", 0);
    CHECK(!lit && !(R(HDMI_PORT(1)) & PORT_AUDIO) && (R(HDMI_PORT(1)) & PORT_ENABLE) && (R(PI(0, PIPECONF)) & PIPE_ENABLE) && !R(AUD_CNTL_ST2), "sound off, the picture stays");

    /* the same in DVI mode: into HDMI mode, port and pipe restarted */
    make_chip(); light_pipe(0, &known[0], 1920, 1080);
    W(HDMI_PORT(1), PORT_ENABLE | PORT_PIPE(0) | PORT_ENC_HDMI | PORT_PVSYNC | PORT_PHSYNC);
    CHECK(cmd("on auto", 0) == 0 && adopted && (R(HDMI_PORT(1)) & (PORT_ENABLE | PORT_HDMI_MODE | PORT_AUDIO)) == (PORT_ENABLE | PORT_HDMI_MODE | PORT_AUDIO), "DVI to HDMI %08x", R(HDMI_PORT(1)));
    CHECK((R(PI(0, PIPECONF)) & PIPE_ENABLE) && R(PI(0, DSPCNTR)) == (DSP_ENABLE | DSP_GAMMA | 6u << 26) && (R(DIP_CTL(0)) & DIP_EN_AVI), "lit again");
    {   int off = at(2, HDMI_PORT(1), PORT_ENABLE, 0, 0), ps = at(2, PI(0, PIPECONF), PIPE_ENABLE, 0, 0), av = at(2, DIP_CTL(0), DIP_EN_AVI, DIP_EN_AVI, 0),
            on = at(2, HDMI_PORT(1), PORT_ENABLE | PORT_HDMI_MODE, PORT_ENABLE | PORT_HDMI_MODE, 0), pg = at(2, PI(0, PIPECONF), PIPE_ENABLE, PIPE_ENABLE, 0);
        CHECK(off >= 0 && off < ps && ps < av && av < on && on < pg && at(2, DPLL(0), 0, 0, 0) < 0, "port off, pipe off, AVI, port, pipe; the PLL left: %d %d %d %d %d", off, ps, av, on, pg); }

    /* a smaller framebuffer the firmware's fitter stretches, its shape kept: the box goes in its window */
    make_chip(); light_pipe(0, &known[0], 1024, 768);
    W(HDMI_PORT(1), PORT_ENABLE | PORT_PIPE(0) | PORT_ENC_HDMI | PORT_HDMI_MODE); W(PFIT_CONTROL, PFIT_ENABLE | PFIT_PILLAR);
    cmd("on auto", 0); snapshot();
    CHECK(show(640, 400, 0, 0, 1024, 768) == 0 && R(PFIT_CONTROL) == (PFIT_ENABLE | PFIT_AUTO) && R(TR(0, PIPESRC)) == (853u << 16 | 399u) && R(SP(0, SPPOS)) == 107, "in the firmware's window");
    unshow(); unchanged("the firmware's fitter back", 1);

    /* two screens lit by the firmware; a DisplayPort one; a dead sideband */
    make_chip(); light_pipe(1, &panel, 1366, 768); light_pipe(0, &known[0], 1920, 1080);
    CHECK(find_source() == 0 && show(640, 400, 240, 0, 1440, 1080) != 0, "two lit screens: not scaled");
    make_chip(); light_pipe(0, &known[0], 1920, 1080); W(DP_PORT(1), PORT_ENABLE);
    CHECK(cmd("on auto", 0) != 0 && !lit && (R(PI(0, PIPECONF)) & PIPE_ENABLE), "the port is a DisplayPort");
    CHECK(show(640, 400, 240, 0, 1440, 1080) == 0, "which can still scale"); unshow();
    make_chip(); light_pipe(0, &panel, 1366, 768); sb_dead = 1; cdclk = 320000; nw = 0; sb_rw(SB_CCK, SB_CRRD, 8, 0);
    CHECK(sb_bad, "a dead sideband seen");
    make_chip(); light_pipe(0, &panel, 1366, 768); snapshot(); sb_dead = 1;
    CHECK(cmd("on auto", 0) != 0 && !lit, "nothing lit without it");
    CHECK((R(PI(0, PIPECONF)) & PIPE_ENABLE) && (R(PI(0, DSPCNTR)) & DSP_ENABLE), "the panel stays");

    test_res();
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
