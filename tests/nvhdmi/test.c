/* Host test for modules/nvhdmi: the module's own source on a fake NVIDIA
   card: a register file, a PROM with a VBIOS (IFR header, legacy and UEFI
   images, DCB 4.1), monitors that answer on the DDC pins clock by clock,
   and an HD Audio codec that keeps the ELD it is given. Register addresses
   are written out here, from nouveau, not taken from the module's tables. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>
#include "vmdlib.h"                     /* its names are libc's; only the declarations */

static int hidden, has_bar = 1, rescans, pci_bad;
static uint32_t gpu_id = 0x250310DE;    /* RTX 3060 (GA106) */
static int gone_hdmi_ctrl;              /* HDMI_CTRL doesn't take writes */

static void k_log(const char *f, ...) { va_list ap; va_start(ap, f); vprintf(f, ap); va_end(ap); }
static void k_logv(const char *f, __builtin_va_list ap) { vprintf(f, ap); }
static uint32_t reg[8 << 18];
static uint64_t now_us;
static void k_udelay(uint32_t us) { now_us += us; }
static uint32_t k_pci_read(const struct vmd_pci *d, int off)
{
    if (off > 0xFC) pci_bad++;                                /* CF8h/CFCh can't reach it */
    if (d->bus != 1 || d->dev || d->fn > 1) return 0xFFFFFFFF;
    if (d->fn == 0) return off == 0 ? gpu_id : off == 8 ? 0x030000A1 : off == 0x10 ? 0xDE000000 : off == 0x14 ? 0xC : off == 0x18 ? 0x40 : 0;   /* BAR 1 at 40_00000000h */
    if (hidden && !(reg[0x88488 / 4] & (1u << 25))) return 0xFFFFFFFF;
    return off == 0 ? 0x228E10DE : off == 8 ? 0x040300A1 : off == 0x10 ? (has_bar ? 0xDF080000 : 0) : 0;
}
static void k_pci_write(const struct vmd_pci *d, int off, uint32_t v) { (void)d; (void)v; if (off > 0xFC) pci_bad++; }
static volatile void *k_map_bar(const struct vmd_pci *d, int bar, uint32_t len) { (void)d; (void)bar; return len == 8 << 20 ? reg : 0; }
static int (*ctl_fn)(int, void *, unsigned);
static int k_set_control(int (*fn)(int, void *, unsigned)) { ctl_fn = fn; return 0; }
static int k_rescan(void) { rescans++; return 3; }
static volatile uint32_t tk;
static const struct vmd_scaler *sc;
static int k_scaler(const struct vmd_scaler *s) { sc = s; return 0; }
static struct vmd_screen scr = { 0x4000000000ull, 1920, 1080, 7680, 32, 16, 8, 0 };
static int k_screen(struct vmd_screen *now, const struct vmd_screen *to) { if (now) *now = scr; return to ? -1 : 0; }
static char whys[64];
static void k_why(const char *s) { snprintf(whys, sizeof whys, "%s", s); if (strlen(s) > 32) { printf("FAIL: too long for the note: %s\n", s); exit(1); } }
static uint8_t pagemem[8192] __attribute__ (( aligned(4096) ));
static void *k_page(uint32_t n) { return n <= 4096 ? pagemem : 0; }
static struct vmd_kapi kapi = { sizeof(struct vmd_kapi), VMD_ABI, k_log, k_logv, k_page, 0, k_udelay, &tk,
    k_pci_read, k_pci_write, k_map_bar, 0, 0, 0, 0, 0, 0, k_set_control, 0, k_rescan, k_scaler, k_screen, k_why, 0, 0 };
const struct vmd_kapi *K;
int vmdlib_init(const struct vmd_kapi *k, uint32_t h) { (void)h; K = k; return 0; }
void vmdlib_exit(void) {}

static uint32_t wlog[60000][2]; static int nw;
uint32_t test_rd(uint32_t r);
void test_wr(uint32_t r, uint32_t v);
#include "nvhdmi/nvhdmi.c"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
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

/* a DDC port shared with DP AUX answers only with its pad switched to I2C */
static int shared_pad[16];              /* pad + 1; 0: none */
static uint32_t pad_base = 0xD970;
static int ddc_on(int p) { return mon[p].present && (!shared_pad[p] ||
    ((R(pad_base + 0x50 * (shared_pad[p] - 1)) & 0xC003) == 0xC001 && !(R(pad_base + 0xC + 0x50 * (shared_pad[p] - 1)) & 1))); }

static uint8_t codec_eld[8][4][0x60];

/* ---- the core channel (Volta on): what is pushed goes to the assembly
   state, an update puts that on the screen (armed), after the driver has
   answered the supervisors if a mode's registers changed or it likes to */
static struct { int on, wipe, supers, step, dead, hang, stands, updates, other, modes, refuse; uint32_t get; } cc;
static int is_time(uint32_t m) { m &= ~0xC00u; return m == 0x2004 || m == 0x200C || m == 0x2028 || (m >= 0x2064 && m <= 0x2070); }
static int time_changes(int h) { for (uint32_t m = 0x2000; m < 0x2400; m += 4) if (is_time(m) && R(0x680000 + h * 0x400 + m) != R(0x688000 + h * 0x400 + m)) return 1; return 0; }
/* what head h's pixel PLL gives, Hz: from its registers (nouveau) */
static double vpll_hz(int h)
{
    uint32_t v = R(0xEF04 + h * 0x40); int amp = R(0) >> 20 >= 0x170;
    double n = amp ? R(0xEF18 + h * 0x40) >> 16 : v >> 8 & 0xFF; int16_t f = (int16_t)(amp ? R(0xEF18 + h * 0x40) : R(0xEF10 + h * 0x40) >> 16);
    return 27e6 * (n + (f + 4096) / 8192.0) / (v & 0xFF) / (v >> 16);
}
static int is_view(uint32_t m) { m &= ~0xC00u; return m == 0x2014 || m == 0x2030 || (m >= 0x2048 && m < 0x2050) || m == 0x2058 || m == 0x205C; }
static void exception(uint32_t m, uint32_t v, uint32_t code) { R(0x611020) = 0x80002000u | m >> 2; R(0x611024) = v; R(0x611028) = code; }
static void core_update(void)
{
    cc.updates++;
    for (int h = 0; h < 4; h++) if (R(0x682064 + h * 0x400) && time_changes(h)) {
        double hz = R(0x68200C + h * 0x400);
        if (cc.refuse && hz < 148e6) { exception(0x2064, 0, 3); return; }
        CHECK(vpll_hz(h) > hz * 0.9995 && vpll_hz(h) < hz * 1.0005, "head %d's PLL gives %.0f Hz, not %.0f", h, vpll_hz(h), hz);
        CHECK(R(0x68200C + h * 0x400) == R(0x682028 + h * 0x400), "clock bound");
        cc.modes++;
    }
    for (int h = 0; h < 4; h++) {
        uint32_t b = 0x682000 + h * 0x400, in = R(b + 0x4C), out = R(b + 0x58), adj = R(b + 0x5C);
        if (!R(b + 0x64)) continue;
        int w = (int)(R(b + 0x70) & 0x7FFF) - (int)(R(b + 0x6C) & 0x7FFF), hh = (int)(R(b + 0x70) >> 16) - (int)(R(b + 0x6C) >> 16);
        int ow = out & 0x7FFF, oh = out >> 16, x = (w - ow) / 2 + (int16_t)adj, y = (hh - oh) / 2 + (int16_t)(adj >> 16);
        if (x < 0 || y < 0 || x + ow > w || y + oh > hh) { exception(0x2058, out, 1); return; }
        if ((oh > (int)(in >> 16) || ow > (int)(in & 0x7FFF)) && !(R(b + 0x30) & 0x100)) { exception(0x2030, R(b + 0x30), 2); return; }
    }
    for (uint32_t m = 0x208; m < 0x4000; m += 4) {
        if (R(0x680000 + m) != R(0x688000 + m) && !is_view(m) && !(want_modes && is_time(m)) && m != 0x218 && m != 0x21C) { cc.other++; printf("armed %04x: %08x -> %08x\n", m, R(0x688000 + m), R(0x680000 + m)); }
        R(0x688000 + m) = R(0x680000 + m);
    }
}
static void core_run(uint32_t put_)
{
    if (!cc.on || cc.hang) return;
    const uint32_t *q = (const uint32_t *)(uintptr_t)((uint64_t)(R(0x610B24) & ~3u) << 8);
    CHECK((void *)q == (void *)pagemem && (R(0x610B24) & 3) == 3 && !R(0x610B20) && R(0x610B28) == 1, "push buffer address %08x", R(0x610B24));
    for (int guard = 0; cc.get != put_; guard++) {
        uint32_t h = q[cc.get / 4];
        if (guard > 2000) { CHECK(0, "ran past PUT"); return; }
        if (h >> 29 == 1) { cc.get = h & 0xFFC; continue; }
        uint32_t n = h >> 18 & 0x3FF, m = h & 0x3FFC;
        cc.get += 4;
        CHECK(!(h >> 29) && n, "header %08x at %x", h, cc.get - 4);
        for (; n; n--, m += 4, cc.get += 4) {
            CHECK(cc.get < 4096, "past the page");
            if (m == 0x200) { if (cc.supers || time_changes(0) || time_changes(1)) { cc.step = 1; R(0x611860) = 1; } else core_update(); }
            else R(0x680000 + m) = q[cc.get / 4];
        }
    }
}

uint32_t test_rd(uint32_t r)
{
    if (r & 3 || r >= sizeof reg) { CHECK(0, "read of %x", r); return 0; }
    if (r >= 0xD014 && r < 0xD014 + 0x200 && ((r - 0xD014) & 0x1F) == 0) {
        int p = (r - 0xD014) / 0x20;
        uint32_t v = R(r) & 7;
        if (v & 1) v |= 0x10;
        if ((v & 2) && (!ddc_on(p) || mon[p].drive)) v |= 0x20;
        return v;
    }
    if (r == 0x610630) return cc.on ? (cc.step || cc.hang ? 0xC : 0xB) << 16 : 7 << 16;
    if (r == 0x680004) return cc.get;
    if (r >= 0x616330 && r < 0x618330 && (r & 0x7FF) == 0x330) return cc.stands ? 7 : (uint32_t)(now_us / 15) % 1125;
    if (r >= 0x300000 && r < 0x400000 && (R(0x88050) & 1)) return 0xFFFFFFFF;     /* shadowed */
    return R(r);
}
void test_wr(uint32_t r, uint32_t v)
{
    if (r & 3 || r >= sizeof reg) { CHECK(0, "write of %x", r); return; }
    if (nw < 60000) { wlog[nw][0] = r; wlog[nw][1] = v; nw++; }
    if (r == 0x6165C0 && gone_hdmi_ctrl) return;
    if (r == 0x611860) { R(r) &= ~v; return; }                /* written ones go */
    if (r == 0x611020) { R(r) = 0; return; }
    if (r == 0x6107A8 && (v >> 31) && cc.step) {
        CHECK(!R(0x611860), "supervisor %d let go before its event", cc.step);
        if (cc.step == 3) { cc.step = 0; core_update(); } else {
            R(0x611860) = 1u << cc.step++;
            for (int h = 0; h < 4; h++) R(0x6107AC + 4 * h) = time_changes(h) ? 0x11000 : 0;
        }
        return;
    }
    if (r == 0x6254E8) { R(r) = v & 1 ? v : v & ~2u; return; }
    if (r == 0x6104E0 && v == 0x13) {
        CHECK(!(R(0x6254E8) & 2), "taken from the firmware first");
        cc.on = !cc.dead; cc.get = R(0x680000);
        for (uint32_t m = 0x208; m < 0x4000; m += 4) R(0x680000 + m) = cc.wipe ? 0 : R(0x688000 + m);
    }
    CHECK(r < 0x688000 || r >= 0x690000, "write of the armed state %x", r);
    if (r >= 0xEF00 && r < 0xF000) CHECK(cc.step == 2 || cc.refuse, "PLL written at step %d", cc.step);   /* the 2nd supervisor; or put back after a refusal */
    R(r) = v;
    if (r == 0x680000) core_run(v);
    if (r >= 0xD014 && r < 0xD014 + 0x200 && ((r - 0xD014) & 0x1F) == 0) {
        int p = (r - 0xD014) / 0x20;
        if (ddc_on(p)) slave(&mon[p], v & 1, v >> 1 & 1);
    }
    if (r >= 0x10EC00 && r < 0x10EC00 + 0x180 && ((r - 0x10EC00) % 0x30) < 0x10) {
        int s = (r - 0x10EC00) / 0x30, h = ((r - 0x10EC00) % 0x30) / 4;
        if ((v >> 8) < 0x60) codec_eld[s][h][v >> 8] = v & 0xFF;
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

/* ---- the VBIOS */
static uint8_t *prom = (uint8_t *)&reg[0x300000 / 4];
static void p16(uint32_t o, uint32_t v) { prom[o] = (uint8_t)v; prom[o + 1] = (uint8_t)(v >> 8); }
static void p32(uint32_t o, uint32_t v) { p16(o, v); p16(o + 2, v >> 16); }
/* TMDS on SOR macro 0 (HDMI, CCB 0: DDC port 3, pad 2) and macro 2 (CCB 1: port 5), a DP output before them */
static void vbios(int ifr, int ccbver)
{
    memset(prom, 0xFF, 0x100000);
    uint32_t b = 0;
    if (ifr == 1) { p32(0, 0x4947564E); p32(4, 0x00000100 | 0x40 << 16); p32(0x44, 0x9400); b = 0x9400; }
    if (ifr == 3) { p32(0, 0x4947564E); p32(4, 0x300); p32(8, 0x80); p32(0x80, 0x200); p32(0x1200, 0x44524652); p32(0x1208, 0x9400); b = 0x9400; }
    memset(prom + b, 0, 0x20000);
    p16(b, 0xAA55); p16(b + 0x18, 0x40);
    p32(b + 0x40, 0x52494350); p16(b + 0x4A, 0x18); p16(b + 0x50, 0x10); prom[b + 0x54] = 0;     /* 8 KiB */
    uint32_t u = b + 0x2000;
    p16(u, 0xAA55); p16(u + 0x18, 0x40);
    p32(u + 0x40, 0x52494350); p16(u + 0x4A, 0x18); p16(u + 0x50, 0x10); prom[u + 0x54] = 3;     /* UEFI, 8 KiB */
    uint32_t x = u + 0x2000;
    p16(x, 0xAA55); p16(x + 0x18, 0x40);
    p32(x + 0x40, 0x52494350); p16(x + 0x4A, 0x18); p16(x + 0x50, 0x10); prom[x + 0x54] = 0xE0; prom[x + 0x55] = 0x80;
    /* the DCB is pointed to past the first image: it's in the E0h one */
    p16(b + 0x36, 0x2100);
    uint32_t d = x + 0x100;
    prom[d] = 0x41; prom[d + 1] = 0x23; prom[d + 2] = 16; prom[d + 3] = 8; p16(d + 4, 0x2300); p32(d + 6, 0x4EDCBDCB);
    uint32_t e = d + 0x23;
    p32(e, 0x02000F06 | 2 << 4); p32(e + 4, 0x00000010);       /* DP, CCB 2 */
    p32(e + 8, 0x01000F02 | 0 << 4); p32(e + 12, 0x00000010);   /* TMDS, macro 0, link A, CCB 0 */
    p32(e + 16, 0x04000F02 | 1 << 4); p32(e + 20, 0x00000010);  /* TMDS, macro 2, link A, CCB 1 */
    p32(e + 24, 0x0000000E);
    uint32_t c = x + 0x300;
    prom[c] = (uint8_t)ccbver; prom[c + 1] = 5; prom[c + 2] = 16; prom[c + 3] = 4;
    if (ccbver >= 0x41) { p32(c + 5, 3 | 2 << 5); p32(c + 9, 5 | 31 << 5); p32(c + 13, 31 | 4 << 5); }
    else { p32(c + 5, 0x05000000 | 3 | (2 << 1 | 1) << 8); p32(c + 9, 0x05000000 | 5); p32(c + 13, 0x06000000 | 31 | 4 << 5); }
}

/* ---- the card as the firmware leaves it: SOR s on head h, 1080p60 */
static void light(int gv, int s, int h, int proto)
{
    if (gv) {
        R(0x688300 + s * 0x20) = (uint32_t)proto << 8 | 1u << h;
        uint32_t b = 0x68A000 + h * 0x400;
        R(b + 0x4C) = R(b + 0x58) = 1080u << 16 | 1920; R(b + 0x30) = 0x1014; R(b + 0x14) = 0x11; R(b + 0x04) = 0x40;
        R(0x689000 + h * 0x100) = h; R(b + 0x78) = 0x123;
        R(b + 0x64) = 1125u << 16 | 2200; R(b + 0x6C) = 40u << 16 | 191; R(b + 0x70) = 1120u << 16 | 2111; R(b + 0x0C) = 148500000;
    } else {
        R(0x640200 + s * 0x20) = (uint32_t)proto << 8 | 1u << h;
        uint32_t b = 0x640400 + h * 0x300;
        R(b + 0x14) = 1125u << 16 | 2200; R(b + 0x1C) = 40u << 16 | 191; R(b + 0x20) = 1120u << 16 | 2111; R(b + 0x50) = 148500000;
    }
}
static void card(uint32_t boot0, int ifr, int ccbver)
{
    memset(reg, 0, sizeof reg); memset(codec_eld, 0xEE, sizeof codec_eld); memset(mon, 0, sizeof mon); memset(shared_pad, 0, sizeof shared_pad);
    memset(&cc, 0, sizeof cc); memset(pagemem, 0, sizeof pagemem); sc = 0; push = 0; put = 0; core_ours = core_failed = sc_on = nsc = 0;
    scr.phys = 0x4000000000ull; scr.w = 1920; scr.h = 1080;
    R(0x6254E8) = 3;
    R(0) = boot0; R(0x88050) = 1; R(0x88488) = 1u << 25; R(0x8A15C) = 0x0F;
    R(0x610060) = 0x0F0F; R(0x612004) = 0x0F0F;
    for (int p = 0; p < 16; p++) R(0xD014 + p * 0x20) = 7;
    vbios(ifr, ccbver);
    shared_pad[3] = 3;                                        /* DDC port 3 is on pad 2, left on AUX */
    pad_base = (boot0 >> 20 & 0x1FF) >= 0x120 ? 0xD970 : 0xE500;
    R(pad_base + 2 * 0x50) = 0x0002;
    hidden = 0; has_bar = 1; gone_hdmi_ctrl = 0;
    want_port = -1; want_force = 0; nlinks = 0; ctl_fn = 0; rescans = 0; nw = 0; pci_bad = 0;
}
/* the VBIOS's PLL limits (BIT 'C', table 4.0 or 5.0), head h's PLL at 148.5 MHz, more modes in the EDID */
static void plls(int ver, int h)
{
    uint32_t b = 0x9400, t = b + 0x900, bit = b + 0x700;     /* (card(.., 1, ..)'s first image) */
    memcpy(prom + bit, "\xFF\xB8" "BIT", 6); prom[bit + 9] = 6; prom[bit + 10] = 2;
    prom[bit + 12] = 'i'; prom[bit + 18] = 'C'; prom[bit + 19] = 2; p16(bit + 20, 4); p16(bit + 22, 0x880); p32(b + 0x880, 0x900);
    prom[t] = (uint8_t)ver; prom[t + 1] = 4; prom[t + 2] = ver == 0x40 ? 11 : 19; prom[t + 3] = 5;
    for (int i = 0; i < 5; i++) {
        uint32_t e = t + 4 + i * prom[t + 2], d = ver == 0x40 ? b + 0xA00 + i * 16 : e + 5;
        prom[e] = i ? 0x7F + i : 1; p16(e + (ver == 0x40 ? 9 : 1), 27); if (ver == 0x40) p16(e + 1, 0xA00 + i * 16);
        p16(d, 1500); p16(d + 2, 3000); p16(d + 4, 13); p16(d + 6, 38);
        prom[d + 8] = 1; prom[d + 9] = 255; prom[d + 10] = 8; prom[d + 11] = 255; prom[d + 12] = 1; prom[d + 13] = 63;
    }
    uint32_t f = (uint32_t)(uint16_t)(0 - 4096);             /* 27 * 110 / 20 = 148.5 */
    if (R(0) >> 20 >= 0x170) { R(0xEF04 + h * 0x40) = 20 << 16 | 1; R(0xEF18 + h * 0x40) = 110 << 16 | f; }
    else { R(0xEF04 + h * 0x40) = 20 << 16 | 110 << 8 | 1; R(0xEF10 + h * 0x40) = f << 16; }
    mon[3].e[35] = 0x21; mon[3].e[36] = 0x08; memset(mon[3].e + 38, 1, 16); fix(mon[3].e);
}
static int set(const char *s) { static char b[2048]; strcpy(b, s); int r = ctl_fn(VMD_CTL_SET, b, sizeof b); printf("--- %s: %s\n", s, b); return r; }
static int wrote(uint32_t lo, uint32_t hi) { int n = 0; for (int i = 0; i < nw; i++) n += wlog[i][0] >= lo && wlog[i][0] < hi; return n; }

static void check_avi(uint32_t a, int vic)
{
    uint8_t f[17]; uint32_t h = R(a + 8), l0 = R(a + 12), h0 = R(a + 16), l1 = R(a + 20), h1 = R(a + 24);
    for (int i = 0; i < 3; i++) f[i] = (uint8_t)(h >> 8 * i);
    for (int i = 0; i < 4; i++) { f[3 + i] = (uint8_t)(l0 >> 8 * i); f[10 + i] = (uint8_t)(l1 >> 8 * i); }
    for (int i = 0; i < 3; i++) { f[7 + i] = (uint8_t)(h0 >> 8 * i); f[14 + i] = (uint8_t)(h1 >> 8 * i); }
    uint8_t s = 0; for (int i = 0; i < 17; i++) s += f[i];
    CHECK(R(a) & 1, "AVI on");
    CHECK(!s && f[0] == 0x82 && f[1] == 2 && f[2] == 13 && f[4] == 0x10 && f[5] == 0x28 && f[6] == 8 && f[7] == vic,
          "AVI %02x %02x %02x %02x %02x %02x %02x %02x sum %02x", f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], s);
}

int main(void)
{
    char buf[2048];
    setvbuf(stdout, 0, _IOLBF, 0);

    /* ---- an RTX 3060: SOR 1 on head 0 feeds macro 0; the firmware lit it with DVI signaling */
    card(0xB76000A1 & 0x1FFFFFFF, 1, 0x41);
    monitor(3, "TEST TV", 2, 1, 1);
    light(1, 1, 0, 1); R(0x612308) = 2;                       /* macro 0 link A <- SOR 1 */
    CHECK(vmd_module.init(&kapi) == 0, "init");
    CHECK(chip == 0x176 && !strcmp(F->name, "Ampere"), "GA106: %03x %s", chip, F->name);
    CHECK(nlinks == 1 && links[0].on && links[0].sor == 1 && links[0].head == 0 && links[0].port == 3, "link %d on %d port %d", nlinks, links[0].on, links[0].port);
    CHECK(links[0].m.hdisp == 1920 && links[0].m.vdisp == 1080 && links[0].m.vic == 16, "mode %ux%u vic %u", links[0].m.hdisp, links[0].m.vdisp, links[0].m.vic);
    CHECK(R(0x6165C0) == (0x40000000 | 6 << 16 | 56), "HDMI_CTRL %08x", R(0x6165C0));   /* (280 - 56 - 18) / 32 */
    CHECK(R(0x6F00C0) == 1 && R(0x6F00CC) == 0x10 && R(0x6F0080) == 0x82000000, "GCP, ACR");
    check_avi(0x6F0000, 16);
    const uint8_t *eld = codec_eld[1][0];
    printf("ELD:"); for (int i = 0; i < 40; i++) printf(" %02x", eld[i]); printf("\n");
    CHECK(eld[0] == 0x10 && eld[2] == 8 && eld[4] == (3 << 5 | 7) && eld[5] == 0x20 && eld[7] == 1, "ELD header %u", eld[2]);
    CHECK(!memcmp(eld + 16, "\x4C\x2D\x34\x12", 4) && !memcmp(eld + 20, "TEST TV\x09\x07\x07\x15\x07\x50", 13), "ELD body");
    for (int i = 36; i < 0x60; i++) CHECK(!eld[i], "ELD cleared at %d", i);
    CHECK((R(0x10EC10 + 0x30) & 0x80000003) == 0x80000003, "presence, ELD valid %08x", R(0x10EC40));
    CHECK(rescans == 1, "rescans %d", rescans);
    CHECK(R(0x88050) == 1 && R(0xD014 + 3 * 0x20) == 7 && R(0xD970 + 2 * 0x50) == 2, "ROM shadow, DDC pins, pad put back");
    CHECK(!wrote(0x680000, 0x6F0000) && !wrote(0x610000, 0x616000) && !wrote(0x61C000, 0x620000) && !wrote(0x690000, 0x6A0000), "the picture isn't touched");
    CHECK(!pci_bad, "config space past FFh");
    ctl_fn(VMD_CTL_STATUS, buf, sizeof buf); printf("--- status:\n%s\n", buf);
    CHECK(strstr(buf, "Ampere") && strstr(buf, "TEST TV"), "status");
    set("REGS");
    CHECK(set("OFF") == 0 && !(R(0x6165C0) & 0x40000000) && !(R(0x6F0000) & 1) && !(R(0x10EC40) & 3) && rescans == 2, "off");
    CHECK(set("on") == 0 && links[0].on && (R(0x6165C0) & 0x40000000) && rescans == 3, "on again");
    { char small[60]; memset(small, 'Z', sizeof small); ctl_fn(VMD_CTL_STATUS, small, 50); CHECK(small[50] == 'Z' && memchr(small, 0, 50), "a small buffer"); }

    /* ---- the firmware had HDMI mode on and sent its own InfoFrame: kept; IFR version 3 */
    card(0x176000A1, 3, 0x41);
    monitor(3, "TEST TV", 2, 1, 1); light(1, 0, 1, 1); R(0x612308) = 1;
    R(0x6165C0 + 0x800) = 0x40050038; R(0x6F0400) = 0x101; R(0x6F0408) = 0x123;
    CHECK(vmd_module.init(&kapi) == 0 && links[0].on && links[0].head == 1, "head 1");
    CHECK(R(0x6F0408) == 0x123 && R(0x6F0400) == 0x101, "the firmware's AVI kept");
    CHECK((R(0x616528 + 0x800) & 0x70) == 0x10 && codec_eld[0][1][0] == 0x10 && (R(0x10EC14) & 3) == 3, "head 1's device entry and ELD");
    set("off");
    CHECK(R(0x6165C0 + 0x800) == 0x40050038 && (R(0x6F0400) & 1), "off: the firmware's HDMI mode back");

    /* ---- a block map and a third EDID block (segment pointer), an EDID on an unshared port */
    card(0x176000A1, 0, 0x41);
    monitor(5, "BIG TV", 3, 1, 1); light(1, 2, 0, 1); R(0x612308 + 4 * 0x80) = 3;
    CHECK(vmd_module.init(&kapi) == 0 && links[0].on && links[0].port == 5 && !strcmp(links[0].s.name, "BIG TV"), "3 blocks, port %d", links[0].port);

    /* ---- two HDMI monitors, and a DisplayPort one that isn't ours */
    card(0x176000A1, 1, 0x41);
    monitor(3, "ONE", 2, 1, 1); monitor(5, "TWO", 2, 1, 1);
    light(1, 0, 0, 1); light(1, 1, 1, 1); light(1, 3, 2, 8); R(0x612308) = 1; R(0x612308 + 4 * 0x80) = 2;
    CHECK(vmd_module.init(&kapi) == 0 && nlinks == 2 && links[0].on && links[1].on, "both on");
    CHECK(!memcmp(codec_eld[0][0] + 20, "ONE", 3) && !memcmp(codec_eld[1][1] + 20, "TWO", 3), "each its own ELD");
    CHECK(rescans == 1, "one rescan for both");

    /* ---- DVI monitor, silent HDMI monitor: left alone */
    for (int k = 0; k < 2; k++) {
        card(0x176000A1, 1, 0x41);
        monitor(3, "QUIET", k ? 2 : 1, k, 0); light(1, 1, 0, 1); R(0x612308) = 2;
        CHECK(vmd_module.init(&kapi) == 0 && !links[0].on && !rescans && !R(0x6165C0) && !wrote(0x10EC00, 0x10EE00), "no sound: nothing changed");
    }
    /* ---- no EDID: left alone; force; HDMI mode on already: basic stereo */
    card(0x176000A1, 1, 0x41); light(1, 1, 0, 1); R(0x612308) = 2;
    CHECK(vmd_module.init(&kapi) == 0 && !links[0].on && !R(0x6165C0), "no EDID: left alone");
    CHECK(set("on force") == 0 && links[0].on && codec_eld[1][0][5] == 0x10 && !memcmp(codec_eld[1][0] + 20, "HDMI\x09\x07\x01", 7), "force");
    card(0x176000A1, 1, 0x41); light(1, 1, 0, 1); R(0x612308) = 2; R(0x6165C0) = 0x40060038;
    CHECK(vmd_module.init(&kapi) == 0 && links[0].on, "the firmware uses HDMI mode: basic sound");
    /* ---- no VBIOS: the ports are tried */
    card(0x176000A1, 1, 0x41); memset(prom, 0, 0x100000); shared_pad[3] = 0;
    monitor(3, "TEST TV", 2, 1, 1); light(1, 1, 0, 1);
    CHECK(vmd_module.init(&kapi) == 0 && links[0].on && links[0].port == 3, "no VBIOS: found by looking");
    monitor(7, "OTHER", 2, 1, 1);
    CHECK(set("on") != 0 && !links[0].on, "two alike: not guessed");
    CHECK(set("on port=7") == 0 && links[0].port == 7, "port=7");
    /* ---- dark: a monitor nothing feeds */
    card(0x176000A1, 1, 0x41); monitor(3, "DARK", 2, 1, 1);
    CHECK(vmd_module.init(&kapi) == 0 && nlinks == 0, "nothing lit");
    ctl_fn(VMD_CTL_STATUS, buf, sizeof buf); CHECK(strstr(buf, "\"DARK\" is connected but the firmware left it dark"), "said");
    /* ---- the audio function hidden; without an address; a card that doesn't take the write, beside one that does */
    card(0x176000A1, 1, 0x41); R(0x88488) = 0; hidden = 1;
    monitor(3, "TEST TV", 2, 1, 1); light(1, 1, 0, 1); R(0x612308) = 2;
    CHECK(vmd_module.init(&kapi) == 0 && links[0].on && R(0x88488) == 1u << 25 && !pci_bad, "hidden function shown");
    card(0x176000A1, 1, 0x41); has_bar = 0; monitor(3, "TEST TV", 2, 1, 1); light(1, 1, 0, 1); R(0x612308) = 2;
    CHECK(vmd_module.init(&kapi) == 0 && !links[0].on && !R(0x6165C0), "no BAR");
    card(0x176000A1, 1, 0x41); gone_hdmi_ctrl = 1; monitor(3, "ONE", 2, 1, 1); monitor(5, "TWO", 2, 1, 1);
    light(1, 1, 0, 1); light(1, 2, 1, 1); R(0x612308) = 2; R(0x612308 + 4 * 0x80) = 3;
    CHECK(vmd_module.init(&kapi) == 0 && !links[0].on && links[1].on && !(R(0x10EC40) & 3), "one refused, the other on");

    /* ---- the other generations: GTX 1660 (TU116), RTX 4070 (AD104), GTX 1060 (GP106), GTX 770 (GK104), GT 520 (GF119) */
    static const struct { uint32_t boot; int gv, ccb; uint32_t ctrl, gcp, gcpd, acr, avi, entry; } g[] = {
        { 0x168000A1, 1, 0x41, 0x6165C0, 0x6F00C0, 0x6F00CC, 0x6F0080, 0x6F0000, 0x616528 },
        { 0x194000A1, 1, 0x41, 0x6165C0, 0x6F00C0, 0x6F00CC, 0x6F0080, 0x6F0000, 0x616528 },
        { 0x136000A1, 0, 0x41, 0x616798, 0x6900C0, 0x6900CC, 0x690080, 0x690000, 0x616548 },
        { 0x0E4000A1, 0, 0x40, 0x616798, 0x6900C0, 0x6900CC, 0x690080, 0x690000, 0x616548 },
        { 0x0D9000A1, 0, 0x40, 0x616798, 0x6167A4, 0x6167AC, 0,        0x616714, 0x616548 },
    };
    for (unsigned i = 0; i < sizeof g / sizeof g[0]; i++) {
        card(g[i].boot, 0, g[i].ccb);
        if (g[i].boot >> 20 == 0x136) { R(0x8A15C) = 0; R(0x101034) = 0xF; }
        monitor(3, "TEST TV", 2, 1, 1); light(g[i].gv, 0, 0, 1); R(0x612308) = g[i].boot >> 20 >= 0x120 ? 1 : 0;
        CHECK(vmd_module.init(&kapi) == 0 && links[0].on && links[0].port == 3 && links[0].m.vic == 16, "%08x", g[i].boot);
        CHECK(R(g[i].ctrl) == (0x40000000 | 6 << 16 | 56) && (R(g[i].gcp) & 1) && R(g[i].gcpd) == 0x10 && (!g[i].acr || R(g[i].acr) == 0x82000000), "%08x HDMI", g[i].boot);
        check_avi(g[i].avi, 16);
        CHECK(codec_eld[0][0][0] == 0x10 && (R(0x10EC10) & 3) == 3, "%08x ELD", g[i].boot);
        CHECK(!wrote(0x640000, 0x690000), "%08x picture", g[i].boot);
    }
    /* ---- chips it doesn't know, no NVIDIA card */
    card(0x1B3000A1, 0, 0x41); CHECK(vmd_module.init(&kapi) == VMD_ERR_NODEV && !nw, "Blackwell: refused, nothing written");
    card(0x0C0000A1, 0, 0x41); CHECK(vmd_module.init(&kapi) == VMD_ERR_NODEV && !nw, "Fermi GF100: refused");
    card(0x176000A1, 0, 0x41); gpu_id = 0x0A168086; CHECK(vmd_module.init(&kapi) == VMD_ERR_NODEV && !nw, "Intel: not ours");

    /* ---- GPU scaling: the channel comes up as the screen is / empty / with supervisors */
    gpu_id = 0x250310DE;
#define A(m) R(0x688000 + (m))
    for (int k = 0; k < 4; k++) {
        card(0x176000A1, 1, 0x41); monitor(3, "TEST TV", 2, 1, 1); light(1, 1, 0, 1); light(1, 3, 2, 8); R(0x612308) = 2;
        cc.wipe = k & 1; cc.supers = k >> 1;
        A(0x4000 - 4) = 0;
        CHECK(vmd_module.init(&kapi) == 0 && sc && !wrote(0x680000, 0x690000) && !wrote(0x610000, 0x616000), "scaler offered, nothing touched yet");
        CHECK(sc->show(0, 0, 1920, 1080, 0, 0, 1920, 1080) == 0 && !cc.on, "normal already");
        CHECK(sc->show(0, 0, 640, 400, 240, 0, 1440, 1080) == 0, "scaled");
        CHECK(A(0x204C) == (400u << 16 | 640) && A(0x2058) == (1080u << 16 | 1440) && !A(0x205C) && !A(0x2048) && A(0x2030) == 0x1114, "view %08x %08x %08x", A(0x204C), A(0x2058), A(0x2030));
        CHECK(A(0x284C) == (400u << 16 | 640), "both heads with the picture");
        CHECK(!cc.other, "nothing else on the screen changed (%d)", cc.other);
        set("PLANES"); CHECK(set("REPORT") == 0, "report");
        for (int i = 0; i < 40; i++) CHECK(sc->show(0, 0, 320 + i * 16, 200 + i * 8, 100, 0, 1440, 1000) == 0, "again and again, round the buffer (%d)", i);
        CHECK(A(0x2058) == (1000u << 16 | 1440) && A(0x205C) == ((uint32_t)(uint16_t)-40 << 16 | (uint16_t)-140), "off the middle %08x", A(0x205C));
        CHECK(sc->show(0, 0, 1920, 1080, 0, 0, 1920, 1080) == 0 && A(0x204C) == (1080u << 16 | 1920) && A(0x2058) == (1080u << 16 | 1920) && A(0x2030) == 0x1014 && !A(0x205C) && !cc.other, "as it was");
        CHECK(sc->show(0, 0, 640, 480, 240, 0, 1440, 1080) == 0 && A(0x204C) == (480u << 16 | 640), "and once more");
    }
    /* ---- the firmware's own scaling: 1280x720 shown on 1080 lines */
    card(0x176000A1, 1, 0x41); light(1, 1, 0, 1); A(0x204C) = 720u << 16 | 1280; scr.w = 1280; scr.h = 720;
    vmd_module.init(&kapi);
    CHECK(sc->show(0, 0, 640, 400, 160, 0, 960, 720) == 0 && A(0x2058) == (1080u << 16 | 1440) && !A(0x205C), "through the firmware's scaling %08x", A(0x2058));
    /* ---- not ours: the screen is on another card; Pascal has no scaler here */
    card(0x176000A1, 1, 0x41); light(1, 1, 0, 1); scr.phys = 0xD0000000; vmd_module.init(&kapi);
    CHECK(sc->show(0, 0, 640, 400, 240, 0, 1440, 1080) != 0 && !cc.on && !wrote(0x610000, 0x616000), "another card's screen: nothing touched");
    card(0x136000A1, 1, 0x40); light(0, 1, 0, 1); vmd_module.init(&kapi); CHECK(!sc, "Pascal: no scaler");
    /* ---- it goes wrong: no channel, a hang, a method refused, the head stops: said, and not tried again */
    for (int k = 0; k < 4; k++) {
        card(0x176000A1, 1, 0x41); light(1, 1, 0, 1); vmd_module.init(&kapi);
        cc.dead = k == 0; cc.hang = k == 1; cc.stands = k == 3;
        if (k == 2) cc.wipe = 0, schead[0].was[1] = 0, A(0x206C) = 40u << 16 | 700, A(0x2070) = 1120u << 16 | 2111;   /* a raster the box doesn't fit */
        whys[0] = 0; CHECK(sc->show(0, 0, 640, 400, 240, 0, 1440, 1080) != 0 && !sc_on && whys[0], "refused (%d)", k);
        int n = nw; CHECK(sc->show(0, 0, 640, 400, 240, 0, 1440, 1080) != 0 && (nw == n || k == 2), "not again (%d)", k);
        CHECK(A(0x204C) == (1080u << 16 | 1920), "the picture as it was (%d) %08x", k, A(0x204C));
    }

    /* ---- the monitor's own modes: RTX 3060, GTX 1660 */
    for (int k = 0; k < 4; k++) {
        card(k & 1 ? 0x168000A1 : 0x176000A1, 1, 0x41); monitor(3, "TEST TV", 2, 1, 1); light(1, 1, 0, 1); R(0x612308) = 2; plls(k & 2 ? 0x40 : 0x50, 0);
        A(0x2028) = A(0x200C); A(0x2068) = 4u << 16 | 43; want_modes = modes_failed = ask_anew = busy = 0; mhead = mcur = pll_want = -1;
        if (k == 2) { R(0x6165C0) = 0x40060038; R(0x6F0000) = 1; R(0x6F0008) = 0x0D0282; R(0x6F000C) = 0x28100000; R(0x6F0010) = 0x1234; }   /* the firmware's InfoFrame */
        vmd_module.init(&kapi);
        CHECK(sc->show(0, 0, 640, 480, 240, 0, 1440, 1080) == 0 && !cc.modes, "not asked: the scaler");
        CHECK(sc->show(0, 0, 1920, 1080, 0, 0, 1920, 1080) == 0, "normal");
        static uint32_t fw[0x1000 / 4]; memcpy(fw, &A(0x2000), sizeof fw); uint32_t c4 = R(0xEF04), c0 = R(0xEF10), c8 = R(0xEF18);
        CHECK(set("MODES") == 0 && want_modes, "on");
        CHECK(sc->show(0, 0, 640, 480, 240, 0, 1440, 1080) == 0 && cc.modes == 1, "a mode it has");
        CHECK(A(0x2064) == (525u << 16 | 800) && A(0x2068) == (1u << 16 | 95) && A(0x206C) == (34u << 16 | 143) && A(0x2070) == (514u << 16 | 783) && A(0x200C) == 25175000,
              "640x480's raster %08x %08x %08x %08x", A(0x2064), A(0x2068), A(0x206C), A(0x2070));
        CHECK(A(0x2004) == 0x4C && A(0x204C) == A(0x2058) && A(0x2058) == (480u << 16 | 640) && !A(0x205C), "polarities, one to one");
        { uint32_t h = R(0x6F0010); CHECK((h & 0xFF) == 1 && (R(0x6F000C) >> 16 & 0xFF) == 0x18 && (R(0x6F0000) & 1), "InfoFrame: VIC 1, 4:3 (%08x)", h); }
        CHECK(links[0].on && (R(0x10EC40) & 3) == 3, "sound goes on");
        CHECK(sc->show(0, 0, 640, 400, 240, 0, 1440, 1080) == 0 && cc.modes == 1 && A(0x204C) == (400u << 16 | 640) && A(0x2058) == (480u << 16 | 640), "the nearest is that one: scaled in it");
        CHECK(sc->show(0, 0, 800, 600, 240, 0, 1440, 1080) == 0 && cc.modes == 2 && A(0x2004) == 0x40 && A(0x2064) == (628u << 16 | 1056) && A(0x2058) == (600u << 16 | 800), "800x600");
        CHECK(sc->show(0, 0, 848, 480, 0, 0, 1920, 1080) == 0 && cc.modes == 3 && A(0x2064) == (806u << 16 | 1344) && A(0x2058) == (768u << 16 | 1024), "848x480 on 1024x768");
        CHECK(sc->show(0, 0, 1600, 1000, 160, 0, 1600, 1080) == 0 && cc.modes == 4 && mcur < 0 && A(0x2064) == (1125u << 16 | 2200) && A(0x2058) == (1080u << 16 | 1600), "nothing holds it: the firmware's");
        CHECK(sc->show(0, 0, 640, 480, 240, 0, 1440, 1080) == 0 && mcur >= 0 && set("on") == 0 && mcur >= 0, "in a mode");
        CHECK(sc->show(0, 0, 640, 480, 240, 0, 1440, 1080) == 0, "again");
        CHECK(sc->show(0, 0, 1920, 1080, 0, 0, 1920, 1080) == 0 && !memcmp(fw, &A(0x2000), sizeof fw) && c4 == R(0xEF04) && c0 == R(0xEF10) && c8 == R(0xEF18), "every method and the PLL as they were");
        CHECK(links[0].m.vic == 16 && links[0].m.hdisp == 1920, "and the link");
        if (k == 2) CHECK(R(0x6F0010) == 0x1234 && (R(0x6F0000) & 1), "and the firmware's InfoFrame");
        CHECK(!cc.other, "nothing else changed");
        /* refused by the card: the firmware's mode, scaled, and not again until asked */
        cc.refuse = 1; int n = cc.modes;
        CHECK(sc->show(0, 0, 800, 600, 240, 0, 1440, 1080) == 0 && modes_failed && !core_failed && mcur < 0 && A(0x2064) == (1125u << 16 | 2200) && A(0x2058) == (1080u << 16 | 1440), "refused: scaled");
        CHECK(sc->show(0, 0, 640, 480, 240, 0, 1440, 1080) == 0 && cc.modes == n, "not again");
        cc.refuse = 0; ctl_fn(VMD_CTL_STATUS, buf, sizeof buf); CHECK(strstr(buf, "given up"), "said");
        set("modes"); CHECK(sc->show(0, 0, 640, 480, 240, 0, 1440, 1080) == 0 && mcur >= 0, "asked again");
        sc->show(0, 0, 1920, 1080, 0, 0, 1920, 1080); set("modes off"); CHECK(sc->show(0, 0, 640, 480, 240, 0, 1440, 1080) == 0 && mcur < 0, "off");
    }
    /* ---- heads it leaves alone: a PLL that doesn't add up, no limits in the VBIOS, 4K60, deep color, no EDID, DisplayPort */
    for (int k = 0; k < 6; k++) {
        card(0x176000A1, 1, 0x41); monitor(3, "TEST TV", 2, 1, 1); light(1, 1, 0, k == 5 ? 8 : 1); R(0x612308) = 2; if (k != 1) plls(0x50, 0);
        want_modes = 1; modes_failed = ask_anew = busy = 0; mhead = mcur = pll_want = -1;
        if (k == 0) R(0xEF18) = 100u << 16;
        if (k == 2) A(0x200C) = 594000000;
        if (k == 3) A(0x2004) = 0x50;
        vmd_module.init(&kapi);
        if (k == 4) mon[3].present = 0;
        CHECK(sc->show(0, 0, 640, 480, 240, 0, 1440, 1080) == 0 && !cc.modes && modes_failed && A(0x2058) == (1080u << 16 | 1440), "left alone (%d)", k);
    }
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
