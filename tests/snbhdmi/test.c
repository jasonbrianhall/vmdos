/* Host test for modules/snbhdmi: the module's own source on a fake register
   file. Planes and fitters show what is written only after the arming write
   (DSPSURF, PF_WIN_SZ); a pipe may never be stopped, nor a port or its link
   touched but for the sound bit. Addresses are written out here, from
   Linux's i915_reg.h, not taken from the module.
     make -C tests/snbhdmi (gcc -m32: needs gcc-multilib) */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>
#include "vmdlib.h"

static uint8_t regs[2 << 20], live[2 << 20], before[2 << 20];
static uint32_t pci_id, isa_id;
static struct vmd_screen scr;
static char last_why[80];
static int nw, straddle, rescans, stands, nblk, ddc_pin, ddc_nak;
static uint32_t dsl, frame, ddc_off, ddc_left;
static uint8_t mon[256], eld[84];
static int neld;

static void k_log(const char *f, ...) { va_list ap; va_start(ap, f); vprintf(f, ap); va_end(ap); }
static void k_logv(const char *f, __builtin_va_list ap) { vprintf(f, ap); }
static void k_udelay(uint32_t us) { if (stands) return; dsl += us / 10 * 2; if (dsl >= 1125) { dsl -= 1125; frame++; } }
static uint32_t k_pci_read(const struct vmd_pci *d, int off)
{
    if (d->dev == 0x1F) return isa_id;
    if (d->dev == 0x1B) return 0x1E208086;
    return off == 0 ? pci_id : off == 0x18 ? 0xC000000Cu : 0;
}
static volatile void *k_map_bar(const struct vmd_pci *d, int b, uint32_t l) { (void)d; (void)b; (void)l; return regs; }
static int (*ctl_fn)(int, void *, unsigned);
static int k_set_control(int (*fn)(int, void *, unsigned)) { ctl_fn = fn; return 0; }
static const struct vmd_scaler *sc_got;
static int k_scaler(const struct vmd_scaler *s) { if (sc_got) sc_got->show(0, 0, scr.w, scr.h, 0, 0, scr.w, scr.h); sc_got = s; return 0; }
static int k_screen(struct vmd_screen *now, const struct vmd_screen *to) { (void)to; if (now) *now = scr; return 0; }
static void k_why(const char *w) { if (strlen(w) > 32) { printf("FAIL: too long for the note: %s\n", w); exit(1); } snprintf(last_why, sizeof last_why, "%s", w); }
static int k_rescan(void) { rescans++; return 2; }
static volatile uint32_t tk;
static struct vmd_kapi kapi = { .size = sizeof(struct vmd_kapi), .abi = VMD_ABI, .log = k_log, .logv = k_logv, .udelay = k_udelay,
    .ticks = &tk, .pci_read = k_pci_read, .map_bar = k_map_bar, .set_control = k_set_control, .video_scaler = k_scaler,
    .video_screen = k_screen, .scaler_why = k_why, .audio_rescan = k_rescan };
const struct vmd_kapi *K;
int vmdlib_init(const struct vmd_kapi *k, uint32_t h) { (void)h; K = k; return 0; }
void vmdlib_exit(void) {}

static uint32_t R(uint32_t r) { return *(uint32_t *)(regs + r); }
static void W(uint32_t r, uint32_t v) { *(uint32_t *)(regs + r) = v; }
static uint32_t L(uint32_t r) { return *(uint32_t *)(live + r); }
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
uint32_t test_rd(uint32_t r);
void test_wr(uint32_t r, uint32_t v);
#include "snbhdmi/snbhdmi.c"

uint32_t test_rd(uint32_t r)
{
    if (r == 0x70000 || r == 0x71000 || r == 0x72000) return dsl;
    if (r == 0x70040 || r == 0x71040 || r == 0x72040) return frame;
    if (r == 0xC5108) return ddc_nak ? 1u << 10 : 1u << 11 | 1u << 14;
    if (r == 0xC510C) { uint32_t v = 0; for (int i = 0; i < 4 && ddc_left; i++, ddc_left--) v |= (uint32_t)mon[ddc_off++ & 255] << 8 * i; return v; }
    return R(r);
}
void test_wr(uint32_t r, uint32_t v)
{
    nw++;
    int p = (int)(r >> 12) & 3, plane = r >= 0x70180 && r < 0x73000, fit = r >= 0x68000 && r < 0x69800;
    int port = r == 0xE1140 || r == 0xE1150 || r == 0xE1160;
    CHECK((plane && ((r & 0xFFF) == 0x184 || (r & 0xFFF) == 0x19C)) || fit || (r >= 0x60000 && r < 0x63000 && (r & 0xFFF) == 0x1C) ||
          (r >= 0xC5100 && r <= 0xC5120) || (r >= 0xE5000 && r < 0xE5300) || (port && !((v ^ R(r)) & ~0x40u)));      /* nothing else, ever */
    if (r == 0xC5104 && v >> 30 & 1 && !(v & 4u << 25)) {
        ddc_nak = (int)R(0xC5100) != ddc_pin || (int)(v >> 8 & 0xFF) >= 128 * nblk; ddc_off = v >> 8 & 0xFF; ddc_left = v >> 16 & 0x1FF;
    }
    if (r == 0xC5104 && v >> 31) ddc_nak = 0;
    if ((r & ~0x300u) == 0xE5050) { if (neld < 21) memcpy(eld + 4 * neld, &v, 4); neld++; }
    if ((r & ~0x300u) == 0xE50B4 && !(v & 0x3E0)) neld = 0;
    W(r, v);
    if (plane && (r & 0xFFF) == 0x19C) { memcpy(live + 0x70180 + 0x1000 * p, regs + 0x70180 + 0x1000 * p, 0x40); if (dsl >= 1080) straddle++; }
    if (fit && (r & 0x7FF) == 0x74) { memcpy(live + (r & ~0xFFu), regs + (r & ~0xFFu), 0x100); if (dsl >= 1080) straddle++; }
}

static void light(int p, uint32_t w, uint32_t h)    /* 1080 lines; showing w x h, through the firmware's fitter if smaller */
{
    uint32_t o = 0x1000u * (uint32_t)p, f = 0x800u * (uint32_t)p;
    W(0x60000 + o, 2199u << 16 | 1919); W(0x6000C + o, 1124u << 16 | 1079); W(0x6001C + o, (w - 1) << 16 | (h - 1));
    W(0x70008 + o, 3u << 30); W(0x70180 + o, 1u << 31 | 6u << 26); W(0x70188 + o, w * 4);
    if (w != 1920) { W(0x68080 + f, 1u << 31 | 1u << 23 | (uint32_t)p << 29); W(0x68070 + f, 240u << 16); W(0x68074 + f, 1440u << 16 | 1080); }
    memcpy(live + 0x68000, regs + 0x68000, 0x1800);
    scr.w = w; scr.h = h; scr.pitch = w * 4;
}
static void hdmi(int port, int p, int mode)         /* a chipset port, HDMI mode or DVI, and its monitor */
{
    W(0xE1130 + 0x10 * (uint32_t)port, 1u << 31 | (uint32_t)p << 29 | 2u << 10 | 3u << 3 | (mode ? 1u << 9 : 0)); W(0x60100 + 0x1000 * (uint32_t)p, 1u << 31);
    memset(mon, 0, sizeof mon); nblk = 2; ddc_pin = port == 1 ? 5 : port == 2 ? 4 : 6;
    memcpy(mon, "\x00\xFF\xFF\xFF\xFF\xFF\xFF\x00\x4C\x2D\x34\x12", 12);
    memcpy(mon + 72, "\0\0\0\xFC\0TEST TV\x0A", 13); mon[126] = 1;
    memcpy(mon + 128, "\x02\x03\x15\x40\x42\x90\x04\x23\x09\x07\x07\x83\x01\0\0\x65\x03\x0C\0\x10\0", 21);
    for (int b = 0; b < 2; b++) { uint8_t s = 0; for (int i = 0; i < 127; i++) s += mon[128 * b + i]; mon[128 * b + 127] = (uint8_t)-s; }
}
static void reset(uint32_t dev)
{
    memset(regs, 0, sizeof regs); memset(live, 0, sizeof live); memset(sc, 0, sizeof sc); memset(&snd, 0, sizeof snd); memset(eld, 0, sizeof eld);
    disabled = want_noaudio = 0; want_port = -1; max_scale = 800; sc_got = 0; frame = 0; dsl = 1100; straddle = nw = rescans = stands = nblk = ddc_nak = neld = 0; last_why[0] = 0;
    pci_id = dev << 16 | 0x8086; isa_id = 0x1E598086; scr = (struct vmd_screen){ 0xC0000000u, 1920, 1080, 7680, 32, 16, 8, 0 };
}
static void same(int line)
{
    for (uint32_t r = 0; r < sizeof regs; r += 4) if ((r < 0xC5100 || r > 0xC5120) && R(r) != *(uint32_t *)(before + r)) { fails++; printf("FAIL line %d: %05x was %08x, is %08x\n", line, r, *(uint32_t *)(before + r), R(r)); }
}
#define SHOW(w, h, x, y, dw, dh) sc_got->show(0, 0, w, h, x, y, dw, dh)
#define NORMAL() SHOW(scr.w, scr.h, 0, 0, scr.w, scr.h)

int main(void)
{
    char buf[2048];
    /* Ivy Bridge, Sandy Bridge: a monitor on pipe B, then the panel on A */
    for (int k = 0; k < 4; k++) {
        int iv = !(k & 1), p = k < 2; uint32_t o = 0x1000u * (uint32_t)p, f = 0x800u * (uint32_t)p;
        reset(iv ? 0x0166 : 0x0116); if (!iv) isa_id = 0x1C498086; light(p, 1920, 1080);
        CHECK(vmd_module.init(&kapi) == 0 && sc_got && ctl_fn && nw == 0);               /* loading changes nothing */
        memcpy(before, regs, sizeof regs);
        CHECK(SHOW(640, 400, 240, 0, 1440, 1080) == 0);
        CHECK(R(0x6001C + o) == (639u << 16 | 399) && L(0x68080 + f) == (1u << 31 | 1u << 23 | (iv ? (uint32_t)p << 29 : 0)));
        CHECK(L(0x68070 + f) == 240u << 16 && L(0x68074 + f) == (1440u << 16 | 1080));
        CHECK(SHOW(640, 480, 240, 0, 1440, 1080) == 0 && R(0x6001C + o) == (639u << 16 | 479));
        CHECK(sc_got->show(16, 2, 640, 400, 0, 0, 1920, 1080) == 0 && L(0x70184 + o) == 2 * 7680 + 64);
        ctl_fn(VMD_CTL_STATUS, buf, sizeof buf); CHECK(strstr(buf, "in use") && strstr(buf, "1920x1080 on 1920x1080") && strstr(buf, "vmdos's screen, scaled"));
        CHECK(NORMAL() == 0 && straddle == 0); same(__LINE__);
    }
    /* the panel through the firmware's fitter (4:3 of 1920x1080), cloned with nothing else */
    reset(0x0126); light(0, 1024, 768); vmd_module.init(&kapi); memcpy(before, regs, sizeof regs);
    CHECK(SHOW(640, 400, 0, 0, 1024, 768) == 0 && L(0x68074) == (1440u << 16 | 1080) && L(0x68070) == 240u << 16 && R(0x6001C) == (639u << 16 | 399));
    CHECK(NORMAL() == 0); same(__LINE__);
    /* two screens; one can't: neither is */
    reset(0x0162); light(0, 1920, 1080); light(2, 1920, 1080); vmd_module.init(&kapi); memcpy(before, regs, sizeof regs);
    CHECK(SHOW(640, 480, 240, 0, 1440, 1080) == 0 && L(0x69080) == (1u << 31 | 1u << 23 | 2u << 29) && L(0x68074) == L(0x69074) && NORMAL() == 0); same(__LINE__);
    W(0x72180, 1u << 31 | 6u << 26 | 1u << 10); nw = 0; CHECK(SHOW(640, 480, 240, 0, 1440, 1080) != 0 && nw == 0 && !strcmp(last_why, "the screen's format"));
    /* refusals write nothing */
    reset(0x0166); light(0, 1920, 1080); vmd_module.init(&kapi); max_scale = 200; nw = 0;
    CHECK(SHOW(640, 400, 240, 0, 1440, 1080) != 0 && !strcmp(last_why, "past maxscale"));
    CHECK(SHOW(1920, 1000, 0, 0, 1900, 1080) != 0 && SHOW(960, 600, 1000, 0, 1440, 1080) != 0);
    W(0x43208, 1u << 31); CHECK(SHOW(960, 600, 240, 0, 1440, 1080) != 0); W(0x43208, 0);
    W(0x70008, 3u << 30 | 3u << 21); CHECK(SHOW(960, 600, 240, 0, 1440, 1080) != 0); W(0x70008, 3u << 30);
    scr.phys = 0xE0000000u; CHECK(SHOW(960, 600, 240, 0, 1440, 1080) != 0); scr.phys = 0xC0000000u;
    CHECK(nw == 0 && SHOW(960, 600, 240, 0, 1440, 1080) == 0);
    /* the pipe stands: as it was */
    CHECK(NORMAL() == 0); memcpy(before, regs, sizeof regs); stands = 1; CHECK(SHOW(960, 600, 240, 0, 1440, 1080) != 0 && !sc[0].on && !strcmp(last_why, "the pipe stopped")); same(__LINE__);

    /* sound on the port the firmware lit: port C, pipe B */
    reset(0x0162); light(1, 1920, 1080); hdmi(2, 1, 1); W(0xE5100, 1u << 28 | 5u << 16); memcpy(before, regs, sizeof regs);
    CHECK(vmd_module.init(&kapi) == 0 && snd.on && rescans == 1);
    CHECK((R(0xE1150) ^ *(uint32_t *)(before + 0xE1150)) == 0x40 && (R(0xE50C0) & 0x10) && !(R(0xE50C0) & 0x101) && R(0xE5100) == 9u << 16);
    CHECK(neld == snd.eld_len / 4 && eld[0] == 0x10 && eld[4] == (3 << 5 | 7) && eld[5] == 0x10 && eld[7] == 1 && !memcmp(eld + 16, "\x4C\x2D\x34\x12TEST TV\x09\x07\x07", 14) && eld[2] == 7);
    CHECK(SHOW(640, 480, 240, 0, 1440, 1080) == 0 && snd.on && NORMAL() == 0);
    strcpy(buf, "OFF"); CHECK(ctl_fn(VMD_CTL_SET, buf, sizeof buf) == 0 && !snd.on && rescans == 2 && !(R(0xE1150) & 0x40) && !R(0xE50C0) && SHOW(640, 480, 240, 0, 1440, 1080) != 0);
    strcpy(buf, "on port=b"); ctl_fn(VMD_CTL_SET, buf, sizeof buf); CHECK(!snd.on);
    strcpy(buf, "on auto maxscale=300"); ctl_fn(VMD_CTL_SET, buf, sizeof buf); CHECK(snd.on && max_scale == 300);
    strcpy(buf, "on noaudio"); ctl_fn(VMD_CTL_SET, buf, sizeof buf); CHECK(!snd.on);
    strcpy(buf, "regs"); CHECK(ctl_fn(VMD_CTL_SET, buf, sizeof buf) == 0 && strstr(buf, "pipe B"));
    nw = 0; strcpy(buf, "report"); CHECK(ctl_fn(VMD_CTL_SET, buf, sizeof buf) == 0 && nw == 0);
    /* a board with the DDC pins its own way; DVI mode, no EDID, a DVI monitor, another chipset: no sound, the port untouched */
    reset(0x0112); light(0, 1920, 1080); hdmi(3, 0, 1); ddc_pin = 5; vmd_module.init(&kapi); CHECK(snd.on && snd.port == 3);
    for (int k = 0; k < 4; k++) {
        reset(0x0162); light(0, 1920, 1080); hdmi(1, 0, k != 0); if (k == 1) nblk = 0; if (k == 2) mon[126] = 0, mon[127]++; if (k == 3) isa_id = 0x3B098086;
        uint32_t v = R(0xE1140); CHECK(vmd_module.init(&kapi) == 0 && !snd.on && !rescans && R(0xE1140) == v && !R(0xE50C0));
    }
    /* not ours: Valley View, Haswell, Ironlake, another maker */
    static const uint32_t no[] = { 0x01558086, 0x01578086, 0x04128086, 0x00468086, 0x01661002 };
    for (int i = 0; i < 5; i++) { pci_id = no[i]; CHECK(vmd_module.init(&kapi) == VMD_ERR_NODEV); }
    printf("snbhdmi: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
