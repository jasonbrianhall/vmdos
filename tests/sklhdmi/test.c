/* Host test for modules/sklhdmi: the module's own source on a fake register
   file, with double-buffered planes and scalers as the chip's: what is
   written shows only after the arming write (PLANE_SURF, PS_WIN_SZ).
     make -C tests/sklhdmi (gcc -m32: needs gcc-multilib) */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>
#include "vmdlib.h"

static uint8_t regs[2 << 20], live[2 << 20];
static uint32_t pci_id = 0x59168086;                /* UHD 620-class Kaby Lake */
static struct vmd_screen scr = { 0xC0000000u, 1920, 1080, 7680, 32, 16, 8, 0 };
static char last_why[80];
static int nw, straddle;
static uint32_t dsl, frame;
/* an HDMI port with its PLL (VMMOD sklhdmi modes): the order of things, and a monitor on DDC */
static int no_lock, no_start, order, starts, nblk;  /* order: steps out of turn */
static uint8_t mon[256];
static uint32_t ddc_off, ddc_left; static int ddc_nak, ddc_pin = 5, isa = 0xA143;
static uint8_t before[2 << 20];
static uint32_t started[8][5];                      /* each pipe start: HTOTAL, VTOTAL, PIPESRC, CFGCR1, CFGCR2 */

static void k_log(const char *f, ...) { va_list ap; va_start(ap, f); vprintf(f, ap); va_end(ap); }
static void k_logv(const char *f, __builtin_va_list ap) { vprintf(f, ap); }
static void k_udelay(uint32_t us) { dsl += us / 10 * 2; if (dsl >= 1125) { dsl -= 1125; frame++; } }
static uint32_t k_pci_read(const struct vmd_pci *d, int off)
{ if (d->dev == 0x1F) return (uint32_t)isa << 16 | 0x8086; return off == 0 ? pci_id : off == 0x18 ? 0xC000000Cu : 0; }
static volatile void *k_map_bar(const struct vmd_pci *d, int b, uint32_t l) { (void)d; (void)b; (void)l; return regs; }
static int (*ctl_fn)(int, void *, unsigned);
static int k_set_control(int (*fn)(int, void *, unsigned)) { ctl_fn = fn; return 0; }
static const struct vmd_scaler *sc_got;
static int k_scaler(const struct vmd_scaler *s) { if (sc_got) sc_got->show(0, 0, scr.w, scr.h, 0, 0, scr.w, scr.h); sc_got = s; return 0; }
static int no_screen, no_back;                      /* vmdos can't draw there; the monitor's modes all fail (3: the firmware's too) */
static int k_screen(struct vmd_screen *now, const struct vmd_screen *to) { if (now) *now = scr; if (to) { if (no_screen) return -1; scr = *to; } return 0; }
static const struct vmd_modes *moder_got;
static int k_modes(const struct vmd_modes *m) { moder_got = m; return 0; }
static void k_why(const char *w) { if (strlen(w) > 32) { printf("FAIL: too long for the note: %s\n", w); exit(1); } snprintf(last_why, sizeof last_why, "%s", w); }
static volatile uint32_t tk;
static struct vmd_kapi kapi = { .size = sizeof(struct vmd_kapi), .abi = VMD_ABI, .log = k_log, .logv = k_logv, .udelay = k_udelay,
    .ticks = &tk, .pci_read = k_pci_read, .map_bar = k_map_bar, .set_control = k_set_control, .video_scaler = k_scaler,
    .video_screen = k_screen, .scaler_why = k_why, .video_modes = k_modes };
const struct vmd_kapi *K;
int vmdlib_init(const struct vmd_kapi *k, uint32_t h) { (void)h; K = k; return 0; }
void vmdlib_exit(void) {}

static uint32_t R(uint32_t r) { return *(uint32_t *)(regs + r); }
static void W(uint32_t r, uint32_t v) { *(uint32_t *)(regs + r) = v; }
static uint32_t L(uint32_t r) { return *(uint32_t *)(live + r); }
uint32_t test_rd(uint32_t r);
void test_wr(uint32_t r, uint32_t v);
#include "sklhdmi/sklhdmi.c"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
uint32_t test_rd(uint32_t r)
{
    if (r == PIPEDSL(0) || r == PIPEDSL(1) || r == PIPEDSL(2)) return dsl;
    if (r == PIPE_FRMCOUNT(0) || r == PIPE_FRMCOUNT(1) || r == PIPE_FRMCOUNT(2)) return frame;
    if (r == GMBUS2) return ddc_nak ? GMBUS_SATOER : GMBUS_HW_RDY | GMBUS_HW_WAIT_PHASE;
    if (r == GMBUS3) { uint32_t v = 0; for (int i = 0; i < 4 && ddc_left; i++, ddc_left--) v |= (uint32_t)mon[ddc_off++ & 255] << 8 * i; return v; }
    return R(r);
}
/* the port's rules: PLL settings only with it off, off only with the port's clock off, that only with the port off ... */
#define RULE(c) do { if (!(c)) { order++; printf("out of turn, line %d: %08x = %08x\n", __LINE__, r, v); } } while (0)
#define PIPE_ON(p) (R(PIPECONF(p)) & PIPECONF_ENABLE)
static void port_rules(uint32_t r, uint32_t v)
{
    uint32_t old = R(r);
    int p = 1, port = 1;                            /* port B on pipe B with DPLL 1 */
    if (!(R(DDI_FUNC_CTL(1)) & DDI_FUNC_ENABLE) && !started[0][0]) return;
    if (r == PIPECONF(p) && (old ^ v) & PIPECONF_ENABLE) {
        RULE(!(R(PLANE_CTL(p)) & PLANE_ENABLE));
        if (v & PIPECONF_ENABLE) {
            RULE((R(DDI_FUNC_CTL(p)) & DDI_FUNC_ENABLE) && R(TRANS_CLK_SEL(p)) && !(R(DPLL_CTRL2) & CTRL2_CLK_OFF(port)) && (R(DPLL_STATUS) & DPLL_LOCK(1)));
            uint32_t *s = started[starts++ & 7];
            s[0] = R(HTOTAL(p)); s[1] = R(VTOTAL(p)); s[2] = R(PIPESRC(p)); s[3] = R(DPLL_CFGCR1(0)); s[4] = R(DPLL_CFGCR2(0));
        }
    }
    if ((r >= HTOTAL(p) && r <= HTOTAL(p) + 20) || r == PIPESRC(p) || r == TRANS_CLK_SEL(p)) RULE(!PIPE_ON(p));
    if (r == DDI_BUF_CTL(port) && !(v & DDI_BUF_ENABLE)) RULE(!PIPE_ON(p) && !(R(DDI_FUNC_CTL(p)) & DDI_FUNC_ENABLE));
    if (r == DPLL_CTRL2 && v & CTRL2_CLK_OFF(port)) RULE(!(R(DDI_BUF_CTL(port)) & DDI_BUF_ENABLE));
    if (r == LCPLL2_CTL && !(v & PLL_ENABLE)) RULE(R(DPLL_CTRL2) & CTRL2_CLK_OFF(port));
    if (r == DPLL_CFGCR1(0) || r == DPLL_CFGCR2(0)) RULE(!(R(LCPLL2_CTL) & PLL_ENABLE));
}
void test_wr(uint32_t r, uint32_t v)
{
    nw++;
    if (r == DE_PIPE_IIR(0) || r == DE_PIPE_IIR(1) || r == DE_PIPE_IIR(2)) { W(r, R(r) & ~v); return; }   /* write 1 to clear */
    port_rules(r, v);
    for (int p = 0; p < 3; p++) if (r == PIPECONF(p)) v = v & PIPECONF_ENABLE && !(no_start && R(PIPESRC(p)) != (1919u << 16 | 1079)) && no_back != 3 ? v | PIPECONF_ACTIVE : v & ~PIPECONF_ACTIVE;
    if (r == DDI_BUF_CTL(1)) v = v & DDI_BUF_ENABLE ? v & ~DDI_BUF_IDLE : v | DDI_BUF_IDLE;
    if (r == LCPLL2_CTL) W(DPLL_STATUS, v & PLL_ENABLE && !(no_lock && R(DPLL_CFGCR2(0)) != *(uint32_t *)(before + DPLL_CFGCR2(0))) ? DPLL_LOCK(1) : 0);
    if (r == GMBUS1 && v & GMBUS_SW_RDY && !(v & GMBUS_CYCLE_STOP)) {
        ddc_nak = (int)R(GMBUS0) != ddc_pin || (int)(v >> 8 & 0xFF) >= 128 * nblk; ddc_off = v >> 8 & 0xFF; ddc_left = v >> 16 & 0x1FF;
        CHECK((v & 0xFF) == 0xA1 && ddc_left == 128);
    }
    if (r == GMBUS1 && v & GMBUS_SW_CLR_INT) ddc_nak = 0;
    W(r, v);
    for (int p = 0; p < 3; p++) {
        if (r == PLANE_SURF(p)) { memcpy(live + PLANE_CTL(p), regs + PLANE_CTL(p), 0x40); if (dsl >= 1080) straddle++; }
        for (int i = 0; i < 2; i++) if (r == PS_WIN_SZ(p, i)) { memcpy(live + PS_PWR_GATE(p, i), regs + PS_PWR_GATE(p, i), 0x40); if (dsl >= 1080) straddle++; }
    }
}

static void light(int p, int edp)
{
    if (edp) { W(DDI_FUNC_CTL_EDP, DDI_FUNC_ENABLE | 2u << 24); W(PIPECONF_EDP, 3u << 30); W(VTOTAL_EDP, 1124u << 16 | 1079); }
    else { W(DDI_FUNC_CTL(p), DDI_FUNC_ENABLE | 1u << 28); W(PIPECONF(p), 3u << 30); W(VTOTAL(p), 1124u << 16 | 1079); }
    W(PIPESRC(p), 1919u << 16 | 1079);
    W(PLANE_CTL(p), PLANE_ENABLE | 4u << 24); W(PLANE_STRIDE(p), 120); W(PLANE_SIZE(p), 1079u << 16 | 1919);
    W(DE_PIPE_IMR(p), ~0u);
}
static void reset(void)
{
    memset(regs, 0, sizeof regs); memset(live, 0, sizeof live); memset(sc, 0, sizeof sc);
    disabled = want_dyn = 0; max_scale = 800; sc_got = 0; frame = 0; dsl = 1100; straddle = 0; nw = 0; last_why[0] = 0;
    W(PWR_WELL_CTL2, 0xF0000000u);
    want_modes = modes_failed = ask_anew = 0; mp = mcur = -1; no_lock = no_start = order = starts = ddc_nak = 0; memset(started, 0, sizeof started);
    ddc_pin = 5; isa = 0xA143; mbase = -1; dark = busy = no_screen = no_back = 0; scr.w = 1920; scr.h = 1080;
}
/* port B on pipe B, 1080p60 from DPLL 1, HDMI mode with an AVI InfoFrame; a monitor with
   800x600, 1024x768 (established), 1280x1024 (standard), 720p and 1080p */
static void hdmi(void)
{
    light(1, 0);
    W(HTOTAL(1), 2199u << 16 | 1919); W(HTOTAL(1) + 4, 2199u << 16 | 1919); W(HTOTAL(1) + 8, 2051u << 16 | 2007);
    W(VTOTAL(1), 1124u << 16 | 1079); W(HTOTAL(1) + 16, 1124u << 16 | 1079); W(HTOTAL(1) + 20, 1088u << 16 | 1083);
    W(DDI_FUNC_CTL(1), DDI_FUNC_ENABLE | 1u << 28 | 3u << 16); W(TRANS_CLK_SEL(1), 2u << 29); W(PIPE_WM_LINETIME(1), 119);
    W(LCPLL2_CTL, PLL_ENABLE); W(DPLL_STATUS, DPLL_LOCK(1)); W(DPLL_CTRL1, CTRL1_HDMI(1) | 1u << 6); W(DPLL_CTRL2, 1u << 3 | 1u << 4 | 0x1Du << 15);
    uint32_t c1, c2; CHECK(!pll_calc(148500, &c1, &c2)); W(DPLL_CFGCR1(0), c1); W(DPLL_CFGCR2(0), c2);
    W(DDI_BUF_CTL(1), DDI_BUF_ENABLE | 0x08000000);
    static const uint8_t avi[32] = { 0x82, 2, 13, 0, 0, 0x10, 0x28, 0x08, 16 };
    memcpy(regs + DIP_AVI_DATA(1, 0), avi, 32); W(DIP_CTL(1), DIP_AVI);
    memset(mon, 0, sizeof mon); nblk = 2;
    memcpy(mon, "\x00\xFF\xFF\xFF\xFF\xFF\xFF\x00", 8);
    mon[35] = 0x21; mon[36] = 0x08; memset(mon + 38, 1, 16); mon[38] = 0x81; mon[39] = 0x80;
    memcpy(mon + 54, "\x02\x3A\x80\x18\x71\x38\x2D\x40\x58\x2C\x45\0\0\0\0\0\0\x1E", 18); mon[126] = 1;
    memcpy(mon + 128, "\x02\x03\x07\0\x42\x90\x04", 7);
    for (int b = 0; b < 2; b++) { uint8_t s = 0; for (int i = 0; i < 127; i++) s += mon[128 * b + i]; mon[128 * b + 127] = (uint8_t)-s; }
}
static void same_as_before(int line)                /* but for what isn't a setting: DDC, chicken bits aside */
{
    for (uint32_t r = 0; r < sizeof regs; r += 4) if ((r < GMBUS0 || r > GMBUS5) && R(r) != *(uint32_t *)(before + r)) { fails++; printf("FAIL line %d: %05x was %08x, is %08x\n", line, r, *(uint32_t *)(before + r), R(r)); }
}
static const char *listing(void)                    /* "*1920x1080@60! ...": * now, ! the monitor's own */
{
    static char b[1024]; struct vmd_mode v[32]; int n = moder_got->list(v, 32), k = 0;
    b[0] = 0;
    for (int i = 0; i < n; i++) k += sprintf(b + k, "%s%s%ux%u@%u%s", i ? " " : "", v[i].flags & 1 ? "*" : "", v[i].w, v[i].h, v[i].hz, v[i].flags & 2 ? "!" : "");
    return b;
}
#define NEAR(k, khz) (pll_khz(started[k][3], started[k][4]) + 2 >= (khz) && pll_khz(started[k][3], started[k][4]) <= (khz) + 2)
#define SRC(w, h) (((w) - 1u) << 16 | ((h) - 1u))
#define SHOW(w, h, x, y, dw, dh) sc_got->show(0, 0, w, h, x, y, dw, dh)
#define NORMAL() SHOW(1920, 1080, 0, 0, 1920, 1080)

int main(void)
{
    char buf[2048];
    /* the panel on pipe A */
    reset(); light(0, 1);
    CHECK(vmd_module.init(&kapi) == 0 && sc_got && ctl_fn);
    CHECK(nw == 0);                                              /* loading changes nothing */
    memcpy(before, regs, sizeof regs);
    CHECK(SHOW(640, 400, 240, 0, 1440, 1080) == 0);
    CHECK(L(PLANE_SIZE(0)) == (399u << 16 | 639) && L(PLANE_POS(0)) == 0);
    CHECK(L(PS_CTRL(0, 0)) == (PS_SCALER_EN | PS_MODE_HQ | PS_PLANE_SEL_1));
    CHECK(L(PS_WIN_POS(0, 0)) == 240u << 16 && L(PS_WIN_SZ(0, 0)) == (1440u << 16 | 1080));
    CHECK(R(0x68188) == 0x2000 && R(0x68194) == 0x2000 && !R(0x68160));   /* phases, power gate: Linux's addresses */
    CHECK(R(PIPESRC(0)) == (1919u << 16 | 1079) && R(PIPECONF_EDP) == 3u << 30);   /* the pipe untouched */
    CHECK(SHOW(640, 480, 240, 0, 1440, 1080) == 0 && L(PLANE_SIZE(0)) == (479u << 16 | 639));   /* a mode change */
    W(DE_PIPE_IIR(0), PIPE_UNDERRUN);
    ctl_fn(VMD_CTL_STATUS, buf, sizeof buf); CHECK(strstr(buf, "UNDERRUNS") && strstr(buf, "eDP") && strstr(buf, "in use"));
    CHECK(NORMAL() == 0);
    CHECK(!memcmp(before, regs, sizeof regs));                   /* every register as it was */
    CHECK(straddle == 0);

    /* refusals write nothing */
    nw = 0;
    CHECK(SHOW(200, 100, 0, 0, 1920, 1080) && !strcmp(last_why, "past maxscale"));
    CHECK(SHOW(640, 400, 600, 0, 1440, 1080));                   /* off the screen */
    W(PLANE_CTL(0), PLANE_ENABLE | 4u << 24 | 1u << 10); CHECK(SHOW(640, 400, 240, 0, 1440, 1080)); W(PLANE_CTL(0), PLANE_ENABLE | 4u << 24);
    W(DPFC_CONTROL, DPFC_EN); CHECK(SHOW(640, 400, 240, 0, 1440, 1080)); W(DPFC_CONTROL, 0);
    scr.phys = 0xE0000000u; CHECK(SHOW(640, 400, 240, 0, 1440, 1080)); scr.phys = 0xC0000000u;   /* another card's screen */
    CHECK(nw == 0);

    /* the firmware's fitter in scaler 1, in HQ: ours is the second, both plain */
    reset(); light(0, 1); W(PS_CTRL(0, 0), PS_SCALER_EN | PS_MODE_HQ); W(PS_WIN_SZ(0, 0), 2560u << 16 | 1440);
    vmd_module.init(&kapi); memcpy(before, regs, sizeof regs);
    CHECK(SHOW(640, 480, 240, 0, 1440, 1080) == 0);
    CHECK(L(PS_CTRL(0, 0)) == PS_SCALER_EN && L(PS_CTRL(0, 1)) == (PS_SCALER_EN | PS_PLANE_SEL_1));
    CHECK(NORMAL() == 0 && !memcmp(before, regs, sizeof regs) && L(PS_CTRL(0, 0)) == (PS_SCALER_EN | PS_MODE_HQ));

    /* panel and monitor cloned; pipe C has one scaler */
    reset(); light(0, 1); light(2, 0);
    vmd_module.init(&kapi); memcpy(before, regs, sizeof regs);
    CHECK(SHOW(640, 480, 240, 0, 1440, 1080) == 0);
    CHECK(L(PS_CTRL(0, 0)) & PS_MODE_HQ); CHECK(L(PS_CTRL(2, 0)) == (PS_SCALER_EN | PS_PLANE_SEL_1));
    CHECK(NORMAL() == 0 && !memcmp(before, regs, sizeof regs));
    W(PS_CTRL(2, 0), PS_SCALER_EN); nw = 0;
    CHECK(SHOW(640, 480, 240, 0, 1440, 1080) && nw == 0);        /* one can't: neither is */

    /* the commands */
    reset(); light(1, 0); vmd_module.init(&kapi);
    strcpy(buf, "ON DYN MAXSCALE=300"); CHECK(ctl_fn(VMD_CTL_SET, buf, sizeof buf) == 0 && want_dyn && max_scale == 300);
    CHECK(SHOW(640, 480, 240, 0, 1440, 1080) == 0 && L(PS_CTRL(1, 0)) == (PS_SCALER_EN | PS_PLANE_SEL_1));
    strcpy(buf, "off"); CHECK(ctl_fn(VMD_CTL_SET, buf, sizeof buf) == 0 && !sc[1].on && SHOW(640, 480, 240, 0, 1440, 1080));
    strcpy(buf, "regs"); CHECK(ctl_fn(VMD_CTL_SET, buf, sizeof buf) == 0 && strstr(buf, "pipe B"));
    nw = 0; strcpy(buf, "report"); CHECK(ctl_fn(VMD_CTL_SET, buf, sizeof buf) == 0 && nw == 0);
    /* ---- the port's own modes */
    reset(); hdmi(); vmd_module.init(&kapi); memcpy(before, regs, sizeof regs); nw = 0;
    CHECK(SHOW(640, 480, 240, 0, 1440, 1080) == 0 && starts == 0 && NORMAL() == 0);     /* not asked for: the scaler only */
    strcpy(buf, "MODES"); CHECK(ctl_fn(VMD_CTL_SET, buf, sizeof buf) == 0 && want_modes);
    CHECK(SHOW(640, 480, 240, 0, 1440, 1080) == 0 && starts == 1 && order == 0);        /* one it has: no scaler */
    CHECK(started[0][0] == (799u << 16 | 639) && started[0][1] == (524u << 16 | 479) && started[0][2] == (639u << 16 | 479));
    CHECK(pll_khz(started[0][3], started[0][4]) >= 25174 && pll_khz(started[0][3], started[0][4]) <= 25176);
    CHECK(L(PLANE_SIZE(1)) == (479u << 16 | 639) && (L(PLANE_CTL(1)) & PLANE_ENABLE) && !L(PS_CTRL(1, 0)));
    CHECK((R(DDI_FUNC_CTL(1)) & 0xF0030000u) == (DDI_FUNC_ENABLE | 1u << 28) && R(PIPE_WM_LINETIME(1)) == 255);  /* -, - */
    { uint8_t f[32], x = 0; memcpy(f, regs + DIP_AVI_DATA(1, 0), 32); for (int i = 0; i < 32; i++) x += f[i]; CHECK(!x && f[8] == 1 && f[6] == 0x18 && f[7] == 8); }
    CHECK(SHOW(640, 400, 240, 0, 1440, 1080) == 0 && starts == 1);                      /* the nearest is that one: stays, scaled */
    CHECK(L(PS_CTRL(1, 0)) & PS_SCALER_EN && L(PS_WIN_SZ(1, 0)) == (640u << 16 | 480) && !L(PS_WIN_POS(1, 0)) && L(PLANE_SIZE(1)) == (399u << 16 | 639));
    CHECK(SHOW(800, 600, 240, 0, 1440, 1080) == 0 && started[1][2] == (799u << 16 | 599) && !L(PS_CTRL(1, 0)));
    CHECK(SHOW(1024, 768, 240, 0, 1440, 1080) == 0 && started[2][2] == (1023u << 16 | 767) && SHOW(1280, 1024, 240, 0, 1440, 1080) == 0 && started[3][2] == (1279u << 16 | 1023) && !L(PS_CTRL(1, 0)));
    CHECK(SHOW(848, 480, 0, 0, 1920, 1080) == 0 && started[4][2] == (1023u << 16 | 767));
    ctl_fn(VMD_CTL_STATUS, buf, sizeof buf); CHECK(strstr(buf, "one of its own"));
    CHECK(SHOW(1600, 1000, 160, 0, 1600, 1080) == 0 && started[5][2] == (1919u << 16 | 1079) && (L(PS_CTRL(1, 0)) & PS_SCALER_EN) && mcur < 0);   /* nothing holds it: the firmware's, scaled */
    CHECK(NORMAL() == 0 && order == 0); same_as_before(__LINE__);
    CHECK(SHOW(640, 480, 240, 0, 1440, 1080) == 0 && mcur >= 0);
    strcpy(buf, "modes off"); CHECK(ctl_fn(VMD_CTL_SET, buf, sizeof buf) == 0 && mcur < 0); same_as_before(__LINE__);
    CHECK(SHOW(640, 480, 240, 0, 1440, 1080) == 0 && mcur < 0 && (L(PS_CTRL(1, 0)) & PS_SCALER_EN));
    /* it goes wrong: the firmware's mode back, the scaler instead, and not again until asked */
    for (int k = 0; k < 2; k++) {
        reset(); hdmi(); vmd_module.init(&kapi); memcpy(before, regs, sizeof regs); want_modes = 1; no_start = k == 0;
        if (k) no_lock = 1;
        CHECK(SHOW(640, 480, 240, 0, 1440, 1080) == 0 && modes_failed && mcur < 0 && starts == 2 - k && order == 0 && R(PIPESRC(1)) == (1919u << 16 | 1079) && (L(PS_CTRL(1, 0)) & PS_SCALER_EN));
        CHECK(SHOW(800, 600, 240, 0, 1440, 1080) == 0 && starts == 2 - k);
        NORMAL(); same_as_before(__LINE__);
        no_start = no_lock = 0; strcpy(buf, "modes"); ctl_fn(VMD_CTL_SET, buf, sizeof buf);
        CHECK(SHOW(800, 600, 240, 0, 1440, 1080) == 0 && starts == 3 - k && mcur >= 0);
    }
    /* ports it leaves alone: DisplayPort, HDMI 2.0 rates, deep color, a shared PLL, no EDID */
    for (int k = 0; k < 5; k++) {
        reset(); hdmi(); vmd_module.init(&kapi); want_modes = 1;
        if (k == 0) W(DDI_FUNC_CTL(1), DDI_FUNC_ENABLE | 1u << 28 | 2u << 24);
        if (k == 1) W(DDI_FUNC_CTL(1), R(DDI_FUNC_CTL(1)) | 0x81);
        if (k == 2) W(DDI_FUNC_CTL(1), R(DDI_FUNC_CTL(1)) | 1u << 20);
        if (k == 3) { W(DPLL_CTRL2, (R(DPLL_CTRL2) & ~CTRL2_CLK_OFF(2)) | 1u << 7); W(DDI_BUF_CTL(2), DDI_BUF_ENABLE); }
        if (k == 4) nblk = 0;
        CHECK(SHOW(640, 480, 240, 0, 1440, 1080) == 0 && starts == 0 && modes_failed && (L(PS_CTRL(1, 0)) & PS_SCALER_EN));
    }
    /* ---- the resolution: the monitor's mode is vmdos's size, no scaler */
    reset(); hdmi(); mon[35] |= 0x80; mon[127] -= 0x80;               /* 720x400 at 70 too */
    vmd_module.init(&kapi); memcpy(before, regs, sizeof regs); nw = 0;
    CHECK(moder_got && !strcmp(listing(), "*1920x1080@60! 1280x720@60 640x480@60 800x600@60 1024x768@60 1280x1024@60 720x400@70") && starts == 0);
    CHECK(moder_got->set(0, 0, 0) == 0 && moder_got->set(1920, 1080, 60) == 0 && starts == 0);       /* it is that */
    CHECK(moder_got->set(1024, 768, 60) == 0 && starts == 1 && order == 0 && scr.w == 1024 && scr.h == 768 && scr.pitch == 7680 && scr.phys == 0xC0000000u);
    CHECK(started[0][0] == (1343u << 16 | 1023) && started[0][1] == (805u << 16 | 767) && started[0][2] == SRC(1024, 768) && NEAR(0, 65000));
    CHECK(L(PLANE_SIZE(1)) == (767u << 16 | 1023) && (L(PLANE_CTL(1)) & PLANE_ENABLE) && !L(PS_CTRL(1, 0)) && !busy);
    CHECK(strstr(listing(), "*1024x768@60") && strstr(listing(), " 1920x1080@60!") == 0 && strstr(listing(), "1920x1080@60!"));
    CHECK(moder_got->set(720, 400, 0) == 0 && started[1][2] == SRC(720, 400) && NEAR(1, 28320) && strstr(listing(), "*720x400@70"));
    CHECK(!(R(DDI_FUNC_CTL(1)) & DDI_FUNC_PHSYNC) && (R(DDI_FUNC_CTL(1)) & DDI_FUNC_PVSYNC));
    CHECK(moder_got->set(1600, 1200, 60) && moder_got->set(1280, 720, 50) && starts == 2);            /* not the monitor's */
    /* scale=gpu in it: scaled in that size, and back to it */
    CHECK(moder_got->set(1024, 768, 60) == 0 && starts == 3);
    CHECK(SHOW(640, 480, 0, 0, 1024, 768) == 0 && starts == 3 && (L(PS_CTRL(1, 0)) & PS_SCALER_EN) && L(PLANE_SIZE(1)) == (479u << 16 | 639));
    CHECK(SHOW(1024, 768, 0, 0, 1024, 768) == 0 && L(PLANE_SIZE(1)) == (767u << 16 | 1023) && !(L(PS_CTRL(1, 0)) & PS_SCALER_EN));
    strcpy(buf, "modes"); CHECK(ctl_fn(VMD_CTL_SET, buf, sizeof buf) == 0);                          /* with "modes" too */
    CHECK(SHOW(640, 480, 0, 0, 1024, 768) == 0 && starts == 4 && R(PIPESRC(1)) == SRC(640, 480));
    CHECK(SHOW(1024, 768, 0, 0, 1024, 768) == 0 && starts == 5 && R(PIPESRC(1)) == SRC(1024, 768) && L(PLANE_SIZE(1)) == (767u << 16 | 1023));
    CHECK(SHOW(640, 480, 0, 0, 1024, 768) == 0 && moder_got->set(800, 600, 60) == 0 && scr.w == 800 && R(PIPESRC(1)) == SRC(800, 600) && L(PLANE_SIZE(1)) == (599u << 16 | 799));   /* changed while scaled */
    CHECK(moder_got->set(0, 0, 0) == 0 && scr.w == 1920 && scr.h == 1080 && order == 0 && strstr(listing(), "*1920x1080@60!")); same_as_before(__LINE__);
    /* the command */
    strcpy(buf, "RES"); CHECK(ctl_fn(VMD_CTL_SET, buf, sizeof buf) == 0 && strstr(buf, "*1920x1080@60"));
    strcpy(buf, "RES 1280X720@60"); CHECK(ctl_fn(VMD_CTL_SET, buf, sizeof buf) == 0 && scr.w == 1280 && scr.h == 720);
    strcpy(buf, "res 0"); CHECK(ctl_fn(VMD_CTL_SET, buf, sizeof buf) == 0 && scr.w == 1920); same_as_before(__LINE__);
    strcpy(buf, "res 1x1"); CHECK(ctl_fn(VMD_CTL_SET, buf, sizeof buf) == 1 && scr.w == 1920);
    /* it goes wrong: vmdos can't draw there (nothing touched); no start; no lock; not from another mode either; nothing works, then does */
    starts = 0; no_screen = 1; CHECK(moder_got->set(800, 600, 60) && starts == 0 && !busy); no_screen = 0; same_as_before(__LINE__);
    no_start = 1; CHECK(moder_got->set(800, 600, 60) && scr.w == 1920 && !busy && !dark); no_start = 0; same_as_before(__LINE__);
    no_lock = 1; CHECK(moder_got->set(800, 600, 60) && scr.w == 1920 && !dark); no_lock = 0; same_as_before(__LINE__);
    CHECK(moder_got->set(1024, 768, 60) == 0); no_start = 1;
    CHECK(moder_got->set(800, 600, 60) && scr.w == 1920 && scr.h == 1080 && !dark && mbase < 0); no_start = 0; same_as_before(__LINE__);
    no_back = 3; CHECK(moder_got->set(800, 600, 60) && dark && scr.w == 1920 && !strstr(listing(), "*"));
    no_back = 0; CHECK(moder_got->set(0, 0, 0) == 0 && !dark && scr.w == 1920); same_as_before(__LINE__);
    CHECK(order == 0);
    /* none to offer: the panel, DisplayPort, two screens, compression, another card's screen */
    reset(); light(0, 1); vmd_module.init(&kapi); nw = 0; CHECK(!*listing() && moder_got->set(800, 600, 60) && nw == 0);
    reset(); hdmi(); W(DDI_FUNC_CTL(1), DDI_FUNC_ENABLE | 1u << 28 | 2u << 24); vmd_module.init(&kapi); nw = 0; CHECK(!*listing() && !modes_failed && nw == 0);
    reset(); hdmi(); light(0, 1); vmd_module.init(&kapi); CHECK(!*listing());
    reset(); hdmi(); W(DPFC_CONTROL, DPFC_EN); vmd_module.init(&kapi); CHECK(!*listing());
    reset(); hdmi(); vmd_module.init(&kapi); scr.phys = 0xE0000000u; CHECK(!*listing()); scr.phys = 0xC0000000u;
    /* the 300 series' DDC pins; and a board wired its own way */
    reset(); hdmi(); isa = 0xA30D; ddc_pin = 1; vmd_module.init(&kapi); want_modes = 1; CHECK(SHOW(800, 600, 240, 0, 1440, 1080) == 0 && starts == 1);
    reset(); hdmi(); ddc_pin = 6; vmd_module.init(&kapi); want_modes = 1; CHECK(SHOW(800, 600, 240, 0, 1440, 1080) == 0 && starts == 1);
    reset();
    /* not Gen9: Haswell, Apollo Lake, Gemini Lake, Ice Lake */
    static const uint32_t no[] = { 0x0A168086, 0x5A858086, 0x31858086, 0x8A528086, 0x59161002 };
    for (int i = 0; i < 5; i++) { pci_id = no[i]; CHECK(vmd_module.init(&kapi) == VMD_ERR_NODEV); }
    printf("sklhdmi: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
