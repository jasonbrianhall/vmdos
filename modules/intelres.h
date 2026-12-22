/* What HSWHDMI and BSWHDMI share to change the monitor's resolution
   (vmd_kapi.video_modes): the modes a monitor's EDID says it takes, and a
   framebuffer of any size. Included by both after their struct mode, sink,
   known[] and refresh(); before it they define

     GTT_BAR_OFF   where the graphics translation table is in BAR 0
     GTT_PTE       its entry type; GTT_ENTRY(a): one for the page at a,
                   not cached (Linux: hsw_pte_encode, gen8_pte_encode)

   or, for a driver of both kinds (Haswell and Broadwell), GTT_64, an
   expression: are entries 64 bits; GTT_PTE is then the wider one. GTT_GGMS:
   where the table's size is in the GMCH control word (8; Broadwell 6).

   Linux: i915_gem_gtt.c, drm_edid.c (drm_dmt_modes, edid_est_modes). */

/* The PC timings (VESA DMT, the CVT reduced blanking ones where that's the
   usual one) beside the CEA ones in known[] */
static const struct mode dmt[] = {
    {  25175,  640,  656,  752,  800,  480,  490,  492,  525, 0, 0, 0, 1 },
    {  31500,  640,  664,  704,  832,  480,  489,  492,  520, 0, 0, 0, 0 },   /* 72 Hz */
    {  31500,  640,  656,  720,  840,  480,  481,  484,  500, 0, 0, 0, 0 },   /* 75 */
    {  28320,  720,  738,  846,  900,  400,  412,  414,  449, 0, 1, 0, 0 },   /* 70: the VGA's text mode */
    {  40000,  800,  840,  968, 1056,  600,  601,  605,  628, 1, 1, 0, 0 },
    {  50000,  800,  856,  976, 1040,  600,  637,  643,  666, 1, 1, 0, 0 },   /* 72 */
    {  49500,  800,  816,  896, 1056,  600,  601,  604,  625, 1, 1, 0, 0 },   /* 75 */
    {  65000, 1024, 1048, 1184, 1344,  768,  771,  777,  806, 0, 0, 0, 0 },
    {  75000, 1024, 1048, 1184, 1328,  768,  771,  777,  806, 0, 0, 0, 0 },   /* 70 */
    {  78750, 1024, 1040, 1136, 1312,  768,  769,  772,  800, 1, 1, 0, 0 },   /* 75 */
    {  71000, 1280, 1328, 1360, 1440,  800,  803,  809,  823, 1, 0, 0, 0 },   /* RB */
    { 108000, 1280, 1328, 1440, 1688, 1024, 1025, 1028, 1066, 1, 1, 0, 0 },
    { 135000, 1280, 1296, 1440, 1688, 1024, 1025, 1028, 1066, 1, 1, 0, 0 },   /* 75 */
    {  88750, 1440, 1488, 1520, 1600,  900,  903,  909,  926, 1, 0, 0, 0 },   /* RB */
    { 108000, 1600, 1624, 1704, 1800,  900,  901,  904, 1000, 1, 1, 0, 0 },   /* RB */
    { 162000, 1600, 1664, 1856, 2160, 1200, 1201, 1204, 1250, 1, 1, 0, 0 },
    { 119000, 1680, 1728, 1760, 1840, 1050, 1053, 1059, 1080, 1, 0, 0, 0 },   /* RB */
    { 154000, 1920, 1968, 2000, 2080, 1200, 1203, 1209, 1235, 1, 0, 0, 0 },   /* RB */
};
#define NDMT (int)(sizeof dmt / sizeof dmt[0])

#define MAXMODES 32
static struct mode modes[MAXMODES];
static int n_modes;
static int mode_ok(const struct mode *m);       /* the driver: its clocks and limits do it */

static void mode_add(const struct mode *m)
{
    if (m->interlace || m->hdisp < 640 || m->vdisp < 400 || !m->htot || !m->vtot || m->hss < m->hdisp || m->hse < m->hss ||
        m->htot < m->hse || m->vss < m->vdisp || m->vse < m->vss || m->vtot < m->vse || !mode_ok(m)) return;
    for (int i = 0; i < n_modes; i++)
        if (modes[i].hdisp == m->hdisp && modes[i].vdisp == m->vdisp && refresh(&modes[i]) == refresh(m)) return;   /* the first one stays: the monitor's own */
    if (n_modes < MAXMODES) modes[n_modes++] = *m;
}
static void mode_add_dmt(u32 w, u32 h, u32 hz)
{
    for (int i = 0; i < NDMT; i++) if (dmt[i].hdisp == w && dmt[i].vdisp == h && refresh(&dmt[i]) == hz) mode_add(&dmt[i]);
}
/* The modes the monitor (sink) says it takes: modes[], its own first */
static void modes_of_sink(void)
{
    static const struct { u8 byte, bit; u16 w, h; u8 hz; } est[] = {
        { 35, 7,  720, 400, 70 }, { 35, 5,  640,  480, 60 }, { 35, 3,  640, 480, 72 }, { 35, 2,  640,  480, 75 },
        { 35, 0,  800, 600, 60 }, { 36, 7,  800,  600, 72 }, { 36, 6,  800, 600, 75 }, { 36, 3, 1024,  768, 60 },
        { 36, 2, 1024, 768, 70 }, { 36, 1, 1024,  768, 75 }, { 36, 0, 1280, 1024, 75 } };
    const u8 *e = sink.edid;
    n_modes = 0;
    if (!sink.edid_ok) return;
    struct mode m;
    for (int d = 54; d <= 108; d += 18) if (e[d] | e[d + 1]) { dtd_to_mode(e + d, &m); m.vic = (u8)vic_of(&m); mode_add(&m); }
    if (sink.blocks > 1 && e[128] == 2)
        for (int d = 128 + e[130]; e[130] >= 4 && d + 18 <= 255 && (e[d] | e[d + 1]); d += 18) { dtd_to_mode(e + d, &m); m.vic = (u8)vic_of(&m); mode_add(&m); }
    for (int i = 0; i < NKNOWN; i++) if (known[i].vic > 1 && sink_has_vic(known[i].vic)) mode_add(&known[i]);
    for (int i = 38; i < 54; i += 2) {                               /* standard timings */
        if (e[i] <= 1) continue;
        u32 w = (e[i] + 31u) * 8, a = e[i + 1] >> 6, h = a == 0 ? (e[19] < 3 ? w : w * 10 / 16) : a == 1 ? w * 3 / 4 : a == 2 ? w * 4 / 5 : w * 9 / 16;
        mode_add_dmt(w, h, (e[i + 1] & 63) + 60u);
    }
    for (unsigned i = 0; i < sizeof est / sizeof est[0]; i++) if (e[est[i].byte] >> est[i].bit & 1) mode_add_dmt(est[i].w, est[i].h, est[i].hz);
    mode_add_dmt(640, 480, 60);                                      /* every monitor has this one */
}
/* w x h, at hz (0: the first there is); 0 when it isn't one of them */
static const struct mode *mode_find(u32 w, u32 h, u32 hz)
{
    for (int i = 0; i < n_modes; i++)
        if (modes[i].hdisp == w && modes[i].vdisp == h && (!hz || refresh(&modes[i]) == hz)) return &modes[i];
    return 0;
}

/* ------------------------------------------------------ the framebuffer */
/* The firmware's one is as big as its mode. A smaller mode uses its corner;
   a bigger one gets memory from vmdos, put into the graphics address space
   (GGTT) at BIG_GTT, far above what the firmware mapped there. The CPU
   writes it where it is in memory, write-combined, as the screen needs
   (the display doesn't look in the CPU's caches). */
#define BIG_GTT         0x20000000u                 /* 512 MB: the table covers 1 GB at least */
#define GFX_FLSH_CNTL   0x101008                    /* Linux: gen6_ggtt_invalidate */
#define BIG_ALIGN(w)    (((w) * 4 + 63) & ~63u)

struct picture { u64 phys; u32 w, h, pitch, surf; };    /* a framebuffer, and its address for the planes */
static struct picture home;                             /* the firmware's; w 0: not looked at yet */
static u8 *big;
static u32 big_len;

#ifndef GTT_64
#define GTT_64 (sizeof(GTT_PTE) == 8)
#endif
#ifndef GTT_GGMS
#define GTT_GGMS 8
#endif
static int gtt_put(u32 at, u32 phys, u32 len)
{
    u32 ggms = (K->pci_read(&gpu, 0x50) >> GTT_GGMS) & 3, first = at >> 12, n = len >> 12;     /* the table's size: Linux: gen6/gen8/chv_get_total_gtt_size */
    u32 wide = GTT_64, size = wide ? 8 : 4, have = ggms ? ((1u << 20) << (wide ? ggms : ggms - 1)) / size : 0;
    if (first + n > have) { say("the graphics address table has only %u entries", have); return -1; }
    u64 bar = K->pci_read(&gpu, 0x10) & ~0xFu;
    if ((K->pci_read(&gpu, 0x10) & 6) == 4) bar |= (u64)K->pci_read(&gpu, 0x14) << 32;
    volatile u32 *t = (volatile u32 *)K->map_phys(bar + GTT_BAR_OFF + first * size, n * size);
    if (!t) { say("can't map the graphics address table"); return -1; }
    for (u32 i = 0; i < n; i++) {
        GTT_PTE v = GTT_ENTRY((GTT_PTE)phys + i * 4096u);
        if (wide) *(volatile u64 *)(t + 2 * i) = v; else t[i] = (u32)v;
    }
    if (t[(n - 1) * size / 4] != (u32)GTT_ENTRY((GTT_PTE)phys + (n - 1) * 4096u)) { say("the graphics address table doesn't take entries"); return -1; }
    wrp(GFX_FLSH_CNTL, 1);
    return 0;
}
/* A picture of w x h: in the firmware's framebuffer if it fits, else in ours */
static int picture_for(u32 w, u32 h, struct picture *p)
{
    if (w <= home.w && h <= home.h) { *p = home; p->w = w; p->h = h; return 0; }
    u32 need = BIG_ALIGN(w) * h;
    if (!big) {
        u32 len = need;
        for (int i = 0; i < n_modes; i++) if (BIG_ALIGN(modes[i].hdisp) * modes[i].vdisp > len) len = BIG_ALIGN(modes[i].hdisp) * modes[i].vdisp;
        len = (len + 4095) & ~4095u;
        u8 *mem = K->page_alloc(len);
        if (!mem && len > need) { len = (need + 4095) & ~4095u; mem = K->page_alloc(len); }
        if (!mem) { say("no memory for a %ux%u picture (%u KB)", w, h, need >> 10); return -1; }
#ifndef INTELRES_TEST
        __asm__ volatile("wbinvd");                                 /* its zeros, out of the caches */
#endif
        if (gtt_put(BIG_GTT, (u32)(uintptr_t)mem, len)) { K->page_free(mem, len); return -1; }
        big = mem; big_len = len;
        say("a framebuffer of %u KB at %08x for the bigger modes", len >> 10, (u32)(uintptr_t)mem);
    }
    if (need > big_len) { say("%ux%u is more than the framebuffer made for the modes", w, h); return -1; }
    p->phys = (uintptr_t)big; p->w = w; p->h = h; p->pitch = BIG_ALIGN(w); p->surf = BIG_GTT;
    return 0;
}
static int on_big(const struct vmd_screen *s) { return big && s->phys == (uintptr_t)big; }
