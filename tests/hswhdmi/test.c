/* Host test for modules/hswhdmi: the module's own source, on a fake
   register file (rd/wr through test_rd/test_wr), with a fake OpRegion/VBT
   and a fake monitor on port B's DDC. Build:
     make -C tests/hswhdmi (gcc -m32: needs the 32-bit libc, gcc-multilib) */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>

/* vmdlib's names are libc's; the module only needs its declarations */
#include "vmdlib.h"

static uint8_t regs[2 << 20];
static uint8_t opregion[8192];
static uint8_t fake_edid[256];
static int gm_pos, gm_pin, monitor_pin = 5;
static uint32_t gpu_id = 0x0A168086, pcode[8]; static int npcode;

static void k_log(const char *f, ...) { va_list ap; va_start(ap, f); vprintf(f, ap); va_end(ap); }
static void k_logv(const char *f, __builtin_va_list ap) { vprintf(f, ap); }
static void k_udelay(uint32_t us) { (void)us; }
static uint32_t k_pci_read(const struct vmd_pci *d, int off) { (void)d; return off == 0 ? gpu_id : off == 0xFC ? 0xDAF4B018 : off == 0x10 ? 0xF7800004 : off == 0x18 ? 0xE000000C : off == 0x50 ? (gpu_id >> 24 == 0x16 ? 0x02D1 : 0x0211) : 0; }
static void k_pci_write(const struct vmd_pci *d, int off, uint32_t v) { (void)d; (void)off; (void)v; }
static volatile void *k_map_bar(const struct vmd_pci *d, int bar, uint32_t len) { (void)d; (void)bar; (void)len; return regs; }
static uint32_t gtt[1 << 19];                       /* 2 MB: 2 GB of addresses */
static uint64_t gtt8[1 << 20];                      /* Broadwell's: 8 MB at 8 MB */
static volatile void *k_map_phys(uint64_t p, uint32_t len)
{
    if (gpu_id >> 24 == 0x16 && p >= 0xF8000000u && p + len <= 0xF8800000u) return (uint8_t *)gtt8 + (p - 0xF8000000u);
    if (p >= 0xF7A00000u && p + len <= 0xF7C00000u) return (uint8_t *)gtt + (p - 0xF7A00000u);
    return opregion;
}
static void *k_alloc(uint32_t n) { void *p = 0; return posix_memalign(&p, 4096, n) ? 0 : memset(p, 0, n); }
static void k_free(void *p, uint32_t n) { (void)n; free(p); }
static struct vmd_screen screen = { 0xE0800000u, 1366, 768, 5504, 32, 16, 8, 0 };
static int screen_moves, screen_bad;
static int k_screen(struct vmd_screen *now, const struct vmd_screen *to)
{
    if (now) *now = screen;
    if (to) { if (screen_bad) return -1; screen = *to; screen_moves++; }
    return 0;
}
static const struct vmd_modes *moder_got;
static int k_modes(const struct vmd_modes *m) { moder_got = m; return 0; }
static int (*ctl_fn)(int, void *, unsigned);
static int k_set_control(int (*fn)(int, void *, unsigned)) { ctl_fn = fn; return 0; }
static const struct vmd_hda_quirk *quirk_got; static int rescans;
static int k_quirk(const struct vmd_hda_quirk *q) { quirk_got = q; return 0; }
static int k_rescan(void) { rescans++; return 3; }
static const struct vmd_scaler *scaler_got;
static int k_scaler(const struct vmd_scaler *sc) { scaler_got = sc; return 0; }
static int (*sel_fn)(int); static int sel_n;
static int k_screens(int n, int (*f)(int)) { sel_n = n; sel_fn = f; return 0; }
static volatile uint32_t tk;
static struct vmd_kapi kapi = { sizeof(struct vmd_kapi), VMD_ABI, k_log, k_logv, k_alloc, k_free, k_udelay, &tk,
    k_pci_read, k_pci_write, k_map_bar, 0, 0, 0, 0, 0, k_map_phys, k_set_control, k_quirk, k_rescan, k_scaler,
    k_screen, 0, 0, 0, k_screens, 0, k_modes };
const struct vmd_kapi *K;
int vmdlib_init(const struct vmd_kapi *k, uint32_t h) { (void)h; K = k; return 0; }
void vmdlib_exit(void) {}

static int pll_dead;
static uint32_t R(uint32_t r) { return *(uint32_t *)(regs + r); }
static void W(uint32_t r, uint32_t v) { *(uint32_t *)(regs + r) = v; }
static uint32_t wlog[8192][2]; static int nw;

uint32_t test_rd(uint32_t r);
void test_wr(uint32_t r, uint32_t v);
#include "hswhdmi/hswhdmi.c"

uint32_t test_rd(uint32_t r)
{
    if (r == WRPLL_CTL(0) && pll_dead) return R(r) | WRPLL_ENABLE;      /* (never free) */
    if (r == GMBUS2) return gm_pin == monitor_pin ? GMBUS_HW_RDY | GMBUS_HW_WAIT_PHASE : GMBUS_SATOER;
    if (r == GMBUS3) { uint32_t v = 0; for (int k = 0; k < 4; k++) v |= (uint32_t)fake_edid[(gm_pos + k) & 255] << (8 * k); gm_pos += 4; return v; }
    if (r == PIPEDSL(0) || r == PIPEDSL(1) || r == PIPEDSL(2)) { static uint32_t n; return n++ & 0x1FFF; }
    if ((r == PIPECONF(0) || r == PIPECONF(1) || r == PIPECONF(2) || r == PIPECONF_EDP) && (R(r) & PIPECONF_ENABLE)) return R(r) | PIPECONF_ACTIVE;
    if (r == PIPECONF(0)) return R(r) & ~PIPECONF_ACTIVE;
    if (r == PIPECONF_EDP) return R(r) & ~PIPECONF_ACTIVE;
    if (r == DDI_BUF_CTL(1) && !(R(r) & DDI_BUF_ENABLE)) return R(r) | DDI_BUF_IS_IDLE;
    return R(r);
}
void test_wr(uint32_t r, uint32_t v)
{
    if (nw < 8192) { wlog[nw][0] = r; wlog[nw][1] = v; nw++; }
    if (r == GMBUS0) gm_pin = (int)(v & 0xFF);
    if (r == GMBUS1 && (v & GMBUS_SW_RDY) && (v & GMBUS_CYCLE_INDEX)) gm_pos = (int)((v >> 8) & 0xFF);
    if (r == PIPECONF(0) || r == PIPECONF(1) || r == PIPECONF(2) || r == PIPECONF_EDP) v &= ~PIPECONF_ACTIVE;   /* read-only */
    if (r == PCODE_MAILBOX && v == (PCODE_READY | 0x19)) {          /* the power unit: IPS */
        pcode[npcode++ & 7] = R(PCODE_DATA); W(IPS_CTL, R(PCODE_DATA) & IPS_ENABLE); v &= ~PCODE_READY;
    }
    if (r == PWR_WELL_CTL2) v = (v & PWR_WELL_REQ) ? v | PWR_WELL_STATE : v & ~PWR_WELL_STATE;
    W(r, v);
}

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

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
    memcpy(v, "$VBT HASWELL        ", 20);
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
    /* eDP on port A */
    ch[2] = 0x06; ch[3] = 0x18; ch[16] = 10;
    /* HDMI on port B: type 60D2h, ddc pin 5, level 8 */
    ch += csize; ch[2] = 0xD2; ch[3] = 0x60; ch[16] = 1; ch[19] = 5; ch[7] = 8;
    /* DP on port C */
    ch += csize; ch[2] = 0xC6; ch[3] = 0x68; ch[16] = 8; ch[19] = 4;
    i += 5 + nchild * csize;
    b[20] = (uint8_t)i; b[21] = (uint8_t)(i >> 8);
}

static void make_chip(void)
{
    memset(regs, 0, sizeof regs);
    W(LCPLL_CTL, 2u << 26);                          /* not 450: ULT -> 337.5 MHz */
    W(SFUSE_STRAP, SFUSE_DDIB | SFUSE_DDIC);
    W(MCH_SSKPD + 4, 0x14u << 24);                   /* WM0 latency 2.0 us */
    W(DSPCNTR(0), DSP_ENABLE | DSP_GAMMA_ENABLE | (6u << 26) | (1u << 14));
    W(TR(0, PIPESRC), (1365u << 16) | 767u);
    W(DSPSURF(0), 0x00800000);
    W(DSPSTRIDE(0), 5504);
    W(DDI_FUNC_CTL_EDP, DDI_FUNC_ENABLE);
    W(PIPECONF_EDP, PIPECONF_ENABLE);
    W(WM_LP(1), WM_LP_EN | 0x1234); W(WM_LP(2), WM_LP_EN | 0x2345); W(WM_LP(3), WM_LP_EN | 0x3456);
    W(WM0_PIPE(0), 0x00100808);
    W(DDI_BUF_CTL(1), DDI_BUF_PORT_REVERSAL);
}

static uint32_t first_write_index(uint32_t reg) { for (int i = 0; i < nw; i++) if (wlog[i][0] == reg) return (uint32_t)i; return 0xFFFFFFFF; }
static uint32_t last_write_index(uint32_t reg) { uint32_t k = 0xFFFFFFFF; for (int i = 0; i < nw; i++) if (wlog[i][0] == reg) k = (uint32_t)i; return k; }

/* ---- the resolution (vmd_kapi.video_modes) */
static void fresh(void)
{
    lit = adopted = 0; lport = lpipe = lpll = -1; lp_saved = lp_keep = 0; sc_on = 0; src_pipe = -1; full_w = 0; show_sel = 0;
    want_port = -1; want_w = want_h = want_hz = 0; want_dvi = want_noaudio = 0; mon_port = -1; dark = 0; home_known = home_had = 0; home.w = 0; big = 0;
    screen.phys = 0xE0800000u; screen.w = 1366; screen.h = 768; screen.pitch = 5504; screen_moves = 0;
    memset(gtt, 0, sizeof gtt);
    nw = 0;
}
static const char *listing(void)
{
    static char b[2048]; struct vmd_mode v[32]; int n = moder_got->list(v, 32), k = 0;
    b[0] = 0;
    for (int i = 0; i < n; i++) k += sprintf(b + k, "%ux%u@%u%s%s ", v[i].w, v[i].h, v[i].hz, v[i].flags & 1 ? "*" : "", v[i].flags & 2 ? "+" : "");
    return b;
}
static void timings(int t, const struct mode *m, const char *what)
{
    CHECK(R(TR(t, HTOTAL)) == ((m->hdisp - 1u) | (m->htot - 1u) << 16) && R(TR(t, VTOTAL)) == ((m->vdisp - 1u) | (m->vtot - 1u) << 16) &&
          R(TR(t, HSYNC)) == ((m->hss - 1u) | (m->hse - 1u) << 16) && R(TR(t, VSYNC)) == ((m->vss - 1u) | (m->vse - 1u) << 16), "%s: timings on %c", what, 'A' + t);
}
static void test_res(void)
{
    char buf[2048];
    /* the timings: as VESA's, their rate the one in the EDID's words */
    for (int i = 0; i < NDMT; i++) CHECK(dmt[i].hss > dmt[i].hdisp && dmt[i].hse > dmt[i].hss && dmt[i].htot > dmt[i].hse &&
                                         dmt[i].vss >= dmt[i].vdisp && dmt[i].vse > dmt[i].vss && dmt[i].vtot > dmt[i].vse, "dmt %d", i);
    make_edid();
    fake_edid[35] = 0x80 | 0x20 | 0x01; fake_edid[36] = 0x08 | 0x04;                 /* 720x400@70, 640x480, 800x600; 1024x768@60, 70 */
    memset(fake_edid + 38, 1, 16); fake_edid[38] = 0x81; fake_edid[39] = 0x80;     /* 1280x1024@60 */
    fake_edid[40] = 0xD1; fake_edid[41] = 0x00;                                    /* 1920x1200@60 (16:10) */
    fix_sum(fake_edid);
    monitor_pin = 5;

    /* a laptop: panel 1366x768 on eDP, HDMI its mirror */
    fresh(); make_chip();
    W(DDI_FUNC_CTL_EDP, DDI_FUNC_ENABLE | (2u << 24)); W(IPS_CTL, IPS_ENABLE);
    W(0x6F000, 1365u | 1525u << 16); W(0x6F00C, 767u | 789u << 16);
    strcpy(buf, "on auto"); CHECK(ctl_fn(VMD_CTL_SET, buf, sizeof buf) == 0 && lit && lpipe == 0 && src_pipe == 1, "laptop lit");
    printf("laptop: %s\n", listing());
    CHECK(!strncmp(listing(), "1920x1080@60+ ", 14) && strstr(listing(), "1280x720@60 ") && strstr(listing(), "640x480@60") && strstr(listing(), "720x400@70") &&
          strstr(listing(), "1024x768@70") && strstr(listing(), "1280x1024@60") && strstr(listing(), "1920x1080@50") && !strchr(listing(), '*'), "its modes");
    nw = 0;
    CHECK(moder_got->set(1920, 1080, 60) == 0, "1080p");
    CHECK(screen.w == 1920 && screen.h == 1080 && screen.pitch == 7680 && screen.phys == (uintptr_t)big && big, "vmdos at 1080p: %ux%u", screen.w, screen.h);
    {   uint32_t at = BIG_GTT >> 12, pages = big_len >> 12; int ok = pages >= 1920 * 1080 / 1024;
        for (uint32_t i = 0; i < pages; i++) if (gtt[at + i] != (((uint32_t)(uintptr_t)big + i * 4096) | 1)) ok = 0;
        CHECK(ok && !gtt[at - 1] && !gtt[at + pages], "the GTT: %u pages", pages);
        CHECK(first_write_index(GFX_FLSH_CNTL) < first_write_index(DSPSURF(1)), "flushed before it is shown"); }
    CHECK(R(DSPSURF(0)) == BIG_GTT && R(DSPSURF(1)) == BIG_GTT && R(DSPSTRIDE(0)) == 7680 && R(DSPSTRIDE(1)) == 7680, "both planes on it");
    CHECK(R(TR(0, PIPESRC)) == (1919u << 16 | 1079u) && R(PF_CTL(0)) == 0, "HDMI pixel for pixel");
    CHECK(R(TR(1, PIPESRC)) == (1919u << 16 | 1079u) && R(PF_CTL(1)) == (PF_ENABLE | PF_FILTER_MED_3x3 | 1u << 29) && R(PF_WIN_SZ(1)) == (1364u << 16 | 768u),
          "the panel shrinks it: %08x %08x", R(PF_CTL(1)), R(PF_WIN_SZ(1)));
    CHECK((R(PIPECONF_EDP) & PIPECONF_ENABLE) && (R(PIPECONF(0)) & PIPECONF_ENABLE) && !(R(WM_LP(1)) & WM_LP_EN), "both run, no LP watermarks");
    timings(0, &known[0], "1080p");
    CHECK(!strncmp(listing(), "1920x1080@60*+ ", 15), "it is the one now: %s", listing());
    /* the card's scaling on the new size: Doom in 1440x1080 */
    CHECK(scaler_got->show(0, 0, 960, 600, 240, 0, 1440, 1080) == 0 && sc_on && R(TR(0, PIPESRC)) == (959u << 16 | 599u) && R(PF_WIN_SZ(0)) == (1440u << 16 | 1080u) &&
          R(PF_WIN_POS(0)) == 240u << 16, "scaled at 1080p: %08x", R(PF_WIN_SZ(0)));
    scaler_got->show(0, 0, 1920, 1080, 0, 0, 1920, 1080);
    CHECK(moder_got->set(0, 0, 0) == 0 && screen.w == 1366 && screen.phys == 0xE0800000u && cur.clock == 148500 && R(TR(0, PIPESRC)) == (1365u << 16 | 767u) &&
          (R(PF_CTL(0)) & PF_ENABLE) && R(TR(1, PIPESRC)) == (1365u << 16 | 767u) && !(R(PF_CTL(1)) & PF_ENABLE) && !strchr(listing(), '*'), "as the firmware had it: %08x", R(TR(0, PIPESRC)));
    /* 70 Hz at 1024x768: in the firmware's framebuffer's corner */
    CHECK(moder_got->set(1024, 768, 70) == 0 && screen.phys == 0xE0800000u && screen.w == 1024 && screen.h == 768 && screen.pitch == 5504, "1024x768 in the old one");
    CHECK(R(DSPSURF(0)) == 0x00800000 && R(DSPSTRIDE(0)) == 5504 && cur.clock == 75000 && cur.vtot == 806, "70 Hz: %u", cur.clock);
    CHECK((R(WRPLL_CTL(0)) & WRPLL_ENABLE) && !(R(WRPLL_CTL(1)) & WRPLL_ENABLE), "one PLL");
    CHECK(R(PF_WIN_SZ(1)) == (1024u << 16 | 768u) && R(PF_WIN_POS(1)) == 171u << 16, "the panel: centered %08x %08x", R(PF_WIN_SZ(1)), R(PF_WIN_POS(1)));
    /* not one of its modes; and one that doesn't come up: back */
    CHECK(moder_got->set(1600, 1200, 60) != 0 && screen.w == 1024, "refused");
    pll_dead = 1; W(WRPLL_CTL(1), WRPLL_ENABLE);
    CHECK(moder_got->set(1280, 720, 60) != 0 && screen.w == 1024 && screen.h == 768 && !busy, "back at 1024x768: %ux%u", screen.w, screen.h);
    CHECK(R(TR(1, PIPESRC)) == (1023u << 16 | 767u) && (R(DSPCNTR(1)) & DSP_ENABLE), "the panel shows it");
    pll_dead = 0; W(WRPLL_CTL(1), 0); W(WRPLL_CTL(0), 0);
    CHECK(moder_got->set(1280, 720, 60) == 0 && cur.vic == 4 && screen.w == 1280, "then 720p");
    screen_bad = 1; nw = 0;
    CHECK(moder_got->set(1920, 1080, 60) != 0 && first_write_index(PIPECONF(0)) == 0xFFFFFFFF && first_write_index(PIPECONF_EDP) == 0xFFFFFFFF, "vmdos can't: nothing touched");
    screen_bad = 0;
    strcpy(buf, "off"); ctl_fn(VMD_CTL_SET, buf, sizeof buf);
    CHECK(!lit && !(R(WM_LP(1)) & WM_LP_EN) && R(TR(1, PIPESRC)) == (1279u << 16 | 719u), "off: the panel stays at the size, no LP watermarks");
    strcpy(buf, "res"); ctl_fn(VMD_CTL_SET, buf, sizeof buf); printf("%s\n", buf);
    strcpy(buf, "RES 1024X768@60"); CHECK(ctl_fn(VMD_CTL_SET, buf, sizeof buf) == 0 && lit && cur.clock == 65000, "the command: %s", buf);

    /* a desktop: the firmware lit the monitor at 1024x768 from pipe A */
    for (int hd = 0; hd < 2; hd++) {
        fresh(); make_chip();
        W(DDI_FUNC_CTL_EDP, 0); W(PIPECONF_EDP, 0);
        screen.w = 1024; screen.h = 768; screen.pitch = 4096;
        W(TR(0, PIPESRC), 1023u << 16 | 767u); W(DSPSTRIDE(0), 4096);
        W(0x60400, DDI_FUNC_ENABLE | (1u << 28) | (hd ? DDI_FUNC_MODE_HDMI : DDI_FUNC_MODE_DVI)); W(PIPECONF(0), PIPECONF_ENABLE);
        W(0x60000, 1023u | 1343u << 16); W(0x60008, 1047u | 1183u << 16); W(0x6000C, 767u | 805u << 16); W(0x60014, 770u | 776u << 16);
        unsigned r2, n2, pd; wrpll_calc(65000000, &r2, &n2, &pd);
        W(WRPLL_CTL(1), WRPLL_ENABLE | WRPLL_REF_LCPLL | r2 | pd << 8 | n2 << 16);
        W(DDI_BUF_CTL(1), DDI_BUF_ENABLE); W(PORT_CLK_SEL(1), PORT_CLK_SEL_WRPLL(1)); W(TRANS_CLK_SEL(0), TRANS_CLK_SEL_PORT(1));
        strcpy(buf, "on auto"); ctl_fn(VMD_CTL_SET, buf, sizeof buf);
        CHECK(lit == hd && adopted == hd && mon_port == 1 && src_pipe == 0, "desktop: lit %d adopted %d port %d", lit, adopted, mon_port);
        printf("desktop: %s\n", listing());
        CHECK(strstr(listing(), "1024x768@60*") && strstr(listing(), "1920x1080@60+") && strstr(listing(), "1920x1200@60"), "its modes, and now");
        nw = 0;
        CHECK(moder_got->set(1920, 1080, 60) == 0 && lit && !adopted && lpipe == 0 && src_pipe == 0 && screen.w == 1920, "1080p on the same pipe");
        timings(0, &known[0], "desktop");
        CHECK(R(DSPSURF(0)) == BIG_GTT && R(DSPSTRIDE(0)) == 7680 && R(DSPCNTR(0)) == (DSP_ENABLE | 6u << 26 | 1u << 14) && R(PF_CTL(0)) == 0, "its plane %08x", R(DSPCNTR(0)));
        CHECK((R(0x60400) & (7u << 24)) == DDI_FUNC_MODE_HDMI && R(AUD_PIN_ELD_CP_VLD) == (AUDIO_OUTPUT_ENABLE(0) | AUDIO_ELD_VALID(0)), "HDMI mode, sound");
        {   /* off in Linux's order before anything changes: plane, pipe, port, clock, PLL */
            int pl = (int)first_write_index(DSPCNTR(0)), pi = (int)first_write_index(PIPECONF(0)), bu = (int)first_write_index(DDI_BUF_CTL(1)),
                ck = (int)first_write_index(PORT_CLK_SEL(1)), pp = (int)first_write_index(WRPLL_CTL(1)), ht = (int)first_write_index(TR(0, HTOTAL)),
                np = (int)first_write_index(WRPLL_CTL(0)); if (np > ht) np = (int)first_write_index(WRPLL_CTL(1));
            CHECK(pl >= 0 && pl < pi && pi < bu && bu < ck && ck < pp && pp < ht && np < ht, "order %d %d %d %d %d %d %d", pl, pi, bu, ck, pp, np, ht); }
        CHECK(moder_got->set(720, 400, 70) == 0 && screen.w == 720 && screen.phys == 0xE0800000u && cur.clock == 28320 && !(R(0x60400) & DDI_FUNC_PHSYNC) &&
              (R(0x60400) & DDI_FUNC_PVSYNC), "the VGA's 70 Hz");
        /* one that fails: the old mode again */
        pll_dead = 1; W(PORT_CLK_SEL(3), PORT_CLK_SEL_WRPLL(1));
        W(WRPLL_CTL(1), WRPLL_ENABLE);
        CHECK(moder_got->set(1280, 720, 60) != 0 && screen.w == 720 && !busy, "no PLL: refused, vmdos back at 720x400: %u", screen.w);
        pll_dead = 0; W(WRPLL_CTL(0), 0); W(WRPLL_CTL(1), 0); W(PORT_CLK_SEL(3), 0);
        CHECK(moder_got->set(1280, 720, 60) == 0 && screen.w == 1280 && (R(DSPCNTR(0)) & DSP_ENABLE) && (R(PIPECONF(0)) & PIPECONF_ENABLE), "and it comes up when it can: %08x", R(DSPCNTR(0)));
        monitor_pin = 9;
        CHECK(moder_got->set(1920, 1080, 60) != 0 && screen.w != 1920 && !busy, "the monitor gone: not changed (%ux%u)", screen.w, screen.h);
        monitor_pin = 5;
        CHECK(moder_got->set(1920, 1080, 60) == 0 && screen.w == 1920, "there again: it works");
        CHECK(moder_got->set(0, 0, 0) == 0 && screen.w == 1024 && screen.h == 768 && cur.clock > 64900 && cur.clock < 65100 && R(DSPSURF(0)) == 0x00800000, "back to the firmware's: %ux%u %u %08x", screen.w, screen.h, cur.clock, R(DSPSURF(0)));
        moder_got->set(1920, 1080, 60);
        strcpy(buf, "off"); ctl_fn(VMD_CTL_SET, buf, sizeof buf);
        CHECK(!lit && (R(PIPECONF(0)) & PIPECONF_ENABLE) && (R(DSPCNTR(0)) & DSP_ENABLE) && !R(AUD_PIN_ELD_CP_VLD), "off: only the sound, it's the only screen");
        strcpy(buf, "on"); ctl_fn(VMD_CTL_SET, buf, sizeof buf);
        CHECK(lit && adopted && cur.clock == 148500 && R(DSPSURF(0)) == BIG_GTT, "on: the sound back");
        CHECK(scaler_got->show(0, 0, 960, 600, 240, 0, 1440, 1080) == 0 && sc_on, "scaling after it");
        CHECK(moder_got->set(1280, 720, 60) == 0 && !sc_on && R(TR(0, PIPESRC)) == (1279u << 16 | 719u), "changed while scaled");
    }
    fresh();
    /* vmdos on another card's screen: none of our business */
    screen.phys = 0xC0000000u;
    CHECK(!*listing() && moder_got->set(1280, 720, 60) != 0, "another card's screen");
}

int main(void)
{
    /* ---- WRPLL: the output within budget of the ask, over HDMI clocks */
    static const uint32_t clocks[] = { 25175, 25200, 27000, 65000, 74250, 108000, 148500, 154000, 162000, 297000 };
    for (unsigned i = 0; i < sizeof clocks / sizeof clocks[0]; i++) {
        unsigned r2, n2, p;
        wrpll_calc(clocks[i] * 1000, &r2, &n2, &p);
        double got = 540000.0 * n2 / ((double)p * r2);   /* Linux: 2 x hsw_ddi_calc_wrpll_link */
        double ppm = (got - clocks[i]) / clocks[i] * 1e6;
        double ref = 2700.0 * 2 / r2, vco = 2700.0 * n2 / r2;
        printf("WRPLL %6u kHz: r2 %3u n2 %3u p %2u -> %.3f kHz (%+.1f ppm) ref %.1f vco %.0f\n", clocks[i], r2, n2, p, got, ppm, ref, vco);
        CHECK(ref >= 48 && ref <= 400 && vco >= 2400 && vco <= 4800, "PLL limits for %u", clocks[i]);
        CHECK(ppm < 1000 && ppm > -1000, "%u off by %.1f ppm", clocks[i], ppm);
        CHECK(r2 <= 255 && n2 <= 255 && p <= 63, "fields fit");
    }

    /* ---- the whole on sequence */
    make_edid(); make_vbt(); make_chip();
    pipe_swap = 0;                                                   /* the cases below: HDMI on pipe B (noswap) */
    int e = vmd_module.init(&kapi);
    CHECK(e == 0, "init %d", e);
    CHECK(lit == 1 && lport == 1 && lpipe == 1, "lit %d port %d pipe %d", lit, lport, lpipe);
    CHECK(cdclk == 337500, "cdclk %u", cdclk);
    CHECK(vports[1].hdmi && vports[1].ddc_pin == 5 && vports[1].level == 8, "VBT port B");
    CHECK(vports[2].dp && !vports[2].dvi, "VBT port C is DP only");
    CHECK(sink.hdmi && sink.audio && sink.qs && !strcmp(sink.name, "TEST TV"), "sink %d %d %d '%s'", sink.hdmi, sink.audio, sink.qs, sink.name);
    CHECK(cur.hdisp == 1920 && cur.vdisp == 1080 && cur.clock == 148500 && cur.vic == 16, "mode %ux%u %u vic %u", cur.hdisp, cur.vdisp, cur.clock, cur.vic);
    CHECK(cur.htot == 2200 && cur.hss == 2008 && cur.hse == 2052 && cur.vtot == 1125 && cur.vss == 1084 && cur.vse == 1089, "timings");
    CHECK(cur.phsync && cur.pvsync, "sync polarity");

    /* ELD as drm_edid_to_eld builds it */
    const uint8_t *eld = sink.eld;
    printf("ELD (%d):", sink.eld_len); for (int i = 0; i < sink.eld_len; i++) printf(" %02x", eld[i]); printf("\n");
    CHECK(eld[0] == 0x10, "ELD version");
    CHECK(eld[4] == (3 << 5 | 7), "CEA ver/MNL %02x", eld[4]);
    CHECK(eld[5] == 0x10, "SAD count/conn %02x", eld[5]);
    CHECK(eld[7] == 0x01, "speakers");
    CHECK(eld[16] == 0x4C && eld[17] == 0x2D && eld[18] == 0x34 && eld[19] == 0x12, "mfg/product");
    CHECK(!memcmp(eld + 20, "TEST TV", 7) && eld[27] == 0x09 && eld[28] == 0x07 && eld[29] == 0x07, "name + SAD");
    CHECK(eld[2] == (16 + 7 + 3 + 3) / 4 && sink.eld_len == 4 + eld[2] * 4, "baseline len %u", eld[2]);

    /* registers */
    uint32_t pll = R(WRPLL_CTL(0));
    CHECK((pll & WRPLL_ENABLE) && (pll & WRPLL_REF_LCPLL) == WRPLL_REF_LCPLL, "WRPLL1 %08x", pll);
    CHECK(R(PORT_CLK_SEL(1)) == (4u << 29), "PORT_CLK_SEL %08x", R(PORT_CLK_SEL(1)));
    CHECK(R(TRANS_CLK_SEL(1)) == (2u << 29), "TRANS_CLK_SEL %08x", R(TRANS_CLK_SEL(1)));
    CHECK(R(DDI_BUF_TRANS_LO(1, 9)) == 0x00FFFFFF && R(DDI_BUF_TRANS_HI(1, 9)) == 0x00140005, "buf trans level 8");
    CHECK(R(DDI_BUF_TRANS_LO(1, 9)) == R(0x64E60 + 72), "trans address");
    CHECK(R(TR(1, HTOTAL)) == (1919u | 2199u << 16) && R(0x61000) == R(TR(1, HTOTAL)), "HTOTAL B %08x", R(0x61000));
    CHECK(R(0x6100C) == (1079u | 1124u << 16), "VTOTAL B");
    CHECK(R(0x61008) == (2007u | 2051u << 16) && R(0x61014) == (1083u | 1088u << 16), "sync B");
    CHECK(R(0x6101C) == (1365u << 16 | 767u), "PIPESRC B = the panel");
    CHECK(R(0x61400) == (DDI_FUNC_ENABLE | (1u << 28) | DDI_FUNC_MODE_HDMI | DDI_FUNC_PVSYNC | DDI_FUNC_PHSYNC), "DDI_FUNC_CTL B %08x", R(0x61400));
    CHECK(R(0x71008) & PIPECONF_ENABLE, "PIPECONF B");
    CHECK(R(0x68880) == (PF_ENABLE | PF_FILTER_MED_3x3 | (1u << 29)), "PF_CTL B %08x", R(0x68880));
    printf("PF win %08x pos %08x\n", R(0x68874), R(0x68870));
    CHECK((R(0x68874) >> 16) == 1920 && (R(0x68874) & 0xFFFF) >= 1076 && (R(0x68874) & 0xFFFF) <= 1080 &&
          (R(0x68870) & 0xFFFF) == (1080 - (R(0x68874) & 0xFFFF)) / 2, "PF size (1366x768 is a hair wider than 16:9)");
    CHECK(R(DDI_BUF_CTL(1)) == (DDI_BUF_ENABLE | DDI_BUF_PORT_REVERSAL), "DDI_BUF_CTL B %08x", R(DDI_BUF_CTL(1)));
    CHECK(R(0x71180) == (DSP_ENABLE | (6u << 26) | (1u << 14)), "DSPCNTR B %08x (no gamma/CSC)", R(0x71180));
    CHECK(R(0x7119C) == 0x00800000 && R(0x71188) == 5504, "plane B = the panel's surface");
    CHECK(!(R(WM_LP(1)) & WM_LP_EN) && !(R(WM_LP(2)) & WM_LP_EN) && !(R(WM_LP(3)) & WM_LP_EN), "LP watermarks off");
    uint32_t wm = R(0x45104) >> 16;
    printf("WM0 B %u, linetime %08x\n", wm, R(0x45274));
    CHECK(wm == (148500u * 4 * 20 + 9999) / 10000 / 64 + 2 || wm == ((148500u * 4 * 20 + 9999) / 10000 + 63) / 64 + 2, "WM0 %u", wm);
    CHECK((R(0x45274) & 0x1FF) == (2200 * 8000 + 74250) / 148500, "linetime");
    CHECK(R(PWR_WELL_CTL2) & PWR_WELL_REQ, "power well requested");
    /* audio */
    CHECK(R(AUD_PIN_ELD_CP_VLD) == (AUDIO_OUTPUT_ENABLE(1) | AUDIO_ELD_VALID(1)), "ELD valid / out enable B %08x", R(AUD_PIN_ELD_CP_VLD));
    CHECK((R(0x65100) & AUD_PIXCLK_MASK) == (9u << 16) && !(R(0x65100) & AUD_N_PROG_ENABLE), "AUD_CFG B %08x", R(0x65100));
    int eldw = 0; uint32_t first = 0;
    for (int i = 0; i < nw; i++) if (wlog[i][0] == 0x65150) { if (!eldw) first = wlog[i][1]; eldw++; }
    CHECK(eldw == sink.eld_len / 4 && first == (uint32_t)(eld[0] | eld[1] << 8 | eld[2] << 16 | eld[3] << 24), "ELD dwords %d", eldw);
    CHECK(quirk_got && rescans == 1, "HDA quirk registered, rescans %d", rescans);
    { static uint8_t hda[0x2000]; quirk_got->controller(0x8086, 0x0A0C, hda);
      CHECK(*(uint16_t *)(hda + 0x100C) == 16 && *(uint16_t *)(hda + 0x1010) == 225, "EM4/EM5 for 337.5 MHz");
      memset(hda, 0, sizeof hda); quirk_got->controller(0x8086, 0x9C20, hda);
      CHECK(*(uint16_t *)(hda + 0x100C) == 0, "PCH controller left alone"); }
    /* AVI */
    uint32_t avi[8]; uint8_t ab[32];
    for (int i = 0; i < 8; i++) { avi[i] = R(0x61220 + 4 * i); memcpy(ab + 4 * i, &avi[i], 4); }
    uint8_t s = (uint8_t)(ab[0] + ab[1] + ab[2]); for (int i = 4; i < 4 + 14; i++) s += ab[i];
    printf("AVI:"); for (int i = 0; i < 18; i++) printf(" %02x", ab[i]); printf("\n");
    CHECK(ab[0] == 0x82 && ab[1] == 2 && ab[2] == 13 && ab[3] == 0 && s == 0, "AVI header/checksum");
    CHECK(ab[5] == 0x10 && ab[6] == 0x28 && ab[7] == 0x08 && ab[8] == 16, "AVI body");
    CHECK(R(0x61200) == DIP_EN_AVI, "DIP_CTL B %08x", R(0x61200));

    /* order, as haswell_crtc_enable: PLL, clocks, timings, func, pipe, port, audio, plane */
    uint32_t o_pll = first_write_index(WRPLL_CTL(0)), o_pcs = first_write_index(PORT_CLK_SEL(1)),
             o_tcs = first_write_index(TRANS_CLK_SEL(1)), o_ht = first_write_index(0x61000),
             o_func = first_write_index(0x61400), o_pipe = last_write_index(0x71008),
             o_buf = last_write_index(DDI_BUF_CTL(1)), o_eld = last_write_index(AUD_PIN_ELD_CP_VLD),
             o_surf = last_write_index(0x7119C), o_lp = first_write_index(WM_LP(3)), o_pw = first_write_index(PWR_WELL_CTL2);
    CHECK(o_pw < o_lp && o_lp < o_pll && o_pll < o_pcs && o_pcs < o_tcs && o_tcs < o_ht && o_ht < o_func &&
          o_func < o_pipe && o_pipe < o_buf && o_buf < o_eld && o_eld < o_surf, "order %u %u %u %u %u %u %u %u %u %u %u",
          o_pw, o_lp, o_pll, o_pcs, o_tcs, o_ht, o_func, o_pipe, o_buf, o_eld, o_surf);

    /* ---- commands */
    char buf[2048];
    strcpy(buf, "regs"); ctl_fn(VMD_CTL_SET, buf, sizeof buf); printf("--- regs:\n%s\n", buf);
    ctl_fn(VMD_CTL_STATUS, buf, sizeof buf); printf("--- status:\n%s\n", buf);
    strcpy(buf, "OFF"); ctl_fn(VMD_CTL_SET, buf, sizeof buf);
    CHECK(!lit && !(R(0x71008) & PIPECONF_ENABLE) && !(R(DDI_BUF_CTL(1)) & DDI_BUF_ENABLE) && !(R(WRPLL_CTL(0)) & WRPLL_ENABLE), "off");
    CHECK(R(WM_LP(1)) == (WM_LP_EN | 0x1234) && R(WM_LP(3)) == (WM_LP_EN | 0x3456), "LP watermarks back");
    CHECK(R(PORT_CLK_SEL(1)) == PORT_CLK_SEL_NONE && R(TRANS_CLK_SEL(1)) == 0 && R(AUD_PIN_ELD_CP_VLD) == 0, "clocks/audio off");
    /* again, another mode */
    strcpy(buf, "on mode=1280x720 noswap"); int r = ctl_fn(VMD_CTL_SET, buf, sizeof buf);
    CHECK(r == 0 && lit && cur.hdisp == 1280 && cur.clock == 74250 && cur.vic == 4, "720p: %d %u %u", r, cur.hdisp, cur.clock);
    CHECK((R(0x65100) & AUD_PIXCLK_MASK) == (7u << 16), "AUD_CFG 74.25");
    /* DVI */
    strcpy(buf, "on auto noswap dvi"); ctl_fn(VMD_CTL_SET, buf, sizeof buf);
    CHECK(lit && (R(0x61400) & (7u << 24)) == DDI_FUNC_MODE_DVI && !(R(0x61200) & DIP_EN_AVI) && !(R(AUD_PIN_ELD_CP_VLD) & AUDIO_ELD_VALID(1)),
          "DVI mode %08x dip %08x", R(0x61400), R(0x61200));
    /* no monitor */
    monitor_pin = 9;
    strcpy(buf, "on auto noswap"); r = ctl_fn(VMD_CTL_SET, buf, sizeof buf);
    CHECK(r != 0 && !lit, "no monitor: %d", r);
    printf("--- %s\n", buf);

    /* the panel the same size as the mode: no panel fitter */
    monitor_pin = 5; make_chip(); W(TR(0, PIPESRC), (1919u << 16) | 1079u);
    strcpy(buf, "on auto noswap"); ctl_fn(VMD_CTL_SET, buf, sizeof buf);
    CHECK(lit && R(0x68880) == 0, "no pfit at 1080p panel");

    /* the firmware left port B on (as on a real HD 4400 laptop): first with
       nothing feeding it, then fed by transcoder B in DVI mode from WRPLL2 */
    lit = 0; lport = lpipe = lpll = -1; lp_saved = 0;                /* a fresh boot */
    make_chip(); W(DDI_BUF_CTL(1), DDI_BUF_ENABLE | DDI_BUF_PORT_REVERSAL);
    strcpy(buf, "on auto noswap"); r = ctl_fn(VMD_CTL_SET, buf, sizeof buf);
    CHECK(r == 0 && lit && lport == 1 && lpipe == 1, "port left on, nothing behind: %d lit %d", r, lit);
    CHECK(R(DDI_BUF_CTL(1)) & DDI_BUF_ENABLE, "lit again");
    lit = 0; lport = lpipe = lpll = -1; lp_saved = 0;
    make_chip();
    W(DDI_BUF_CTL(1), DDI_BUF_ENABLE); W(PORT_CLK_SEL(1), PORT_CLK_SEL_WRPLL(1)); W(WRPLL_CTL(1), WRPLL_ENABLE | 0x123);
    W(0x61400, DDI_FUNC_ENABLE | (1u << 28) | DDI_FUNC_MODE_DVI); W(0x71008, PIPECONF_ENABLE); W(0x71180, DSP_ENABLE);
    W(TRANS_CLK_SEL(1), TRANS_CLK_SEL_PORT(1)); W(0x61000, 1023u | 1343u << 16); W(0x6100C, 767u | 805u << 16);
    strcpy(buf, "on auto noswap"); r = ctl_fn(VMD_CTL_SET, buf, sizeof buf);
    CHECK(r == 0 && lit && lport == 1 && lpipe == 1, "firmware's pipe B taken over: %d lit %d pipe %d", r, lit, lpipe);
    CHECK(!(R(WRPLL_CTL(1)) & WRPLL_ENABLE) && (R(WRPLL_CTL(0)) & WRPLL_ENABLE), "its WRPLL2 off, ours WRPLL1 on");
    CHECK((R(0x61400) & (7u << 24)) == DDI_FUNC_MODE_HDMI && R(AUD_PIN_ELD_CP_VLD) == (AUDIO_OUTPUT_ENABLE(1) | AUDIO_ELD_VALID(1)),
          "now HDMI mode with audio");
    ctl_fn(VMD_CTL_STATUS, buf, sizeof buf); printf("--- status after takeover:\n%s\n", buf);

    /* lid closed at boot (the HD 4400 laptop's log): the firmware drives
       HDMI itself from pipe A, transcoder A, HDMI mode, 1080p; the module
       keeps its picture and adds the sound */
    lit = 0; adopted = 0; lport = lpipe = lpll = -1; lp_saved = 0;
    make_chip();
    W(TR(0, PIPESRC), (1365u << 16) | 767u);
    W(DDI_FUNC_CTL_EDP, 0); W(PIPECONF_EDP, 0);
    W(0x60400, DDI_FUNC_ENABLE | (1u << 28) | DDI_FUNC_MODE_HDMI | DDI_FUNC_PVSYNC | DDI_FUNC_PHSYNC);
    W(0x70008, PIPECONF_ENABLE | PIPECONF_ACTIVE); W(0x70180, 0x98000000);
    W(0x60000, 1919u | 2199u << 16); W(0x60008, 2007u | 2051u << 16);
    W(0x6000C, 1079u | 1124u << 16); W(0x60014, 1083u | 1088u << 16);
    W(DDI_BUF_CTL(1), DDI_BUF_ENABLE); W(PORT_CLK_SEL(1), PORT_CLK_SEL_WRPLL(0));
    uint32_t fw_pll = WRPLL_ENABLE | WRPLL_REF_LCPLL | 20u | 6u << 8 | 33u << 16;
    W(WRPLL_CTL(0), fw_pll);
    nw = 0;
    strcpy(buf, "on auto noswap"); r = ctl_fn(VMD_CTL_SET, buf, sizeof buf);
    CHECK(r == 0 && lit && adopted && lpipe == 0 && lport == 1, "adopted: %d lit %d adopted %d pipe %d", r, lit, adopted, lpipe);
    CHECK(cur.clock == 148500 && cur.hdisp == 1920 && cur.vic == 16, "its mode %u %u vic %u", cur.clock, cur.hdisp, cur.vic);
    CHECK(R(AUD_PIN_ELD_CP_VLD) == (AUDIO_OUTPUT_ENABLE(0) | AUDIO_ELD_VALID(0)), "audio on pipe A %08x", R(AUD_PIN_ELD_CP_VLD));
    CHECK((R(0x65000) & AUD_PIXCLK_MASK) == (9u << 16), "AUD_CFG A %08x", R(0x65000));
    int vid_writes = 0;
    for (int i = 0; i < nw; i++) {
        uint32_t a = wlog[i][0];
        if ((a >= 0x60000 && a < 0x60500) || (a >= 0x70000 && a < 0x71000) || (a >= 0x46000 && a < 0x46200) ||
            (a >= 0x64000 && a < 0x65000) || (a >= 0x68000 && a < 0x69100) || (a >= 0x45100 && a < 0x45300)) {
            vid_writes++; printf("  video write %05x = %08x\n", a, wlog[i][1]);
        }
    }
    CHECK(vid_writes == 0, "the firmware's picture untouched (%d video writes)", vid_writes);
    CHECK(R(WRPLL_CTL(0)) == fw_pll && (R(0x70008) & PIPECONF_ENABLE) && (R(DDI_BUF_CTL(1)) & DDI_BUF_ENABLE), "still lit");
    CHECK(quirk_got != 0, "HDA quirk registered");
    ctl_fn(VMD_CTL_STATUS, buf, sizeof buf); printf("--- adopted status:\n%s\n", buf);
    strcpy(buf, "off"); ctl_fn(VMD_CTL_SET, buf, sizeof buf);
    CHECK(!lit && R(AUD_PIN_ELD_CP_VLD) == 0 && (R(0x70008) & PIPECONF_ENABLE) && (R(DDI_BUF_CTL(1)) & DDI_BUF_ENABLE) &&
          R(WRPLL_CTL(0)) == fw_pll, "off: sound off, the firmware's picture stays");

    /* GPU scaling, lid open: the panel on eDP (pipe A, always-on path),
       HDMI mirrored on pipe B; vmdos asks 640x400 into its 4:3 box */
    lit = 0; adopted = 0; lport = lpipe = lpll = -1; lp_saved = 0; sc_on = 0; src_pipe = -1; full_w = 0;
    make_chip();
    W(DDI_FUNC_CTL_EDP, DDI_FUNC_ENABLE | (2u << 24));             /* eDP: input A_ON */
    W(DSPOFFSET(0), 0);
    strcpy(buf, "on auto noswap"); r = ctl_fn(VMD_CTL_SET, buf, sizeof buf);
    CHECK(r == 0 && lit && lpipe == 1 && scaler_got, "lit for scaling: %d", r);
    /* past 2x on the HDMI pipe (1438/640): refused, nothing touched; drawn
       at 960x600 it fits both pipes */
    nw = 0;
    max_scale = 200; max_scale_b = 200;                              /* the limits, when asked for */
    CHECK(scaler_got->show(0, 0, 640, 400, 171, 0, 1024, 768) != 0 && !sc_on && R(PF_CTL(0)) == 0, "2.25x refused");
    max_scale_b = 150;
    CHECK(scaler_got->show(0, 0, 960, 600, 171, 0, 1024, 768) != 0 && !sc_on, "960x600: 1.8x on pipe B refused at 1.5");
    max_scale_b = 200;
    CHECK(scaler_got->show(0, 0, 960, 600, 171, 0, 1024, 768) == 0 && sc_on && R(TR(1, PIPESRC)) == (959u << 16 | 599u),
          "960x600 taken with pipe B allowed 2x: %08x", R(TR(1, PIPESRC)));
    scaler_got->show(0, 0, 1366, 768, 0, 0, 1366, 768);
    max_scale = 300; max_scale_b = 300;                              /* the rest: as before */
    nw = 0;
    uint32_t edp0 = R(DDI_FUNC_CTL_EDP), pfb_sz = R(PF_WIN_SZ(1)), pfb_pos = R(PF_WIN_POS(1));
    r = scaler_got->show(0, 0, 640, 400, 171, 0, 1024, 768);         /* the 4:3 box on 1366x768 */
    CHECK(r == 0 && sc_on, "scaling on: %d", r);
    CHECK(DDI_FUNC_EDP_INPUT(R(DDI_FUNC_CTL_EDP)) == 4, "eDP through A_ONOFF: %08x", R(DDI_FUNC_CTL_EDP));
    {   /* the path switched with the eDP pipe stopped, the fitter set before it starts again */
        int off = -1, sw = -1, sz = -1, on = -1;
        for (int i = 0; i < nw; i++) {
            if (wlog[i][0] == PIPECONF_EDP && !(wlog[i][1] & PIPECONF_ENABLE) && off < 0) off = i;
            if (wlog[i][0] == DDI_FUNC_CTL_EDP && sw < 0) sw = i;
            if (wlog[i][0] == PF_WIN_SZ(0) && sz < 0) sz = i;
            if (wlog[i][0] == PIPECONF_EDP && (wlog[i][1] & PIPECONF_ENABLE) && off >= 0 && on < 0) on = i;
        }
        CHECK(off >= 0 && off < sw && sw < sz && sz < on, "eDP: stop %d, switch %d, fitter %d, start %d", off, sw, sz, on);
        CHECK(R(PIPECONF_EDP) & PIPECONF_ENABLE, "eDP pipe running again");
    }
    CHECK(R(TR(0, PIPESRC)) == (639u << 16 | 399u), "pipe A source 640x400: %08x", R(TR(0, PIPESRC)));
    CHECK(R(PF_CTL(0)) == (PF_ENABLE | PF_FILTER_MED_3x3) && R(PF_WIN_POS(0)) == (171u << 16) && R(PF_WIN_SZ(0)) == (1024u << 16 | 768u),
          "pipe A fitter %08x %08x %08x", R(PF_CTL(0)), R(PF_WIN_POS(0)), R(PF_WIN_SZ(0)));
    CHECK(R(DSPOFFSET(0)) == 0, "corner");
    for (int pp = 0; pp < 2; pp++) {                                 /* size written after control: it latches them */
        int c = -1, z = -1;
        for (int i = 0; i < nw; i++) { if (wlog[i][0] == PF_CTL(pp)) c = i; if (wlog[i][0] == PF_WIN_SZ(pp)) z = i; }
        CHECK(c >= 0 && z > c, "pipe %c: fitter size (%d) after control (%d)", 'A' + pp, z, c);
    }
    /* HDMI: its window 1920x1078 at 0,1 for the whole 1366x768; the 4:3 box in it */
    printf("HDMI scaled window: pos %08x size %08x\n", R(PF_WIN_POS(1)), R(PF_WIN_SZ(1)));
    CHECK(R(TR(1, PIPESRC)) == (639u << 16 | 399u) && (R(PF_WIN_SZ(1)) >> 16) == ((1024u * 1920 / 1366) & ~1u) &&
          (R(PF_WIN_POS(1)) >> 16) == 171u * 1920 / 1366, "pipe B scaled into its window");
    /* a mode change while scaled; then back */
    r = scaler_got->show(0, 0, 640, 480, 171, 0, 1024, 768);
    CHECK(r == 0 && R(TR(0, PIPESRC)) == (639u << 16 | 479u), "640x480 now");
    r = scaler_got->show(0, 0, 1366, 768, 0, 0, 1366, 768);
    CHECK(r == 0 && !sc_on && R(DDI_FUNC_CTL_EDP) == edp0 && R(PF_CTL(0)) == 0 && R(TR(0, PIPESRC)) == (1365u << 16 | 767u),
          "back: eDP %08x pf %08x src %08x", R(DDI_FUNC_CTL_EDP), R(PF_CTL(0)), R(TR(0, PIPESRC)));
    CHECK(R(PF_WIN_SZ(1)) == pfb_sz && R(PF_WIN_POS(1)) == pfb_pos && R(TR(1, PIPESRC)) == (1365u << 16 | 767u), "HDMI back");
    CHECK(scaler_got->show(0, 0, 1366, 768, 0, 0, 1024, 768) != 0, "shrinking refused");
    /* HDMI turned on again while scaled: still scaled */
    scaler_got->show(0, 0, 640, 400, 171, 0, 1024, 768);
    strcpy(buf, "on auto noswap"); ctl_fn(VMD_CTL_SET, buf, sizeof buf);
    CHECK(sc_on && R(TR(1, PIPESRC)) == (639u << 16 | 399u) && src_w == 1366, "re-lit while scaled");
    scaler_got->show(0, 0, 1366, 768, 0, 0, 1366, 768);

    /* lid closed: the firmware's pipe A feeds HDMI through its own fitter
       (1366x768 -> 1920x1080); the 4:3 box maps through that window */
    /* the lid closed after boot: the firmware switched the panel's pipe off;
       not a reason to refuse (1280x720 to the screen: pipe B at 1.5x, in its limit) */
    max_scale = 200; max_scale_b = 200;                              /* the defaults */
    scaler_got->show(0, 0, 1366, 768, 0, 0, 1366, 768);
    W(PIPECONF_EDP, R(PIPECONF_EDP) & ~PIPECONF_ENABLE);
    CHECK(scaler_got->show(0, 0, 1280, 720, 0, 0, 1366, 768) == 0 && sc_on, "panel pipe off: still scaled");
    CHECK(!(R(PIPECONF_EDP) & PIPECONF_ENABLE), "the panel's pipe left off");
    scaler_got->show(0, 0, 1366, 768, 0, 0, 1366, 768);
    lit = 0; adopted = 0; lport = lpipe = lpll = -1; lp_saved = 0; sc_on = 0; src_pipe = -1; full_w = 0;
    make_chip();
    W(DDI_FUNC_CTL_EDP, 0); W(PIPECONF_EDP, 0);
    W(0x60400, DDI_FUNC_ENABLE | (1u << 28) | DDI_FUNC_MODE_HDMI); W(0x70008, PIPECONF_ENABLE);
    W(0x60000, 1919u | 2199u << 16); W(0x6000C, 1079u | 1124u << 16);
    W(DDI_BUF_CTL(1), DDI_BUF_ENABLE); W(PORT_CLK_SEL(1), PORT_CLK_SEL_WRPLL(0)); W(WRPLL_CTL(0), fw_pll);
    W(PF_CTL(0), PF_ENABLE | PF_FILTER_MED_3x3); W(PF_WIN_POS(0), 0); W(PF_WIN_SZ(0), 1920u << 16 | 1080u);
    strcpy(buf, "on auto noswap"); ctl_fn(VMD_CTL_SET, buf, sizeof buf);
    CHECK(adopted, "adopted");
    CHECK(scaler_got->show(0, 0, 640, 400, 171, 0, 1024, 768) != 0, "lid closed: 2.25x on pipe A refused by default (drawn larger)");
    CHECK(scaler_got->show(0, 0, 960, 600, 171, 0, 1024, 768) == 0 && sc_on, "lid closed: 960x600 (1.5x/1.8x) taken");
    scaler_got->show(0, 0, 1366, 768, 0, 0, 1366, 768);
    max_scale = 300;                                                 /* the mapping below at 640x400 */
    nw = 0;
    r = scaler_got->show(0, 0, 640, 400, 171, 0, 1024, 768);
    CHECK(r == 0 && R(PF_WIN_SZ(0)) == ((1024u * 1920 / 1366 & ~1u) << 16 | 1080u) && (R(PF_WIN_POS(0)) >> 16) == 171u * 1920 / 1366,
          "through the firmware's window: %08x %08x", R(PF_WIN_POS(0)), R(PF_WIN_SZ(0)));
    CHECK(R(DDI_FUNC_CTL_EDP) == 0, "no eDP to switch");
    {   /* lid closed too: pipe A stopped around the change, running after */
        int off = -1, sz = -1, on = -1;
        for (int i = 0; i < nw; i++) {
            if (wlog[i][0] == PIPECONF(0) && !(wlog[i][1] & PIPECONF_ENABLE) && off < 0) off = i;
            if (wlog[i][0] == PF_WIN_SZ(0) && off >= 0 && sz < 0) sz = i;
            if (wlog[i][0] == PIPECONF(0) && (wlog[i][1] & PIPECONF_ENABLE) && sz >= 0 && on < 0) on = i;
        }
        CHECK(off >= 0 && off < sz && sz < on && (R(PIPECONF(0)) & PIPECONF_ENABLE), "pipe A: stop %d, fitter %d, start %d", off, sz, on);
    }
    scaler_got->show(0, 0, 1366, 768, 0, 0, 1366, 768);
    CHECK(R(PF_WIN_SZ(0)) == (1920u << 16 | 1080u) && R(PF_CTL(0)) == (PF_ENABLE | PF_FILTER_MED_3x3), "the firmware's fitter back");

    /* the default: lid open, the panel on eDP from pipe A; lighting HDMI
       moves the panel to pipe B and gives the HDMI screen pipe A, whose
       fitter scales cleanly; GPU scaling then uses pipe A for HDMI */
    lit = 0; adopted = 0; lport = lpipe = lpll = -1; lp_saved = 0; sc_on = 0; src_pipe = -1; full_w = 0;
    max_scale = 200; max_scale_b = 200;
    make_chip();
    W(DDI_FUNC_CTL_EDP, DDI_FUNC_ENABLE | (2u << 24));             /* eDP: input A_ON */
    W(IPS_CTL, IPS_ENABLE);
    W(WM0_PIPE(0), 0x00100808); W(PIPE_WM_LINETIME(0), 0x30);
    strcpy(buf, "on auto"); r = ctl_fn(VMD_CTL_SET, buf, sizeof buf);    /* auto: swap back on */
    CHECK(r == 0 && lit && lpipe == 0 && src_pipe == 1, "swapped: HDMI pipe %d, panel pipe %d", lpipe, src_pipe);
    CHECK(DDI_FUNC_EDP_INPUT(R(DDI_FUNC_CTL_EDP)) == 5 && (R(PIPECONF_EDP) & PIPECONF_ENABLE), "eDP from pipe B: %08x", R(DDI_FUNC_CTL_EDP));
    CHECK(R(DSPSURF(1)) == 0x00800000 && R(DSPSTRIDE(1)) == 5504 && R(TR(1, PIPESRC)) == (1365u << 16 | 767u) &&
          !(R(DSPCNTR(1)) & DSP_GAMMA_ENABLE) && (R(DSPCNTR(1)) & DSP_ENABLE), "the panel's picture on pipe B");
    CHECK(R(WM0_PIPE(1)) == 0x00100808 && !(R(IPS_CTL) & IPS_ENABLE), "pipe B's watermarks, IPS off");
    CHECK(R(TR(0, DDI_FUNC_CTL)) == (DDI_FUNC_ENABLE | (1u << 28) | DDI_FUNC_MODE_HDMI | DDI_FUNC_PVSYNC | DDI_FUNC_PHSYNC) &&
          (R(PIPECONF(0)) & PIPECONF_ENABLE) && R(TRANS_CLK_SEL(0)) == (2u << 29), "HDMI on transcoder A");
    CHECK(R(DSPSURF(0)) == 0x00800000 && R(PF_CTL(0)) == (PF_ENABLE | PF_FILTER_MED_3x3), "pipe A: the HDMI screen, fitted");
    CHECK(R(AUD_PIN_ELD_CP_VLD) == (AUDIO_OUTPUT_ENABLE(0) | AUDIO_ELD_VALID(0)), "audio on pipe A");
    /* GPU scaling: Doom at 960x600 (640x400 is 2.25x on the HDMI screen) */
    CHECK(scaler_got->show(0, 0, 640, 400, 171, 0, 1024, 768) != 0, "640x400: past 2x on HDMI (pipe A)");
    r = scaler_got->show(0, 0, 960, 600, 171, 0, 1024, 768);
    CHECK(r == 0 && sc_on && R(TR(0, PIPESRC)) == (959u << 16 | 599u) && R(TR(1, PIPESRC)) == (959u << 16 | 599u),
          "960x600 on both: %d %08x %08x", r, R(TR(0, PIPESRC)), R(TR(1, PIPESRC)));
    CHECK((R(PF_CTL(1)) & PF_ENABLE) && R(PF_WIN_SZ(1)) == (1024u << 16 | 768u) && (R(PF_CTL(1)) >> 29 & 3) == 1, "panel fitted on pipe B");
    CHECK(DDI_FUNC_EDP_INPUT(R(DDI_FUNC_CTL_EDP)) == 5 && (R(PIPECONF_EDP) & PIPECONF_ENABLE), "eDP still from pipe B");
    scaler_got->show(0, 0, 1366, 768, 0, 0, 1366, 768);
    CHECK(!sc_on && R(TR(1, PIPESRC)) == (1365u << 16 | 767u) && R(PF_CTL(1)) == 0 && R(TR(0, PIPESRC)) == (1365u << 16 | 767u),
          "back: %08x %08x", R(TR(1, PIPESRC)), R(PF_CTL(1)));
    /* Ctrl+Shift+F8's screens: 2; the HDMI screen only blanks the panel
       (its limit no longer counts), the panel only blanks the HDMI screen
       (640x400 on the panel: 1.6x/1.9x, taken) */
    CHECK(sel_n == 2 && sel_fn, "two screens offered: %d", sel_n);
    sel_fn(2);
    CHECK(!(R(DSPCNTR(1)) & DSP_ENABLE) && (R(DSPCNTR(0)) & DSP_ENABLE), "HDMI only: the panel blanked");
    CHECK(scaler_got->show(0, 0, 640, 400, 171, 0, 1024, 768) != 0, "HDMI only: 640x400 still past 2x there");
    CHECK(scaler_got->show(0, 0, 960, 600, 171, 0, 1024, 768) == 0 && sc_on, "HDMI only: 960x600 scaled");
    CHECK(!(R(DSPCNTR(1)) & DSP_ENABLE), "the panel stays blanked while scaled");
    sel_fn(1);
    CHECK((R(DSPCNTR(1)) & DSP_ENABLE) && !(R(DSPCNTR(0)) & DSP_ENABLE), "panel only: the HDMI screen blanked");
    CHECK(scaler_got->show(0, 0, 640, 400, 171, 0, 1024, 768) == 0 && sc_on && R(TR(1, PIPESRC)) == (639u << 16 | 399u),
          "panel only: 640x400 scaled by the card");
    sel_fn(0);
    CHECK((R(DSPCNTR(1)) & DSP_ENABLE) && (R(DSPCNTR(0)) & DSP_ENABLE), "both back");
    scaler_got->show(0, 0, 1366, 768, 0, 0, 1366, 768);
    sel_fn(2);                                                       /* HDMI off with the panel blanked: back on */
    /* off and on again: the panel stays on pipe B, HDMI back on pipe A */
    strcpy(buf, "off"); ctl_fn(VMD_CTL_SET, buf, sizeof buf);
    CHECK(sel_n == 1, "one screen after HDMI off: %d", sel_n);
    CHECK(!lit && (R(DSPCNTR(1)) & DSP_ENABLE) && DDI_FUNC_EDP_INPUT(R(DDI_FUNC_CTL_EDP)) == 5, "off: the panel on pipe B");
    strcpy(buf, "on"); r = ctl_fn(VMD_CTL_SET, buf, sizeof buf);
    CHECK(r == 0 && lit && lpipe == 0 && src_pipe == 1, "on again: HDMI pipe %d, panel %d", lpipe, src_pipe);

    /* Broadwell (HD 5500): the panel on pipe A with IPS, HDMI lit beside it, scaled */
    lit = 0; adopted = 0; lport = lpipe = lpll = -1; lp_saved = 0; sc_on = 0; src_pipe = -1; full_w = 0; show_sel = 0; max_scale = max_scale_b = 300;
    memset(sel_cntr, 0, sizeof sel_cntr);
    gpu_id = 0x16168086; pipe_swap = 0; memset(vports, 0, sizeof vports); make_vbt(); fresh(); pipe_swap = 0; make_chip(); W(LCPLL_CTL, 1u << 26); W(IPS_CTL, IPS_ENABLE); W(PIPEMISC(1), 0x50);
    W(DDI_FUNC_CTL_EDP, DDI_FUNC_ENABLE | (2u << 24));
    CHECK(vmd_module.init(&kapi) == 0 && is_bdw && cdclk == 540000, "Broadwell: %u kHz", cdclk);
    CHECK(lit && lpipe == 1, "lit on pipe %d", lpipe);
    CHECK(R(DDI_BUF_TRANS_LO(1, 9)) == 0x80E79FFF && R(DDI_BUF_TRANS_HI(1, 9)) == 0x001B0002, "level 8 of Broadwell's table: %08x %08x", R(DDI_BUF_TRANS_LO(1, 9)), R(DDI_BUF_TRANS_HI(1, 9)));
    CHECK(R(PF_CTL(lpipe)) == (PF_ENABLE | PF_FILTER_MED_3x3) && !R(PIPEMISC(lpipe)), "fitter without a pipe number, no dithering: %08x", R(PF_CTL(lpipe)));
    if (src_pipe == 0) {
        W(IPS_CTL, IPS_ENABLE); npcode = 0;
        CHECK(scaler_got->show(0, 0, 640, 400, 171, 0, 1024, 768) == 0 && sc_on && npcode == 1 && !pcode[0], "IPS off by the mailbox (%d)", npcode);
        CHECK(DDI_FUNC_EDP_INPUT(R(DDI_FUNC_CTL_EDP)) == 0 && R(PF_CTL(0)) == (PF_ENABLE | PF_FILTER_MED_3x3), "the panel's path as it was");
        CHECK(scaler_got->show(0, 0, 1366, 768, 0, 0, 1366, 768) == 0 && npcode == 2 && pcode[1] == (IPS_ENABLE | IPS_PCODE_CONTROL), "and on again");
    } else CHECK(0, "the panel on pipe A");
    /* its resolution: the framebuffer through a table of 64-bit entries, 8 MB into BAR 0 */
    make_edid(); memset(gtt, 0, sizeof gtt); W(0x6F000, 1365u | 1525u << 16); W(0x6F00C, 767u | 789u << 16); W(IPS_CTL, IPS_ENABLE); npcode = 0;
    CHECK(moder_got->set(1920, 1080, 60) == 0 && screen.w == 1920 && big, "Broadwell: 1080p");
    {   uint32_t at = BIG_GTT >> 12, pages = big_len >> 12, touched = 0; int ok = pages >= 1920 * 1080 / 1024;
        for (uint32_t i = 0; i < pages; i++) if (gtt8[at + i] != (((uint64_t)(uintptr_t)big + i * 4096) | 0x1B)) ok = 0;
        for (uint32_t i = 0; i < sizeof gtt / 4; i++) touched |= gtt[i];
        CHECK(ok && !gtt8[at - 1] && !gtt8[at + pages] && !touched, "its table, and nothing where Haswell's is"); }
    CHECK(R(PF_CTL(0)) == (PF_ENABLE | PF_FILTER_MED_3x3) && DDI_FUNC_EDP_INPUT(R(DDI_FUNC_CTL_EDP)) == 0 && npcode >= 1 && !pcode[0], "the panel: fitter, path, IPS off");
    CHECK(moder_got->set(0, 0, 0) == 0 && screen.w == 1366, "and back");
    static const uint32_t clk[4] = { 450000, 540000, 337500, 675000 };
    for (uint32_t i = 0; i < 4; i++) { W(LCPLL_CTL, i << 26); CHECK(read_cdclk() == clk[i], "clock %u", i); }
    static const uint32_t not[] = { 0x19168086, 0x01668086, 0x16008086, 0x22B08086 };
    for (int i = 0; i < 4; i++) { gpu_id = not[i]; CHECK(vmd_module.init(&kapi) == VMD_ERR_NODEV, "%08x isn't ours", not[i]); }

    test_res();
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
