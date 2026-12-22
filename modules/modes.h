/* What a monitor can show, for the video drivers that change the port's own
   mode (sklhdmi, nvhdmi; "VMMOD name modes"): the list from its EDID, the
   mode for a picture vmdos wants shown, and where the picture goes in it.
   No hardware here.

     exact      a mode of the picture's size, if the monitor lists one
     nearest    else the smallest it has that the picture fits in; the
                card's scaler does the rest (640x400 on 640x480)
     neither    nothing smaller than the screen's own mode: that one stays

   Only modes the monitor lists (and 640x480, which every HDMI and DVI
   monitor has to take), and never a pixel clock above the one the firmware
   lit it with: the display engine's clock, FIFOs and the port's drive were
   set up for that, and are enough for anything slower.

   Timings: VESA DMT and CTA-861, as Linux's drm_edid.c has them. */
#ifndef MODES_H
#define MODES_H
#include <stdint.h>

struct vmode {
    uint32_t clock;                                 /* kHz */
    uint16_t hdisp, hss, hse, htot, vdisp, vss, vse, vtot;
    uint8_t phsync, pvsync, vic;
    uint8_t ax, ay;                                 /* the picture's shape; 0: square pixels */
};
#define VM_MAX 40

/* vic: CTA-861's number; est: the EDID's established timing bit (byte 35 is 0-7, 36 8-15) + 1 */
static const struct vm_known { struct vmode m; uint8_t est; } vm_known[] = {
    { {  25175,  640,  656,  752,  800,  480,  490,  492,  525, 0, 0,  1, 4, 3 }, 6 },
    { {  27000,  720,  736,  798,  858,  480,  489,  495,  525, 0, 0,  2, 4, 3 }, 0 },
    { {  27000,  720,  736,  798,  858,  480,  489,  495,  525, 0, 0,  3, 16, 9 }, 0 },
    { {  27000,  720,  732,  796,  864,  576,  581,  586,  625, 0, 0, 17, 4, 3 }, 0 },
    { {  40000,  800,  840,  968, 1056,  600,  601,  605,  628, 1, 1,  0, 0, 0 }, 1 },
    { {  65000, 1024, 1048, 1184, 1344,  768,  771,  777,  806, 0, 0,  0, 0, 0 }, 12 },
    { { 108000, 1152, 1216, 1344, 1600,  864,  865,  868,  900, 1, 1,  0, 0, 0 }, 0 },
    { {  74250, 1280, 1390, 1430, 1650,  720,  725,  730,  750, 1, 1,  4, 0, 0 }, 0 },
    { {  74250, 1280, 1720, 1760, 1980,  720,  725,  730,  750, 1, 1, 19, 0, 0 }, 0 },
    { {  83500, 1280, 1352, 1480, 1680,  800,  803,  809,  831, 0, 1,  0, 0, 0 }, 0 },
    { { 108000, 1280, 1376, 1488, 1800,  960,  961,  964, 1000, 1, 1,  0, 0, 0 }, 0 },
    { { 108000, 1280, 1328, 1440, 1688, 1024, 1025, 1028, 1066, 1, 1,  0, 0, 0 }, 0 },
    { { 135000, 1280, 1296, 1440, 1688, 1024, 1025, 1028, 1066, 1, 1,  0, 0, 0 }, 9 },
    { { 121750, 1400, 1488, 1632, 1864, 1050, 1053, 1057, 1089, 0, 1,  0, 0, 0 }, 0 },
    { { 106500, 1440, 1520, 1672, 1904,  900,  903,  909,  934, 0, 1,  0, 0, 0 }, 0 },
    { { 108000, 1600, 1624, 1704, 1800,  900,  901,  904, 1000, 1, 1,  0, 0, 0 }, 0 },
    { { 162000, 1600, 1664, 1856, 2160, 1200, 1201, 1204, 1250, 1, 1,  0, 0, 0 }, 0 },
    { { 146250, 1680, 1784, 1960, 2240, 1050, 1053, 1059, 1089, 0, 1,  0, 0, 0 }, 0 },
    { { 148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, 1, 1, 16, 0, 0 }, 0 },
    { { 148500, 1920, 2448, 2492, 2640, 1080, 1084, 1089, 1125, 1, 1, 31, 0, 0 }, 0 },
};
#define VM_KNOWN ((int)(sizeof vm_known / sizeof vm_known[0]))

static uint32_t vm_hz(const struct vmode *m)
{
    uint32_t t = (uint32_t)m->htot * m->vtot;
    return t ? (m->clock * 1000u + t / 2) / t : 0;  /* clocks up to 4 GHz */
}

static int vm_add(struct vmode *v, int n, const struct vmode *m)
{
    for (int i = 0; i < n; i++)                     /* had already (the first is kept: the monitor's own numbers) */
        if (v[i].hdisp == m->hdisp && v[i].vdisp == m->vdisp && vm_hz(&v[i]) == vm_hz(m)) {
            if (!v[i].vic && v[i].htot == m->htot && v[i].vtot == m->vtot) { v[i].vic = m->vic; v[i].ax = m->ax; v[i].ay = m->ay; }
            return n;
        }
    if (n < VM_MAX) v[n++] = *m;
    return n;
}

/* A detailed timing (18 bytes): progressive, digital separate sync */
static int vm_add_dtd(struct vmode *v, int n, const uint8_t *d)
{
    struct vmode m = { 0 };
    if (!(d[0] | d[1]) || (d[17] & 0x80) || (d[17] & 0x18) != 0x18) return n;
    uint32_t hb = d[3] | (d[4] & 0x0Fu) << 8, vb = d[6] | (d[7] & 0x0Fu) << 8;
    uint32_t hso = d[8] | (d[11] & 0xC0u) << 2, hsw = d[9] | (d[11] & 0x30u) << 4;
    uint32_t vso = (uint32_t)(d[10] >> 4) | (d[11] & 0x0Cu) << 2, vsw = (d[10] & 0x0Fu) | (d[11] & 0x03u) << 4;
    m.clock = (uint32_t)(d[0] | d[1] << 8) * 10;
    m.hdisp = (uint16_t)(d[2] | (d[4] & 0xF0) << 4);
    m.vdisp = (uint16_t)(d[5] | (d[7] & 0xF0) << 4);
    m.hss = (uint16_t)(m.hdisp + hso); m.hse = (uint16_t)(m.hss + hsw); m.htot = (uint16_t)(m.hdisp + hb);
    m.vss = (uint16_t)(m.vdisp + vso); m.vse = (uint16_t)(m.vss + vsw); m.vtot = (uint16_t)(m.vdisp + vb);
    m.pvsync = !!(d[17] & 4); m.phsync = !!(d[17] & 2);
    if (m.hdisp < 640 || m.vdisp < 480 || !hso || !hsw || !vso || !vsw || m.hse > m.htot || m.vse >= m.vtot) return n;
    return vm_add(v, n, &m);
}

/* The monitor's modes: e is `blocks` EDID blocks of 128 bytes. How many. */
__attribute__((unused)) static int vm_from_edid(const uint8_t *e, int blocks, struct vmode *v)
{
    int n = 0;
    for (int k = 54; k <= 108; k += 18) n = vm_add_dtd(v, n, e + k);
    for (int b = 1; b < blocks; b++) {
        const uint8_t *c = e + b * 128;
        if (c[0] != 0x02) continue;                 /* CTA-861 */
        if (c[1] >= 3 && c[2] >= 4 && c[2] <= 127)
            for (int i = 4; i < c[2]; i += (c[i] & 0x1F) + 1) {
                int len = c[i] & 0x1F;
                if (i + len >= c[2]) break;
                if (c[i] >> 5 != 2) continue;       /* the modes by number */
                for (int k = 1; k <= len; k++) {
                    int vic = c[i + k] >= 129 && c[i + k] <= 192 ? c[i + k] & 0x7F : c[i + k];
                    for (int j = 0; j < VM_KNOWN; j++) if (vic && vm_known[j].m.vic == vic) n = vm_add(v, n, &vm_known[j].m);
                }
            }
        for (int i = c[2]; c[2] >= 4 && i + 18 <= 127; i += 18) n = vm_add_dtd(v, n, c + i);
    }
    uint32_t est = e[35] | (uint32_t)e[36] << 8;    /* established: a bit each */
    for (int j = 0; j < VM_KNOWN; j++)
        if (vm_known[j].est && (est >> (vm_known[j].est - 1) & 1)) n = vm_add(v, n, &vm_known[j].m);
    for (int k = 38; k < 54; k += 2) {              /* standard: a width, a shape and a rate */
        if (e[k] < 2 || (e[k] == 1 && e[k + 1] == 1)) continue;
        uint32_t w = (e[k] + 31u) * 8, hz = (e[k + 1] & 63u) + 60, a = e[k + 1] >> 6;
        uint32_t h = a == 0 ? w * 10 / 16 : a == 1 ? w * 3 / 4 : a == 2 ? w * 4 / 5 : w * 9 / 16;
        for (int j = 0; j < VM_KNOWN; j++) {
            const struct vmode *m = &vm_known[j].m;
            if (m->hdisp == w && m->vdisp == h && vm_hz(m) == hz) n = vm_add(v, n, m);
        }
    }
    return vm_add(v, n, &vm_known[0].m);            /* 640x480: always */
}

/* A sw x sh picture's box in mode m: all of it if that is its size, else
   the shape of the box vmdos wants on its own nw x nh screen (dw x dh
   there), as large as it goes, in the middle. box: x, y, w, h */
static void vm_box(const struct vmode *m, uint32_t sw, uint32_t sh, uint32_t nw, uint32_t nh, uint32_t dw, uint32_t dh, uint32_t *box)
{
    uint32_t W = m->hdisp, H = m->vdisp, w = W, h = H, ax = m->ax ? m->ax : W, ay = m->ax ? m->ay : H;
    if ((sw != W || sh != H) && (dw != nw || dh != nh)) {   /* (all of the screen is all of it here too) */
        uint64_t l = dw * ay, r = dh * ax;          /* the box's shape against the screen's */
        if (l < r) w = (uint32_t)((W * l + r / 2) / r);
        else if (l > r) h = (uint32_t)((H * r + l / 2) / l);
        if (W - w <= 4) w = W;                      /* 4:3 to within the rounding */
        if (H - h <= 4) h = H;
        w &= ~1u; h &= ~1u;
    }
    box[0] = (W - w) / 2; box[1] = (H - h) / 2; box[2] = w; box[3] = h;
}

/* The mode for a w x h picture vmdos wants dw x dh large on its nw x nh
   screen, and the picture's box in it; -1: the screen's own mode stays.
   Never one that would shrink it. */
__attribute__((unused)) static int vm_pick(const struct vmode *v, int n, uint32_t limit, uint32_t w, uint32_t h, uint32_t nw, uint32_t nh,
                   uint32_t dw, uint32_t dh, uint32_t *box)
{
    int best = -1;
    uint32_t cost = 0;
    for (int i = 0; i < n; i++) {
        uint32_t a = (uint32_t)v[i].hdisp * v[i].vdisp, hz = vm_hz(&v[i]), off = hz > 60 ? hz - 60 : 60 - hz;
        if (v[i].hdisp < w || v[i].vdisp < h || v[i].hdisp > nw || v[i].vdisp > nh || a >= nw * nh) continue;
        if (v[i].clock < 25000 || v[i].clock > limit || hz < 50) continue;
        uint32_t b[4];
        vm_box(&v[i], w, h, nw, nh, dw, dh, b);
        if (b[2] < w || b[3] < h) continue;
        uint32_t c = a * 64 + (off > 63 ? 63 : off);        /* the smallest; of those the one nearest 60 Hz */
        if (best < 0 || c < cost) { best = i; cost = c; for (int k = 0; k < 4; k++) box[k] = b[k]; }
    }
    return best;
}

#endif
