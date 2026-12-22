/* Host test for modules/radhdmi: the module's own source on a fake Radeon:
   a register file, monitors that answer on the DDC pins clock by clock, the
   indirect audio endpoints, frame counters that run with udelay. Register
   addresses come from refs.h (Linux's headers), not the module's table. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>
#include "vmdlib.h"                     /* its names are libc's; only the declarations */
#include "refs.h"
#include "refs_dce.h"

static uint32_t reg[(256 << 10) / 4];
static const struct ref *X;             /* the chip's display version */
static int rescans, asleep, no_audio_fn, d0s;
static uint32_t gpu_id = 0x16381002;    /* Cezanne */
static uint64_t now_us;
static uint32_t frame_us[2];            /* a frame of OTG 0, 1; 0: stands */

static void k_log(const char *f, ...) { va_list ap; va_start(ap, f); vprintf(f, ap); va_end(ap); }
static void k_logv(const char *f, __builtin_va_list ap) { vprintf(f, ap); }
static void k_udelay(uint32_t us) { now_us += us; }
/* the user's machine: an NVIDIA card at 01:00.0, the Radeon at 08:00.0 */
static uint32_t k_pci_read(const struct vmd_pci *d, int off)
{
    if (d->bus == 1 && !d->dev && d->fn == 0) return off == 0 ? 0x250310DE : off == 8 ? 0x030000A1 : 0;
    if (d->bus != 8 || d->dev || d->fn > 1) return 0xFFFFFFFF;
    if (d->fn == 0) return off == 0 ? gpu_id : off == 8 ? 0x030000C8 : off == 0x24 ? 0xFCA00000 : off == 0x10 ? 0xC : off == 0x14 ? 0x7C : 0;   /* BAR 0 at 7C_00000000h */
    if (no_audio_fn) return 0xFFFFFFFF;
    return off == 0 ? 0x16371002 : off == 8 ? 0x04030000 : off == 0x10 ? 0xFCA88000 : 0;
}
static int others;
static void k_pci_write(const struct vmd_pci *d, int off, uint32_t v) { (void)off; (void)v; if (d->bus != 8) others++; }
static volatile void *k_map_bar(const struct vmd_pci *d, int bar, uint32_t len) { return d->bus == 8 && !d->fn && bar == 5 && len == sizeof reg ? reg : 0; }
static int k_pci_d0(const struct vmd_pci *d) { int w = asleep ? 3 : 0; if (d->bus == 8 && d->fn == 1) { asleep = 0; d0s++; } return w; }
static int (*ctl_fn)(int, void *, unsigned);
static int k_set_control(int (*fn)(int, void *, unsigned)) { ctl_fn = fn; return 0; }
static const struct vmd_hda_quirk *quirk_got;
static int k_quirk(const struct vmd_hda_quirk *q) { quirk_got = q; return 0; }
static char whys[64];
static void k_why(const char *s) { snprintf(whys, sizeof whys, "%s", s); if (strlen(s) > 32) { printf("FAIL: too long for the note: %s\n", s); exit(1); } }
static struct vmd_pci used; static int nuse;
static void k_use(const struct vmd_pci *a) { nuse++; if (a) used = *a; else memset(&used, 0, sizeof used); }
static void (*start_fn)(const struct vmd_pci *);
static int k_started(void (*f)(const struct vmd_pci *)) { start_fn = f; return 0; }
static void (*sound_fn)(const struct vmd_pci *);
static int k_sounding(void (*f)(const struct vmd_pci *)) { sound_fn = f; return 0; }
static int k_rescan(void) { rescans++; return 3; }
static volatile uint32_t tk;
static const struct vmd_scaler *sc;
static int k_scaler(const struct vmd_scaler *s) { sc = s; return 0; }
static const struct vmd_screen nv_screen = { 0x4000000000ull, 2560, 1440, 10240, 32, 16, 8, 0 };
static struct vmd_screen scr;
static int k_screen(struct vmd_screen *now, const struct vmd_screen *to) { if (now) *now = scr; if (to) scr = *to; return 0; }
static struct vmd_kapi kapi = { sizeof(struct vmd_kapi), VMD_ABI, k_log, k_logv, 0, 0, k_udelay, &tk,
    k_pci_read, k_pci_write, k_map_bar, k_pci_d0, 0, 0, 0, 0, 0, k_set_control, k_quirk, k_rescan, k_scaler, k_screen, k_why, k_use, k_started, 0, k_sounding };
const struct vmd_kapi *K;
int vmdlib_init(const struct vmd_kapi *k, uint32_t h) { (void)h; K = k; return 0; }
void vmdlib_exit(void) {}

static uint32_t wlog[200000]; static int nw;
uint32_t test_rd(uint32_t r);
void test_wr(uint32_t r, uint32_t v);
#include "radhdmi/radhdmi.c"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: [%s] ", __FILE__, __LINE__, X ? X->dcn : ""); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define R(a) reg[(a) / 4]

/* ---- a monitor's EDID ROM: an I2C slave at 50h, segment pointer at 30h */
struct mon {
    int present, blocks;
    uint8_t e[512];
    int scl, sda, st, bits, sh, rw, addr, off, seg, sel, drive;   /* drive: 0 = holds SDA low */
};
static struct mon mon[16];
enum { IDLE, ADDR, ADDR_ACK, WR, WR_ACK, RD, RD_ACK };

static void slave(struct mon *m, int scl, int sda)
{
    int line = sda && m->drive;
    if (m->scl && scl && m->sda != sda && m->st != RD) {       /* start / stop */
        if (!sda) { m->st = ADDR; m->bits = 0; m->sh = 0; m->drive = 1; }
        else { m->st = IDLE; m->drive = 1; m->seg = 0; }
    } else if (m->scl && scl && m->sda && !sda && m->st == RD) {
        m->st = ADDR; m->bits = 0; m->sh = 0; m->drive = 1;
    } else if (!m->scl && scl) {                               /* clock up: sampled */
        if (m->st == ADDR || m->st == WR) { m->sh = m->sh << 1 | line; m->bits++; }
        else if (m->st == RD_ACK && line) m->st = IDLE;        /* the master wants no more */
    } else if (m->scl && !scl) {                               /* clock down: lines change */
        switch (m->st) {
        case ADDR:
            if (m->bits < 8) break;
            m->addr = m->sh >> 1; m->rw = m->sh & 1;
            m->sel = m->addr == 0x50 || (m->addr == 0x30 && m->blocks > 2);
            if (!m->sel) { m->st = IDLE; break; }
            m->drive = 0; m->st = ADDR_ACK; break;
        case WR:
            if (m->bits < 8) break;
            if (m->addr == 0x30) m->seg = m->sh; else m->off = m->sh;
            m->drive = 0; m->st = WR_ACK; break;
        case ADDR_ACK: case WR_ACK: case RD_ACK:
            m->drive = 1; m->bits = 0; m->sh = 0;
            if (m->st == ADDR_ACK && !m->rw) m->st = WR;
            else if (m->st == WR_ACK) m->st = WR;
            else { m->st = RD; m->drive = m->e[(m->seg * 256 + m->off) & 511] >> 7 & 1; }
            break;
        case RD:
            if (++m->bits < 8) m->drive = m->e[(m->seg * 256 + m->off) & 511] >> (7 - m->bits) & 1;
            else { m->off = (m->off + 1) & 255; m->drive = 1; m->st = RD_ACK; }
            break;
        case IDLE: m->drive = 1; break;
        }
    }
    m->scl = scl; m->sda = sda;
}


static uint32_t ep[8][0x60];            /* the endpoints' registers */
static uint32_t vidx[2];
static uint32_t gsp[2][9];              /* generic packet 0 as written */
static int refuse_be;
static const struct pref *Y;
static const struct dcepath *Z;         /* a DCE card */
static uint32_t dshown[6][32];           /* what its pipes show, latched at the unlock */
static uint32_t shown[2][16], planes_wr;    /* what each pipe shows: latched at its timing's unlock */
static int starves, locked[2];
static void latch(int o);

static int ddc_of(uint32_t r, int *w) { uint32_t s = X->ddc2 - X->ddc1; if (r < X->ddc1 || r >= X->ddc1 + 6 * s) return -1; *w = (r - X->ddc1) % s / 4; return (r - X->ddc1) / s; }
static int ours(int p, uint32_t pins) { uint32_t m = R(X->ddc1 + p * 16); return (m & pins) == pins && !(m & 0x10000); }
static void lines(int p, int *scl, int *sda)
{
    uint32_t en = R(X->ddc1 + p * 16 + 8);
    *scl = !(ours(p, 1) && en & 1); *sda = !(ours(p, 0x100) && en & 0x100);
}
static int ddcs(void) { return C ? C->ddcs : 6; }

uint32_t test_rd(uint32_t r)
{
    int w, p, scl, sda;
    if (r & 3 || r >= sizeof reg) { CHECK(0, "read of %x", r); return 0; }
    if ((p = ddc_of(r, &w)) >= 0) {
        CHECK(p < ddcs(), "read of DDC port %d", p + 1);
        if (w != 3) return R(r);
        lines(p, &scl, &sda);
        int there = mon[p].present && ours(p, 0x101);
        return (scl ? 1 : 0) | (sda && (!there || mon[p].drive) ? 0x100 : 0);
    }
    for (int o = 0; o < 2; o++)
        if (r == X->frame + (uint32_t)o * (X->otg1_h - X->otg0_h)) return frame_us[o] ? (uint32_t)(now_us / frame_us[o]) & 0xFFFFFF : 5;
    for (int e = 0; e < 8; e++)
        if (r == X->az0 + (uint32_t)e * (X->az1 - X->az0) + 4) return asleep ? 0 : ep[e][R(r - 4) % 0x60];
    return R(r);
}
void test_wr(uint32_t r, uint32_t v)
{
    int w, p, scl, sda;
    if (r & 3 || r >= sizeof reg) { CHECK(0, "write of %x", r); return; }
    if (nw < 200000) wlog[nw++] = r;
    if (r == X->d[1].be && refuse_be) return;
    for (int e = 0; e < 8; e++)
        if (r == X->az0 + (uint32_t)e * (X->az1 - X->az0) + 4) { if (!asleep) ep[e][R(r - 4) % 0x60] = v; return; }
    for (int i = 0; i < 2; i++) {
        int vp = X->d[i].gdata == X->d[i].gidx + 4;            /* a VPG: one data register, the index steps */
        if (vp && r == X->d[i].gidx) vidx[i] = v & 0xFF;
        if (vp && r == X->d[i].gdata) { if (vidx[i] < 9) gsp[i][vidx[i]] = v; vidx[i]++; return; }
        if (!vp && r >= X->d[i].gdata && r < X->d[i].gdata + 36 && !(R(X->d[i].gidx) >> 28)) gsp[i][(r - X->d[i].gdata) / 4] = v;
        /* the formatter takes nothing with its clock off */
        if ((r == X->d[i].src || r == X->d[i].pkt || r == X->d[i].pkt2 || r == X->d[i].gdata) && !(R(X->d[i].afmt) & 1)) { CHECK(0, "AFMT write without its clock"); return; }
    }
    if (Z) for (int o = 0; o < 6; o++) {
        const struct dpref *q = &Z->p[o];
        uint32_t all = Z->dce[0] == '8' ? 0x10000001u : 0xB0000001u;
        int held = (R(q->lock) & all) == all;
        if (r == q->lock) { if (held && !(v & all)) for (int k = 0; k < (int)(sizeof *q / 4); k++) dshown[o][k] = R(((const uint32_t *)q)[k]); }
        else for (int k = 0; k < 25; k++) if (r == ((const uint32_t *)q)[k]) { planes_wr++; CHECK(held, "pipe register %x written unlocked", r); }
    }
    if (Y) for (int o = 0; o < 2; o++) {
        uint32_t lk = Y->lock0 + (uint32_t)o * (Y->lock1 - Y->lock0);
        if (r == lk) { locked[o] = v & 1; R(r) = v & 1 ? 0x101 : 0; if (!(v & 1)) latch(o); return; }
        if (r == Y->ic0 + (uint32_t)o * (Y->ic1 - Y->ic0)) { uint32_t was = R(r); R(r) = (v & ~0x400u) | ((v & 0x1000) ? 0 : was & 0x400) | (starves && !(v & 0x1000) && (R(Y->mode + (uint32_t)(1 - o) * (Y->mode1 - Y->mode)) & 7) ? 0x400 : 0); return; }
        uint32_t sh = (uint32_t)o * (Y->scfg1 - Y->scfg), sd = (uint32_t)o * (Y->mode1 - Y->mode);
        if ((r >= Y->scfg + sh && r <= Y->ret + sh) || (r >= Y->mode + sd && r <= Y->lb + sd)) { planes_wr++; CHECK(locked[0] || locked[1], "pipe register %x written unlocked", r); }
    }
    R(r) = v;
    if ((p = ddc_of(r, &w)) >= 0) {
        CHECK(p < ddcs(), "write of DDC port %d", p + 1);
        if (mon[p].present && ours(p, 0x101)) { lines(p, &scl, &sda); slave(&mon[p], scl, sda); }
    }
}

/* ---- EDIDs */
static void fix(uint8_t *b) { uint8_t s = 0; for (int i = 0; i < 127; i++) s += b[i]; b[127] = (uint8_t)(0x100 - s); }
static int cta(uint8_t *c, int hdmi, int audio)
{
    int i = 4;
    static const uint8_t vdb[] = { 0x43, 0x90, 0x04, 0x1F }, adb[] = { 0x26, 0x09, 0x07, 0x07, 0x15, 0x07, 0x50 },
                         sdb[] = { 0x83, 0x01, 0, 0 }, vsdb[] = { 0x65, 0x03, 0x0C, 0x00, 0x10, 0x00 }, vcdb[] = { 0xE2, 0x00, 0x40 };
#define ADD(a) do { memcpy(c + i, a, sizeof a); i += sizeof a; } while (0)
    c[0] = 2; c[1] = 3; c[3] = audio ? 0x40 : 0;
    ADD(vdb);
    if (audio) { ADD(adb); ADD(sdb); }
    if (hdmi) ADD(vsdb);
    ADD(vcdb);
    c[2] = (uint8_t)i;
    fix(c);
    return i;
}
static void monitor(int p, const char *name, int blocks, int hdmi, int audio)
{
    struct mon *m = &mon[p];
    memset(m, 0, sizeof *m);
    m->present = 1; m->blocks = blocks; m->scl = m->sda = m->drive = 1;
    uint8_t *e = m->e;
    memcpy(e, "\x00\xFF\xFF\xFF\xFF\xFF\xFF\x00", 8);
    memcpy(e + 8, "\x4C\x2D\x34\x12", 4);
    static const uint8_t dtd[18] = { 0x02, 0x3A, 0x80, 0x18, 0x71, 0x38, 0x2D, 0x40, 0x58, 0x2C, 0x45, 0, 0, 0, 0, 0, 0, 0x1E };
    memcpy(e + 54, dtd, 18);                                  /* 1920x1080, 148.5 MHz */
    memcpy(e + 72, "\x00\x00\x00\xFC\x00             ", 18);
    memcpy(e + 77, name, strlen(name)); e[77 + strlen(name)] = 0x0A;
    e[126] = (uint8_t)(blocks - 1);
    fix(e);
    if (blocks == 2) cta(e + 128, hdmi, audio);
    if (blocks == 3) { e[128] = 0xF0; e[129] = 2; fix(e + 128); cta(e + 256, hdmi, audio); }   /* a block map first */
}


/* ---- the card as the firmware leaves it: back end b, front end f, OTG o, 1080p60 */
static void light(int b, int f, int o, int mode, int hpd)
{
    R(X->d[b].be) = (uint32_t)hpd << 28 | (uint32_t)mode << 16 | 1u << (8 + f);
    R(X->d[b].be_en) = 1;
    R(X->d[f].fe) = (uint32_t)o;
    uint32_t t = (uint32_t)o * (X->otg1_h - X->otg0_h);
    R(X->otg0_h + t) = 2199; R(X->vtotal + t) = 1124; R(X->hblank + t) = 192u << 16 | 2112; R(X->vblank + t) = 41u << 16 | 1121;
    R(X->ctl + t) = 1; frame_us[o] = 16667;
}
static void card(const char *dcn, uint16_t dev)
{
    X = 0;
    for (unsigned i = 0; i < sizeof refs / sizeof refs[0]; i++) if (!strcmp(refs[i].dcn, dcn)) X = &refs[i];
    for (unsigned i = 0; i < sizeof dcerefs / sizeof dcerefs[0]; i++) if (!X && !strncmp(dcn, "DCE ", 4) && !strcmp(dcerefs[i].dcn, dcn + 4)) X = &dcerefs[i];
    Z = 0;
    for (unsigned i = 0; i < sizeof dcepaths / sizeof dcepaths[0]; i++) if (!strncmp(dcn, "DCE ", 4) && !strcmp(dcepaths[i].dce, dcn + 4)) Z = &dcepaths[i];
    Y = 0;
    for (unsigned i = 0; i < sizeof prefs / sizeof prefs[0]; i++) if (!strcmp(prefs[i].dcn, dcn)) Y = &prefs[i];
    mem_on = 0; nuse = 0; memset(&used, 0, sizeof used); scr = nv_screen; sc = 0; moved = sc_on = nsc = npipes = 0;
    memset(reg, 0, sizeof reg); memset(mon, 0, sizeof mon); memset(ep, 0, sizeof ep); memset(gsp, 0, sizeof gsp); memset(frame_us, 0, sizeof frame_us);
    R((0x34C0 + 0x1EDE) * 4) = 0x00001800;                                      /* an HDMI encoder's memory shut down */
    for (int e = 0; e < 8; e++) ep[e][0x56] = e < 4 ? 0x185600F0 : 0x585600F0;
    gpu_id = (uint32_t)dev << 16 | 0x1002;
    asleep = 1; no_audio_fn = refuse_be = 0; d0s = 0; others = 0;
    for (int p = 0; p < 6; p++) R(X->ddc1 + p * 16) = 0x10000;                  /* pads left on AUX */
    want_port = -1; want_force = 0; nlinks = 0; C = 0; ctl_fn = 0; quirk_got = 0; rescans = 0; nw = 0;
}
/* the firmware's picture on OTG o: a crossed path (OPP, mixer 1-o, HUBP 1-o), so that nothing works by equal numbers */
static uint64_t mc_base;
static uint32_t fw_bot = 0, fw_mix = 0;       /* a real Cezanne's: 0 under mixer 0, not blending */
static void plane(int o, uint32_t w, uint32_t h, uint32_t pitch, uint64_t off)
{
    uint32_t i = 1u - (uint32_t)o, sh = i * (Y->scfg1 - Y->scfg), sd = i * (Y->mode1 - Y->mode), so = (uint32_t)o * (Y->ic1 - Y->ic0);
    int newer = X->dcn[0] == '3' && X->dcn[2] != '0';
    R(Y->src0 + so) = i << (newer ? 16 : 8);
    R((i ? Y->mux1 : Y->mux0)) = (uint32_t)o;
    R((o ? Y->top1 : Y->top0)) = i; R((o ? Y->top1 : Y->top0) + 4) = fw_bot; R((o ? Y->top1 : Y->top0) + 12) = fw_mix; R((o ? Y->top1 : Y->top0) + 36) = 0x555;
    mc_base = 0xF400000000ull;
    R(Y->fbbase) = 0xF400; R(Y->fbtop) = 0xF41F;
    R(Y->scfg + sh) = 8; R(Y->pitch + sh) = pitch - 1; R(Y->ret + sh) = 0xE40000;
    R(Y->addr + sh) = (uint32_t)(mc_base + off); R(Y->addrhi + sh) = (uint32_t)((mc_base + off) >> 32);
    R(Y->vpd + sh) = R(Y->svpd + sh) = h << 16 | w;
    R(Y->rd + sd) = R(Y->mpcs + sd) = 1080u << 16 | 1920;
    R(Y->mode + sd) = w == 1920 ? 0 : 0x1001;
    planes_wr = 0; locked[0] = locked[1] = 0; starves = 0;
}
/* what the scaler reads for screen pixel n: 24-bit fraction, its first of two taps */
static double src_at(uint32_t ratio, uint32_t init, uint32_t n) { return ((double)init + (double)ratio * n) / (1 << 24) - 1.5; }
static void latch(int o)
{
    uint32_t i = 1u - (uint32_t)o, sh = i * (Y->scfg1 - Y->scfg), sd = i * (Y->mode1 - Y->mode);
    uint32_t vs = R(Y->vps + sh), vd = R(Y->vpd + sh), a = R(Y->rs + sd), b = R(Y->rd + sd);
    CHECK((R(Y->locksel0 + (uint32_t)o * (Y->lock1 - Y->lock0)) >> 25 & 7) == (uint32_t)o, "lock select");
    CHECK(vs == R(Y->svps + sh) && vd == R(Y->svpd + sh), "both eyes the same");
    CHECK((a & 0xFFFF) + (b & 0xFFFF) <= 1920 && (a >> 16) + (b >> 16) <= 1080 && R(Y->mpcs + sd) == (1080u << 16 | 1920), "recout inside the screen");
    if ((R(Y->mode + sd) & 7) && R(Y->tap2 + sd)) {
        uint32_t w = b & 0xFFFF, h = b >> 16;
        double x0 = src_at(R(Y->hr + sd), R(Y->hi + sd), 0), x1 = src_at(R(Y->hr + sd), R(Y->hi + sd), w - 1), y1 = src_at(R(Y->vr + sd), R(Y->vi + sd), h - 1);
        CHECK(x0 >= 0 && x0 <= .5 && x1 > (vd & 0xFFFF) - 1.0 && x1 < (vd & 0xFFFF) && y1 > (vd >> 16) - 1.0 && y1 < (vd >> 16), "the scaler's span %f..%f, ..%f of %ux%u", x0, x1, y1, vd & 0xFFFF, vd >> 16);
        CHECK(R(Y->hrc + sd) == R(Y->hr + sd) && R(Y->vib + sd) == R(Y->vi + sd) + R(Y->vr + sd) && R(Y->vibc + sd) == R(Y->vib + sd) && R(Y->taps + sd) == 0x1111 && !R(Y->autocal + sd) && !R(Y->ctl2 + sd), "scaler set-up");
    }
    uint32_t mx = o ? Y->top1 : Y->top0;
    if ((b & 0xFFFF) < 1920 || (b >> 16) < 1080) CHECK((R(mx + 12) & 0xFFFF0033) == 0xFFFF0022 && R(mx + 4) == 15 && !R(mx + (strcmp(X->dcn, "3.2.0") && strcmp(X->dcn, "3.2.1") ? 36 : 40)), "the mixer: one picture on black (%08x %08x)", R(mx + 12), R(mx + 4));
    shown[o][0] = vs; shown[o][1] = vd; shown[o][2] = a; shown[o][3] = b; shown[o][4] = R(Y->mode + sd) & 7;
}
static void snap(uint32_t *d, int o) { uint32_t i = 1u - (uint32_t)o, sh = i * (Y->scfg1 - Y->scfg), sd = i * (Y->mode1 - Y->mode); memcpy(d, &R(Y->scfg + sh), 0x230); memcpy(d + 0x8C, &R(Y->mode + sd), 0x6C); memcpy(d + 0xA8, &R(o ? Y->top1 : Y->top0), 0x2C); }
static int set(const char *s) { static char b[2048]; strcpy(b, s); int r = ctl_fn(VMD_CTL_SET, b, sizeof b); printf("--- %s: %s\n", s, b); return r; }
static int wrote(uint32_t lo, uint32_t hi) { int n = 0; for (int i = 0; i < nw; i++) n += wlog[i] >= lo && wlog[i] < hi; return n; }
static void check_avi(int i, int vic)
{
    uint8_t f[36]; memcpy(f, gsp[i], 36);                   /* HB0..2, -, checksum, PB1.. */
    uint8_t s = (uint8_t)(f[0] + f[1] + f[2]); for (int k = 4; k < 18; k++) s += f[k];
    CHECK(!s && f[0] == 0x82 && f[1] == 2 && f[2] == 13 && !f[3] && f[5] == 0x10 && f[6] == 0x28 && f[7] == 8 && f[8] == vic,
          "AVI %02x %02x %02x | %02x %02x %02x %02x %02x sum %02x", f[0], f[1], f[2], f[4], f[5], f[6], f[7], f[8], s);
    if (Z) return;
    if (!strcmp(X->dcn, "1.0")) CHECK((R(X->d[i].gen0) & 0x3F0003) == 0x20003, "AVI sent %08x", R(X->d[i].gen0));
    else CHECK((R(X->d[i].gen0) & 3) == 3 && (R(X->d[i].gen1) & 0xFFFF) == 2, "AVI sent %08x %08x", R(X->d[i].gen0), R(X->d[i].gen1));
}
static uint32_t verbs[8][3]; static int nverb;
static uint32_t codec_rev; static uint8_t slot[256];
static uint32_t k_verb(int nid, uint32_t v, uint32_t p) { if (v == 0xF00) return p == 0x0E ? 2 : codec_rev; if (v == 0xF02) return 0x0402; if (v >= 0xF70) return slot[v & 0xFF]; if (v >= 0x770) slot[v & 0xFF] = (uint8_t)p; if (nverb < 8) { verbs[nverb][0] = (uint32_t)nid; verbs[nverb][1] = v; verbs[nverb++][2] = p; } return 0; }

/* ---- DCE: the display engine before DCN */
static void dce_plane(int o, uint32_t w, uint32_t h, uint64_t off)
{
    const struct dpref *q = &Z->p[o];
    int v12 = !strcmp(Z->dce, "12.0");
    R(Z->fb) = 0xF41FF400;                                    /* video memory at F4_00000000h */
    R(q->en) = 1; R(q->ctl) = v12 ? 2 : 1u << 20 | 2; R(q->pitch) = w; R(q->swap) = 0;
    R(q->addr) = (uint32_t)off; R(q->addrhi) = 0xF4;
    R(q->vpd) = w << 16 | h; R(q->mode) = w == 1920 ? 0 : 0x11; R(q->taps) = 0x303; R(q->autocal) = 0x10001;
    planes_wr = 0;
}
#define EQ(mine, linux_) CHECK((mine) * 4 == (linux_), #mine " %x, Linux's %x", (unsigned)(mine) * 4, (unsigned)(linux_))
static void dce_addresses(void)
{
    const struct dcepath *z = Z;
    for (int i = 0; i < C->digs; i++) if (z->dig[i]) { EQ(DIG(i, fe), z->dig[i]); EQ(DIGX(i, AFMT_AVI_INFO0), z->avi[i]); EQ(DIG(i, ctl), z->tmdsctl[i]); }
    EQ(AZ_INDEX(6), z->ep6); EQ(AZ_SIZE_RATES, z->rates); EQ(AZ_POWER_STATES, z->power); EQ(D->azgate, z->gate); EQ(D->fbloc, z->fb);
    EQ(DIG(0, pkt) - 8, z->crc); EQ(DIG(0, pkt) - 2, z->crcres); EQ(DIG(0, pkt) - 7, z->ramp0); EQ(DIG(0, pkt) - 12, z->audinfo);
    for (u32 p = 0; p < 6; p++) {
        const struct dpref *q = &z->p[p];
        EQ(dreg(p, GRPH_ENABLE), q->en); EQ(dreg(p, GRPH_CONTROL), q->ctl); EQ(dreg(p, GRPH_SWAP), q->swap); EQ(dreg(p, GRPH_ADDR), q->addr);
        EQ(dreg(p, GRPH_PITCH), q->pitch); EQ(dreg(p, GRPH_ADDR_HIGH), q->addrhi); EQ(dreg(p, GRPH_OFFSET_X), q->offx);
        EQ(dreg(p, DSCL_MODE), q->mode); EQ(dreg(p, DSCL_TAPS), q->taps); EQ(dreg(p, DSCL_CONTROL), q->ctl2); EQ(dreg(p, DSCL_BYPASS), q->bypass);
        EQ(dreg(p, DSCL_AUTO), q->autocal); EQ(dreg(p, DSCL_H_FILTER), q->hf); EQ(dreg(p, DSCL_H_FILTER + 1), q->hr); EQ(dreg(p, DSCL_H_FILTER + 2), q->hi);
        EQ(dreg(p, DSCL_V_FILTER), q->vf); EQ(dreg(p, DSCL_V_FILTER + 1), q->vr); EQ(dreg(p, DSCL_V_FILTER + 2), q->vi); EQ(dreg(p, DSCL_SHARP), q->sharp);
        EQ(dreg(p, D_VP_START), q->vps); EQ(dreg(p, D_VP_SIZE), q->vpd); EQ(dreg(p, D_OVERSCAN), q->osl); EQ(dreg(p, D_OVERSCAN + 1), q->ost);
        EQ(dreg(p, BLND_CONTROL), q->blend); EQ(dreg(p, BLND_LOCK), q->lock);
        EQ(OTG(p, OTG_H_TOTAL), q->htot); EQ(OTG(p, OTG_H_BLANK), q->hblank); EQ(OTG(p, OTG_V_TOTAL), q->vtot); EQ(OTG(p, OTG_V_BLANK), q->vblank);
        EQ(OTG(p, OTG_CONTROL), q->crtc); EQ(OTG(p, OTG_FRAME_COUNT), q->frame);
    }
}
static void dce_tests(void)
{
    static uint32_t was[(256 << 10) / 4];
    static const struct { const char *dce; uint16_t dev; } v[] = {
        { "DCE 8.0", 0x67B1 }, { "DCE 8.0", 0x665C }, { "DCE 8.0", 0x1309 }, { "DCE 8.0", 0x9830 }, { "DCE 8.0", 0x9850 }, { "DCE 10.0", 0x6939 }, { "DCE 10.0", 0x7300 },
        { "DCE 11.0", 0x9874 }, { "DCE 11.0", 0x98E4 }, { "DCE 11.2", 0x67DF }, { "DCE 11.2", 0x67EF }, { "DCE 11.2", 0x699F }, { "DCE 11.2", 0x694C },
        { "DCE 12.0", 0x687F }, { "DCE 12.0", 0x69A0 }, { "DCE 12.0", 0x66AF } };
    for (unsigned i = 0; i < sizeof v / sizeof v[0]; i++) {
        card(v[i].dce, v[i].dev);
        const struct dref *d = &X->d[1];
        const struct dpref *q = &Z->p[1];
        const struct dcepath *z = Z;
        monitor(1, "TEST TV", 2, 1, 1); light(1, 1, 1, 2, 1); dce_plane(1, 1920, 1080, 0x100000);
        R(0x3FFFC) = 1;                                         /* 8 and 10 have no clock bit for the formatter */
        R(d->info0) = 0x40;
        CHECK(vmd_module.init(&kapi) == 0 && nlinks == 1 && links[0].on && links[0].port == 1 && links[0].ep == 1, "%s %04x: on", v[i].dce, v[i].dev);
        CHECK(R(0x3FFFC) == 1 && !wrote(0x3FFFC, 0x40000), "no register it hasn't");
        if (D->noclock && D->major == 10) CHECK(!wrote(z->dig[1] + 0x7E * 4, z->dig[1] + 0x7F * 4), "DCE 10 has no AFMT_CNTL: not written");
        dce_addresses();
        CHECK(links[0].m.hdisp == 1920 && links[0].m.vdisp == 1080 && links[0].m.clock == 148500 && links[0].hz_seen >= 59 && links[0].hz_seen <= 61, "mode");
        CHECK(R(d->be) == (1u << 28 | 3u << 16 | 0x200) && (R(d->hdmi) & 0x3100001F) == 0x19 && R(z->tmdsctl[1]) == 1, "HDMI mode");
        uint8_t f[16]; memcpy(f, &R(z->avi[1]), 16);
        uint8_t s = 0x82 + 13 + 2; for (int k = 0; k < 14; k++) s += f[k];
        CHECK(!s && f[1] == 0x10 && f[2] == 0x28 && f[3] == 8 && f[4] == 16 && f[15] == 2, "AVI %02x %02x %02x %02x %02x, version %d, sum %02x", f[0], f[1], f[2], f[3], f[4], f[15], s);
        CHECK((R(d->info0) & 0x73) == 0x73 && (R(d->info1) & 0x3F3F) == 0x202 && !wrote(d->gen0, d->gen0 + 4) && !wrote(d->gen1, d->gen1 + 4), "AVI and audio InfoFrames sent %08x %08x", R(d->info0), R(d->info1));
        CHECK((R(d->vbi) & 0x1031) == 0x31 && (R(d->ainfo) & 0x80) && !(R(d->gc) & 1) && (R(d->apkt) & 0x1F0030) == 0x30010, "packets");
        CHECK((R(d->acrp) & 0x80001100) == 0x1000 && R(d->acr48_0) == 148500u << 12 && R(d->acr48_1) == 6144, "ACR");
        CHECK(R(d->src) == 1 && (R(d->pkt) & 0x04000001) == 0x04000001 && (R(d->pkt2) & 0x1000FF01) == 0x300, "AFMT");
        CHECK((R(X->dtosrc) & 0x37) == 1 && R(X->phase) == 240000 && R(X->module) == 1485000, "DTO");
        CHECK(ep[1][0x54] == 0x80000000 && (ep[1][0x25] & 0x3007F) == 0x10001 && ep[1][0x28] == 0x07070701 && !memcmp(&ep[1][0x3E], "TEST TV", 8), "endpoint");
        CHECK(rescans == 1 && !planes_wr && !wrote(q->htot, q->frame + 4), "the picture and its timing not touched");
        set("regs");
        /* what the module has to put back: all but what it is known to leave (ACR values, channel status, clocks) */
        CHECK(set("off") == 0 && R(d->be) == (1u << 28 | 2u << 16 | 0x200) && !R(d->hdmi) && !R(d->vbi) && R(d->info0) == 0x40 && !R(d->apkt) && !(R(d->pkt) & 1) && !R(z->tmdsctl[1]) && !(ep[1][0x54] >> 31), "off");
        /* the screen, and scaled */
        CHECK(sc->show(0, 0, 640, 400, 240, 0, 1440, 1080) != 0 && !planes_wr, "on the NVIDIA card: not ours");
        CHECK(set("screen") == 0 && scr.phys == 0x7C00100000ull && scr.w == 1920 && scr.h == 1080 && scr.pitch == 7680 && scr.rpos == 16 && !scr.bpos, "taken: %llx %ux%u", (unsigned long long)scr.phys, scr.w, scr.h);
        memcpy(was, reg, sizeof was); planes_wr = 0;
        CHECK(sc->show(0, 0, 640, 400, 240, 0, 1440, 1080) == 0 && sc_on, "scaled");
        { const struct dpref *g = (const struct dpref *)dshown[1];
          CHECK(!g->vps && g->vpd == (640u << 16 | 400) && g->osl == (240u << 16 | 240) && !g->ost && (g->mode & 3) == 1 && g->taps == 0x101 && g->hf == 0x100 && g->vf == 0x100 && !g->autocal && !g->bypass, "viewport %08x overscan %08x %08x mode %x", g->vpd, g->osl, g->ost, g->mode);
          CHECK(!!(g->mode & 0x10) == (Z->dce[0] != '8'), "the scaler's enable bit, where there is one");
          double x0 = src_at(g->hr, g->hi, 0), x1 = src_at(g->hr, g->hi, 1439), y1 = src_at(g->vr, g->vi, 1079);
          CHECK(x0 >= 0 && x0 <= .5 && x1 > 639 && x1 < 640 && y1 > 399 && y1 < 400, "span %f..%f, ..%f", x0, x1, y1); }
        set("planes"); CHECK(set("report") == 0, "report");
        CHECK(sc->show(0, 0, 720, 400, 240, 0, 1440, 1080) == 0 && dshown[1][20] == (720u << 16 | 400), "another mode");
        CHECK(sc->show(0, 0, 1920, 1080, 0, 0, 1920, 1080) == 0 && !memcmp(was, reg, sizeof was), "off: every register as it was");
        frame_us[1] = 0; CHECK(sc->show(0, 0, 640, 480, 240, 0, 1440, 1080) != 0 && !memcmp(was, reg, sizeof was), "the timing stands: refused, undone");
        CHECK(set("screen off") == 0 && scr.phys == nv_screen.phys, "back");
    }
    /* ---- HDMI mode with the firmware's own AVI, 4K60 scrambled: both kept. A fused-off sixth DDC port isn't touched (lines()) */
    card("DCE 11.2", 0x67DF); monitor(1, "4K TV", 2, 1, 1); light(1, 1, 1, 3, 1); R(X->d[1].hdmi) = 0x1F; R(X->d[1].info0) = 3; R(Z->avi[1]) = 0x1234;
    CHECK(vmd_module.init(&kapi) == 0 && links[0].on && R(X->d[1].hdmi) == 0x1F && R(Z->avi[1]) == 0x1234 && (R(X->d[1].info0) & 0x33) == 0x33, "the firmware's AVI kept");
    /* ---- a red-blue swapped surface; tiled; 16 bits; blended with another pipe's */
    for (int k = 0; k < 5; k++) {
        card("DCE 11.2", 0x67DF); light(1, 1, 1, 2, 1); dce_plane(1, 1920, 1080, 0);
        if (k == 0) R(Z->p[1].swap) = 2u << 4 | 2u << 8;
        if (k == 1) R(Z->p[1].ctl) = 4u << 20 | 2;
        if (k == 2) R(Z->p[1].ctl) = 1u << 20 | 1;
        if (k == 3) R(Z->p[1].blend) = 0x100;
        if (k == 4) R(Z->p[1].addrhi) = 0xF5;
        vmd_module.init(&kapi);
        if (!k) CHECK(set("screen") == 0 && !scr.rpos && scr.bpos == 16, "swapped");
        else CHECK(set("screen") != 0 && scr.phys == nv_screen.phys && !planes_wr, "refused (%d)", k);
    }
    /* ---- two outputs, the firmware scaling 1280x720 up in a pillarbox on one */
    card("DCE 12.0", 0x687F); light(0, 0, 0, 3, 0); light(1, 1, 1, 0, 1); dce_plane(0, 1280, 720, 0); dce_plane(1, 1280, 720, 0); R(Z->p[1].osl) = 60u << 16 | 60;
    scr = (struct vmd_screen){ 0x7C00000000ull, 1280, 720, 5120, 32, 16, 8, 0 };
    vmd_module.init(&kapi);
    CHECK(sc->show(0, 0, 640, 400, 160, 0, 960, 720) == 0 && dshown[0][21] == (240u << 16 | 240) && dshown[1][21] == (285u << 16 | 285), "both: %08x %08x", dshown[0][21], dshown[1][21]);
}

int main(void)
{
    char buf[2048];
    setvbuf(stdout, 0, _IOLBF, 0);
    /* ---- every display version, an HDMI TV in DVI mode on DIG B, OTG 1 */
    static const struct { const char *dcn; uint16_t dev; } v[] = {
        { "2.1.0", 0x1638 }, { "1.0", 0x15DD }, { "2.0.0", 0x731F }, { "3.0.0", 0x73BF }, { "3.0.0", 0x73DF }, { "3.0.1", 0x163F }, { "3.0.2", 0x73FF },
        { "3.0.3", 0x743F }, { "3.1.2", 0x1681 }, { "3.1.5", 0x164E }, { "3.1.6", 0x1506 }, { "3.1.4", 0x15BF }, { "3.2.0", 0x744C }, { "3.2.1", 0x7480 } };
    for (unsigned i = 0; i < sizeof v / sizeof v[0]; i++) {
        card(v[i].dcn, v[i].dev);
        monitor(1, "TEST TV", 2, 1, 1); light(1, 1, 1, 2, 1);
        R(X->d[1].hdmi) = 0x01000006;                       /* leftovers: scrambling, deep color */
        const struct dref *D = &X->d[1];
        CHECK(vmd_module.init(&kapi) == 0 && nlinks == 1 && links[0].on && links[0].port == 1 && links[0].ep == 1, "%04x: on %d port %d ep %d", v[i].dev, links[0].on, links[0].port, links[0].ep);
        CHECK(links[0].m.hdisp == 1920 && links[0].m.vdisp == 1080 && links[0].m.clock == 148500 && links[0].hz_seen >= 59 && links[0].hz_seen <= 61, "mode %u %u %u, %d Hz", links[0].m.hdisp, links[0].m.vdisp, links[0].m.clock, links[0].hz_seen);
        CHECK(R(D->be) == (1u << 28 | 3u << 16 | 0x200), "BE %08x", R(D->be));
        CHECK((R(D->hdmi) & 0x3100001F) == 0x19, "HDMI_CONTROL %08x", R(D->hdmi));
        check_avi(1, 16);
        uint32_t cb = 0; for (unsigned q = 0; q < sizeof crefs / sizeof crefs[0]; q++) if (!strcmp(crefs[q].dcn, X->dcn)) cb = crefs[q].c1;
        CHECK(!R((0x34C0 + 0x1EDE) * 4), "encoder memory on");
        CHECK(cb && R(cb) == 1, "CTL0 %x %08x", cb, R(cb));
        CHECK((R(D->vbi) & 0x1031) == 0x31 && (R(D->info0) & 0x30) == 0x30 && (R(D->info1) & 0x3F00) == 0x200 && (R(D->ainfo) & 0x80) && !(R(D->gc) & 1), "packets");
        CHECK((R(D->apkt) & 0x30) == 0x10 && (R(D->acrp) & 0x80001100) == 0x1000 && R(D->acr48_0) == 148500u << 12 && R(D->acr48_1) == 6144, "ACR %08x %08x", R(D->acr48_0), R(D->acr48_1));
        CHECK((R(D->afmt) & 1) && R(D->src) == 1 && (R(D->pkt) & 0x04000001) == 0x04000001 && (R(D->pkt2) & 0x1000FF01) == 0x300, "AFMT %08x %08x %08x", R(D->src), R(D->pkt), R(D->pkt2));
        CHECK((R(X->dtosrc) & 0x37) == 1 && R(X->phase) == 240000 && R(X->module) == 1485000, "DTO %08x %u %u", R(X->dtosrc), R(X->phase), R(X->module));
        CHECK(ep[1][0x54] == 0x80000000 && (ep[1][0x25] & 0x3007F) == 0x10001 && ep[1][0x28] == 0x07070701 && !ep[1][0x29], "endpoint %08x %08x %08x", ep[1][0x54], ep[1][0x25], ep[1][0x28]);
        CHECK(ep[1][0x3A] == 0x12342D4C && ep[1][0x3B] == 8 && ep[1][0x3D] == 0x800 && !memcmp(&ep[1][0x3E], "TEST TV", 8), "sink info %08x", ep[1][0x3A]);
        CHECK(rescans == 1 && !asleep && !others, "one rescan, audio woken, the NVIDIA card left alone");
        CHECK(!wrote(X->otg0_h & ~0xFFFu, X->frame + 0x600), "timing not touched");
        for (int p = 0; p < 6; p++) CHECK(R(X->ddc1 + p * 16) == 0x10000 && !R(X->ddc1 + p * 16 + 8), "DDC pins put back");
        CHECK(set("COLORTEST") == 0 && (gsp[1][1] >> 8 & 0xFF) == 0x50, "color test %08x", gsp[1][1]); CHECK(set("colortest") == 0, "off"); check_avi(1, 16);
        CHECK(set("OFF") == 0 && !R(cb) && R((0x34C0 + 0x1EDE) * 4) == 0x1800 && R(D->be) == (1u << 28 | 2u << 16 | 0x200) && R(D->hdmi) == 0x01000006 && !(R(D->gen0) & 3) && !(R(D->pkt) & 1) && !(ep[1][0x54] & 0x80000000) && rescans == 2, "off");
        CHECK(set("on") == 0 && links[0].on && (R(D->be) >> 16 & 7) == 3, "on again");
        if (!i) {
            ctl_fn(VMD_CTL_STATUS, buf, sizeof buf); printf("--- status:\n%s\n", buf);
            CHECK(strstr(buf, "Cezanne") && strstr(buf, "TEST TV"), "status");
            set("REGS");
            nverb = 0; quirk_got->codec(0x10DE009F, 4, k_verb); CHECK(!nverb, "NVIDIA's codec left alone");
            quirk_got->codec(0x1002AA01, 0, k_verb); CHECK(!nverb, "only pins");
            for (int rev = 0; rev < 2; rev++) for (int q = 0; q < 4; q++) {
                memset(slot, 0xEE, sizeof slot); codec_rev = rev ? 0x100700 : 0x100200;
                quirk_got->codec(0x1002AA01, 5, k_verb);
                CHECK(slot[0x77] == 1 && !slot[0x78] && !slot[0x79] && !slot[0x7A], "even slots %02x %02x %02x %02x", slot[0x77], slot[0x78], slot[0x79], slot[0x7A]);
                if (slot[0x89]) CHECK(rev && slot[0x85] == 0x11 && !slot[0x86] && !slot[0x87] && !slot[0x88], "odd slots");
                else CHECK(slot[0x85] == 0xEE && !rev, "pairs only on an old one (%d %d)", rev, q);
                CHECK(slot[0x70] == (rev ? 180 : 0xEE), "converters' ramp rate %u", slot[0x70]);
            }
            codec_rev = 0;
            ep[1][0x54] = ep[1][0x25] = 0; R(D->pkt) = 0;         /* a controller reset that takes it all */
            quirk_got->codec(0x1002AA01, 0, k_verb);
            CHECK(ep[1][0x54] == 0x80000000 && (ep[1][0x25] & 0x3007F) == 0x10001 && (R(D->pkt) & 0x04000001) == 0x04000001, "on again after a reset");
        }
    }

    /* ---- 4K: 60 and 30 Hz have the same totals; the firmware's HDMI mode, scrambling and AVI kept */
    for (int hz = 30; hz <= 60; hz += 30) {
        card("2.1.0", 0x1638); monitor(1, "4K TV", 2, 1, 1); light(1, 1, 1, 3, 1);
        uint32_t t = X->otg1_h - X->otg0_h;
        R(X->otg0_h + t) = 4399; R(X->vtotal + t) = 2249; R(X->hblank + t) = 384u << 16 | 4224; R(X->vblank + t) = 82u << 16 | 2242;
        frame_us[1] = 1000000u / (uint32_t)hz; R(X->d[1].hdmi) = 0x1F; R(X->d[1].gen0) = 3; nw = 0;
        CHECK(vmd_module.init(&kapi) == 0 && links[0].on && links[0].m.clock == (hz == 60 ? 594000 : 297000), "4K%d: %u", hz, links[0].m.clock);
        CHECK(R(X->d[1].hdmi) == 0x1F && R(X->d[1].gen0) == 3 && !gsp[1][0], "the firmware's HDMI_CONTROL and AVI kept");
        CHECK(!wrote(X->d[1].be_en, X->d[1].be_en + 4), "HDMI already: no restart");
        CHECK(R(X->module) == (hz == 60 ? 5940000u : 2970000u), "DTO module %u", R(X->module));
        set("off"); CHECK((R(X->d[1].be) >> 16 & 7) == 3 && R(X->d[1].gen0) == 3, "off: still HDMI");
    }
    /* ---- HDMI mode without an AVI: ours; a mode only the measured rate gives */
    card("2.1.0", 0x1638); monitor(0, "ONE", 2, 1, 1); light(0, 0, 0, 3, 0); R(X->otg0_h) = 2079; R(X->vtotal) = 1110; frame_us[0] = 13340;
    CHECK(vmd_module.init(&kapi) == 0 && links[0].on && (gsp[0][0] & 0xFF) == 0x82, "our AVI");
    CHECK(links[0].m.clock > 168000 && links[0].m.clock < 178000, "75 Hz: %u kHz", links[0].m.clock);
    /* ---- frame counter stands: 60 Hz */
    card("2.1.0", 0x1638); monitor(0, "ONE", 2, 1, 1); light(0, 0, 0, 3, 0); frame_us[0] = 0;
    CHECK(vmd_module.init(&kapi) == 0 && links[0].on && links[0].m.clock == 148500, "no counter");
    /* ---- two HDMI monitors: told apart by the hot plug pins, an endpoint each; a third EDID block */
    card("2.1.0", 0x1638); monitor(0, "ONE", 3, 1, 1); monitor(1, "TWO", 2, 1, 1); light(0, 1, 0, 2, 0); light(1, 0, 1, 2, 1);
    CHECK(vmd_module.init(&kapi) == 0 && nlinks == 2 && links[0].on && links[1].on && links[0].ep == 1 && links[1].ep == 0, "two");
    CHECK(!memcmp(&ep[1][0x3E], "ONE", 4) && !memcmp(&ep[0][0x3E], "TWO", 4) && rescans == 1 && (R(X->dtosrc) & 7) == 0, "each its own");
    /* ---- endpoint of its number not wired: another */
    card("2.1.0", 0x1638); monitor(1, "TV", 2, 1, 1); light(1, 1, 1, 2, 1); ep[1][0x56] = 0x585600F0;
    CHECK(vmd_module.init(&kapi) == 0 && links[0].ep == 0 && R(X->d[1].src) == 0, "endpoint %d", links[0].ep);
    /* ---- left alone: DisplayPort, a DVI monitor, no EDID in DVI mode, nothing lit, no audio function */
    card("2.1.0", 0x1638); monitor(1, "DP", 2, 1, 1); light(1, 1, 1, 0, 1);
    CHECK(vmd_module.init(&kapi) == 0 && !nlinks && !rescans, "DisplayPort");
    card("2.1.0", 0x1638); monitor(1, "DVI", 1, 0, 0); light(1, 1, 1, 2, 1);
    CHECK(vmd_module.init(&kapi) == 0 && !links[0].on && !wrote(X->d[0].fe & ~0xFFu, X->d[1].fe + 0x400), "DVI: nothing written");
    card("2.1.0", 0x1638); light(1, 1, 1, 2, 1);
    CHECK(vmd_module.init(&kapi) == 0 && !links[0].on, "no EDID");
    CHECK(set("on force") == 0 && links[0].on && ep[1][0x28] == 0x07010701, "force");
    card("2.1.0", 0x1638); CHECK(vmd_module.init(&kapi) == 0 && !nlinks, "dark");
    card("2.1.0", 0x1638); no_audio_fn = 1; monitor(1, "TV", 2, 1, 1); light(1, 1, 1, 2, 1);
    CHECK(vmd_module.init(&kapi) == 0 && !links[0].on && (R(X->d[1].be) >> 16 & 7) == 2, "no audio function");
    /* ---- the card doesn't take it */
    card("2.1.0", 0x1638); refuse_be = 1; monitor(1, "TV", 2, 1, 1); light(1, 1, 1, 2, 1);
    CHECK(vmd_module.init(&kapi) == 0 && !links[0].on && !(ep[1][0x54] >> 31) && !rescans, "refused: undone");
    /* ---- not one it knows (an HD 7970: DCE 6) */
    card("2.1.0", 0x6798); CHECK(vmd_module.init(&kapi) == VMD_ERR_NODEV && !nw, "Tahiti: refused, nothing written");

    /* ---- the screen taken over from the NVIDIA card, and scaled; every version */
    for (unsigned i = 0; i < sizeof v / sizeof v[0]; i++) {
        static uint32_t was[2][256], is[256];
        card(v[i].dcn, v[i].dev);
        monitor(1, "TEST TV", 2, 1, 1); light(1, 1, 1, 2, 1); plane(1, 1920, 1080, 1920, 0x100000);
        CHECK(vmd_module.init(&kapi) == 0 && sc && !planes_wr, "a scaler, the picture not touched");
        snap(was[1], 1);
        CHECK(sc->show(0, 0, 640, 400, 240, 0, 1440, 1080) != 0 && !planes_wr, "vmdos is on the NVIDIA card: not ours to scale");
        CHECK(set("SCREEN") == 0 && scr.phys == 0x7C00100000ull && scr.w == 1920 && scr.h == 1080 && scr.pitch == 7680 && scr.bpp == 32 && scr.rpos == 16 && !scr.bpos && !planes_wr, "taken: %llx %ux%u", (unsigned long long)scr.phys, scr.w, scr.h);
        CHECK(nuse == 1 && used.bus == 8 && used.fn == 1, "the sound goes with it");
        CHECK(set("screen") == 0 && scr.phys == 0x7C00100000ull, "again: there already");
        CHECK(sc->show(0, 0, 640, 400, 240, 0, 1440, 1080) == 0 && shown[1][0] == 0 && shown[1][1] == (400u << 16 | 640) && shown[1][2] == 240 && shown[1][3] == (1080u << 16 | 1440) && shown[1][4] == 1, "scaled %x %x %x", shown[1][1], shown[1][2], shown[1][3]);
        if (!i) { set("PLANES"); CHECK(set("REPORT") == 0, "report"); }
        CHECK(sc->show(0, 0, 720, 400, 240, 0, 1440, 1080) == 0 && shown[1][1] == (400u << 16 | 720), "another mode");
        CHECK(sc->show(0, 0, 1920, 1080, 0, 0, 1920, 1080) == 0, "off"); snap(is, 1);
        CHECK(!memcmp(is, was[1], sizeof is), "every register as it was");
        starves = 1; whys[0] = 0;
        CHECK(sc->show(0, 0, 640, 480, 240, 0, 1440, 1080) != 0 && !sc_on && whys[0], "it runs dry: refused"); snap(is, 1);
        CHECK(!memcmp(is, was[1], sizeof is), "and undone");
        starves = 0; frame_us[1] = 0; CHECK(sc->show(0, 0, 640, 480, 240, 0, 1440, 1080) != 0, "the timing stands: refused");
        CHECK(set("screen off") == 0 && scr.phys == nv_screen.phys && scr.w == 2560 && nuse == 3 && !used.bus, "back on the NVIDIA card, and the sound");
    }
    /* ---- booted on the Radeon, two monitors with the same picture; the firmware scaling 1280x720 up */
    card("2.1.0", 0x1638); light(0, 0, 0, 3, 0); light(1, 1, 1, 0, 1); plane(0, 1280, 720, 1280, 0); plane(1, 1280, 720, 1280, 0);
    scr = (struct vmd_screen){ 0x7C00000000ull, 1280, 720, 5120, 32, 16, 8, 0 };
    vmd_module.init(&kapi);
    CHECK(set("screen") == 0 && !moved, "there already");
    CHECK(sc->show(0, 0, 640, 400, 160, 0, 960, 720) == 0 && shown[0][2] == 240 && shown[0][3] == (1080u << 16 | 1440) && shown[1][3] == shown[0][3], "both, through the firmware's scaling: %x %x", shown[0][2], shown[0][3]);
    /* ---- two pictures blended: left alone. The one output on, its surface not where the firmware said: still that one */
    card("2.1.0", 0x1638); fw_bot = 2; fw_mix = 3; light(1, 1, 1, 2, 1); plane(1, 1920, 1080, 1920, 0); fw_bot = fw_mix = 0;
    scr = (struct vmd_screen){ 0x7C00000000ull, 1920, 1080, 7680, 32, 16, 8, 0 };
    vmd_module.init(&kapi); whys[0] = 0;
    CHECK(sc->show(0, 0, 640, 400, 240, 0, 1440, 1080) != 0 && !planes_wr && whys[0], "blended: refused");
    R(Y->top1 + 12) = 0; scr.phys += 0x200000;
    CHECK(sc->show(0, 0, 640, 400, 240, 0, 1440, 1080) == 0, "the only output");
    /* ---- samples restarted once the stream runs */
    monitor(1, "TV", 2, 1, 1); R(X->d[1].apkt) = 0; CHECK(set("on") == 0 && (R(X->d[1].apkt) & 0x1F0030) == 0x30010, "audio packets a line %08x", R(X->d[1].apkt));
    { struct vmd_pci nv = { 1, 0, 1 }, us = { 8, 0, 1 }; int w = nw; start_fn(&nv); CHECK(nw == w, "another card's stream"); start_fn(&us); CHECK(nw > w && (R(X->d[1].pkt) & 0x800801) == 0x801, "samples on"); }
    ctl_fn(VMD_CTL_STATUS, buf, sizeof buf); CHECK(strstr(buf, "samples: none counted") && !R(X->d[1].pkt - 32), "the sample check, off after"); printf("--- %s\n", buf);
    { uint32_t fe = R(X->d[1].fe), be = R(X->d[1].be); nw = 0;
      CHECK(set("on") == 0 && links[0].on && R(X->d[1].be_en) == 1 && R(X->d[1].fe) == fe && (R(X->d[1].be) >> 16 & 7) == 3 && R(X->d[1].be) == be && (R(X->d[1].pkt) & 1) && wrote(X->d[1].be_en, X->d[1].be_en + 4) == 2, "restarted");
      nw = 0; CHECK(set("on NORESTART") == 0 && !wrote(X->d[1].be_en, X->d[1].be_en + 4), "not when told so");
      struct vmd_pci us = { 8, 0, 1 }; sound_fn(&us); CHECK(set("on") == 0, "on"); }
    set("off"); CHECK(!R(X->d[1].apkt) && !R(X->d[1].info0), "as it was");
    /* ---- surfaces it can't use: tiled, 10 bits a color, out of the CPU's reach; nothing lit */
    for (int k = 0; k < 4; k++) {
        card("2.1.0", 0x1638); if (k < 3) { light(1, 1, 1, 2, 1); plane(1, 1920, 1080, 1920, k == 2 ? 0x10000000 : 0); }
        if (k == 0) R(Y->tiling) = 9;
        if (k == 1) R(Y->scfg) = 10;
        vmd_module.init(&kapi);
        CHECK(set("screen") != 0 && scr.phys == nv_screen.phys, "refused (%d)", k);
    }

    dce_tests();
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
