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

static void k_log(const char *f, ...) { va_list ap; va_start(ap, f); vprintf(f, ap); va_end(ap); }
static void k_logv(const char *f, __builtin_va_list ap) { vprintf(f, ap); }
static void k_udelay(uint32_t us) { dsl += us / 10 * 2; if (dsl >= 1125) { dsl -= 1125; frame++; } }
static uint32_t k_pci_read(const struct vmd_pci *d, int off)
{ (void)d; return off == 0 ? pci_id : off == 0x18 ? 0xC000000Cu : 0; }
static volatile void *k_map_bar(const struct vmd_pci *d, int b, uint32_t l) { (void)d; (void)b; (void)l; return regs; }
static int (*ctl_fn)(int, void *, unsigned);
static int k_set_control(int (*fn)(int, void *, unsigned)) { ctl_fn = fn; return 0; }
static const struct vmd_scaler *sc_got;
static int k_scaler(const struct vmd_scaler *s) { if (sc_got) sc_got->show(0, 0, scr.w, scr.h, 0, 0, scr.w, scr.h); sc_got = s; return 0; }
static int k_screen(struct vmd_screen *now, const struct vmd_screen *to) { (void)to; if (now) *now = scr; return 0; }
static void k_why(const char *w) { if (strlen(w) > 32) { printf("FAIL: too long for the note: %s\n", w); exit(1); } snprintf(last_why, sizeof last_why, "%s", w); }
static volatile uint32_t tk;
static struct vmd_kapi kapi = { .size = sizeof(struct vmd_kapi), .abi = VMD_ABI, .log = k_log, .logv = k_logv, .udelay = k_udelay,
    .ticks = &tk, .pci_read = k_pci_read, .map_bar = k_map_bar, .set_control = k_set_control, .video_scaler = k_scaler,
    .video_screen = k_screen, .scaler_why = k_why };
const struct vmd_kapi *K;
int vmdlib_init(const struct vmd_kapi *k, uint32_t h) { (void)h; K = k; return 0; }
void vmdlib_exit(void) {}

static uint32_t R(uint32_t r) { return *(uint32_t *)(regs + r); }
static void W(uint32_t r, uint32_t v) { *(uint32_t *)(regs + r) = v; }
static uint32_t L(uint32_t r) { return *(uint32_t *)(live + r); }
uint32_t test_rd(uint32_t r);
void test_wr(uint32_t r, uint32_t v);
#include "sklhdmi/sklhdmi.c"

uint32_t test_rd(uint32_t r)
{
    if (r == PIPEDSL(0) || r == PIPEDSL(1) || r == PIPEDSL(2)) return dsl;
    if (r == PIPE_FRMCOUNT(0) || r == PIPE_FRMCOUNT(1) || r == PIPE_FRMCOUNT(2)) return frame;
    return R(r);
}
void test_wr(uint32_t r, uint32_t v)
{
    nw++;
    if (r == DE_PIPE_IIR(0) || r == DE_PIPE_IIR(1) || r == DE_PIPE_IIR(2)) { W(r, R(r) & ~v); return; }   /* write 1 to clear */
    W(r, v);
    for (int p = 0; p < 3; p++) {
        if (r == PLANE_SURF(p)) { memcpy(live + PLANE_CTL(p), regs + PLANE_CTL(p), 0x40); if (dsl >= 1080) straddle++; }
        for (int i = 0; i < 2; i++) if (r == PS_WIN_SZ(p, i)) { memcpy(live + PS_PWR_GATE(p, i), regs + PS_PWR_GATE(p, i), 0x40); if (dsl >= 1080) straddle++; }
    }
}
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static void light(int p, int edp)
{
    if (edp) { W(DDI_FUNC_CTL_EDP, DDI_FUNC_ENABLE | 2u << 24); W(PIPECONF_EDP, 3u << 30); W(VTOTAL_EDP, 1124u << 16 | 1079); }
    else { W(DDI_FUNC_CTL(p), DDI_FUNC_ENABLE | 1u << 28); W(PIPECONF(p), 3u << 30); W(VTOTAL(p), 1124u << 16 | 1079); }
    W(PIPESRC(p), 1919u << 16 | 1079);
    W(PLANE_CTL(p), PLANE_ENABLE | 4u << 24); W(PLANE_STRIDE(p), 120); W(PLANE_SIZE(p), 1079u << 16 | 1919);
    W(DE_PIPE_IMR(p), ~0u);
}
static uint8_t before[2 << 20];
static void reset(void)
{
    memset(regs, 0, sizeof regs); memset(live, 0, sizeof live); memset(sc, 0, sizeof sc);
    disabled = want_dyn = 0; max_scale = 800; sc_got = 0; frame = 0; dsl = 1100; straddle = 0; nw = 0; last_why[0] = 0;
    W(PWR_WELL_CTL2, 0xF0000000u);
}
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
    /* not Gen9: Haswell, Apollo Lake, Gemini Lake, Ice Lake */
    static const uint32_t no[] = { 0x0A168086, 0x5A858086, 0x31858086, 0x8A528086, 0x59161002 };
    for (int i = 0; i < 5; i++) { pci_id = no[i]; CHECK(vmd_module.init(&kapi) == VMD_ERR_NODEV); }
    printf("sklhdmi: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
