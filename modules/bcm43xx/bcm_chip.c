/* BCM43XX.VMD: the chip: its cores, reset, RAM, and starting its firmware.
   From Linux brcmfmac chip.c, pcie.c and firmware.c (Copyright (c) 2014
   Broadcom Corporation, ISC licence). See bcm.h. */
#include "bcm.h"

/* ---- PCI configuration registers of the card (pcie.c) ---- */
#define BAR0_WINDOW         0x80
#define CFG_SBMBX           0x98
#define CFG_LINK_CTRL       0xBC

/* the PCIe core's own registers */
#define PCIE_MAILBOXINT     0x48
#define PCIE_MAILBOXMASK    0x4C
#define PCIE_CONFIGADDR     0x120
#define PCIE_CONFIGDATA     0x124

#define ENUM_BASE           0x18000000u
#define CC_CHIPCONTROL      0x28
#define CC_WATCHDOG         0x80
#define CC_EROMPTR          0xFC

/* a core's wrapper (bcma_regs.h) */
#define IOCTL               0x0408
#define  IOCTL_CLK          0x0001
#define  IOCTL_FGC          0x0002
#define  IOCTL_CPUHALT      0x0020          /* ARM CR4, CA7 */
#define  IOCTL_PHYCLOCKEN   0x0004          /* 802.11 */
#define  IOCTL_PHYRESET     0x0008
#define RESET_CTL           0x0800

/* ---- the cards ---- */
static const u16 pci_ids[] = {              /* brcmf_pcie_devid_table, but for the ones below */
    0x43A3, 0x4354, 0x43DF, 0x43EC, 0x43D3, 0x43D9, 0xAA31, 0x43E9, 0x43EF,
    0x43BA, 0x43BB, 0x43BC, 43602, 0x43CA, 0x43CB, 0x43CC, 0x43C3, 0x43C4, 0x43C5, 0x440D,
};
int bcm_is_fullmac(u16 device)
{
    for (unsigned i = 0; i < ARRAY_LEN(pci_ids); i++) if (pci_ids[i] == device) return 1;
    return 0;
}

/* brcmf_pcie_fwnames: the files for a chip and the revisions they're for.
   Each: firmware, NVRAM (board settings, optional), CLM (channels and power
   per country, optional) */
#define FILES(n) { "brcm/brcmfmac" n "-pcie.bin", "brcm/brcmfmac" n "-pcie.txt", "brcm/brcmfmac" n "-pcie.clm_blob", 0 }
static const struct { u16 chip; u32 revs; const char *files[4]; } fwnames[] = {
    { 43602,  0xFFFFFFFF, FILES("43602") },
    { 43465,  0xFFFFFFF0, FILES("4366c") },
    { 0x4350, 0x000000FF, FILES("4350c2") },
    { 0x4350, 0xFFFFFF00, FILES("4350") },
    { 43525,  0xFFFFFFF0, FILES("4365c") },
    { 0x4356, 0xFFFFFFFF, FILES("4356") },
    { 0x4354, 0xFFFFFFFF, FILES("4356") },
    { 43567,  0xFFFFFFFF, FILES("43570") },
    { 43569,  0xFFFFFFFF, FILES("43570") },
    { 43570,  0xFFFFFFFF, FILES("43570") },
    { 0x4358, 0xFFFFFFFF, FILES("4358") },
    { 0x4359, 0x000001FF, FILES("4359") },
    { 0x4359, 0xFFFFFE00, FILES("4359c") },
    { 0x4365, 0x0000000F, FILES("4365b") },
    { 0x4365, 0xFFFFFFF0, FILES("4365c") },
    { 0x4366, 0x0000000F, FILES("4366b") },
    { 0x4366, 0xFFFFFFF0, FILES("4366c") },
    { 43664,  0xFFFFFFF0, FILES("4366c") },
    { 43666,  0xFFFFFFF0, FILES("4366c") },
    { 0x4371, 0xFFFFFFFF, FILES("4371") },
};
const char *const *bcm_firmware_for(u16 chip, u8 rev)
{
    for (unsigned i = 0; i < ARRAY_LEN(fwnames); i++)
        if (fwnames[i].chip == chip && rev < 32 && (fwnames[i].revs & (1u << rev))) return fwnames[i].files;
    return 0;
}

/* ---- the backplane, through BAR 0's window (brcmf_pcie_buscore_prep_addr) ---- */
static u32 window(struct bcm *b, u32 addr)
{
    u32 page = addr & ~0xFFFu;
    if (b->win != page) {
        cfg32w(b, BAR0_WINDOW, page);
        if (cfg32(b, BAR0_WINDOW) != page) cfg32w(b, BAR0_WINDOW, page);
        b->win = page;
    }
    return addr & 0xFFF;
}
u32 bcm_bp_read(struct bcm *b, u32 addr) { u32 o = window(b, addr); return reg32(b, o); }
u16 bcm_bp_read16(struct bcm *b, u32 addr) { u32 o = window(b, addr); return reg16(b, o); }
static void bp_write(struct bcm *b, u32 addr, u32 v) { u32 o = window(b, addr); reg32w(b, o, v); }
#define bp_read bcm_bp_read

struct core *bcm_core(struct bcm *b, u16 id, int unit)
{
    for (int i = 0; i < b->ncores; i++) if (b->cores[i].id == id && unit-- == 0) return &b->cores[i];
    return 0;
}
static u32 pcie_base(struct bcm *b) { struct core *c = bcm_core(b, CORE_PCIE2, 0); return c ? c->base : 0; }
static u32 pcie_read(struct bcm *b, u32 r) { return bp_read(b, pcie_base(b) + r); }
static void pcie_write(struct bcm *b, u32 r, u32 v) { bp_write(b, pcie_base(b) + r, v); }

/* brcmf_chip_ai_coredisable */
static void core_disable(struct bcm *b, struct core *c, u32 pre, u32 reset)
{
    if (!(bp_read(b, c->wrap + RESET_CTL) & 1)) {
        bp_write(b, c->wrap + IOCTL, pre | IOCTL_FGC | IOCTL_CLK);
        bp_read(b, c->wrap + IOCTL);
        bp_write(b, c->wrap + RESET_CTL, 1);
        wait_us(15);
        for (int i = 0; i < 30 && bp_read(b, c->wrap + RESET_CTL) != 1; i++) wait_us(10);
    }
    bp_write(b, c->wrap + IOCTL, reset | IOCTL_FGC | IOCTL_CLK);
    bp_read(b, c->wrap + IOCTL);
}
/* brcmf_chip_ai_resetcore (never for the 802.11 cores here: those are only disabled) */
static void core_reset(struct bcm *b, struct core *c, u32 pre, u32 reset, u32 post)
{
    core_disable(b, c, pre, reset);
    for (int i = 0; i <= 50 && (bp_read(b, c->wrap + RESET_CTL) & 1); i++) {
        bp_write(b, c->wrap + RESET_CTL, 0);
        wait_us(50);
    }
    bp_write(b, c->wrap + IOCTL, post | IOCTL_CLK);
    bp_read(b, c->wrap + IOCTL);
}

static struct core *arm_core(struct bcm *b)
{
    struct core *a = bcm_core(b, CORE_ARM_CR4, 0);
    return a ? a : bcm_core(b, CORE_ARM_CA7, 0);
}
/* brcmf_chip_set_passive: the processor halted, the radio's cores off */
static void set_passive(struct bcm *b)
{
    struct core *a = arm_core(b), *d;
    if (a) {
        u32 v = bp_read(b, a->wrap + IOCTL) & IOCTL_CPUHALT;
        core_reset(b, a, v, IOCTL_CPUHALT, IOCTL_CPUHALT);
    }
    for (int i = 0; (d = bcm_core(b, CORE_80211, i)); i++)
        core_disable(b, d, IOCTL_PHYRESET | IOCTL_PHYCLOCKEN, IOCTL_PHYCLOCKEN);
}

/* ---- finding the cores (brcmf_chip_dmp_erom_scan) ---- */
#define DESC_TYPE(v)   ((v) & 0xF)
#define DESC_COMPONENT 1
#define DESC_MASTER    3
#define DESC_ADDRESS   5
#define DESC_GT32      8
#define DESC_EOT       0xF
struct erom { u32 at, end; };
static u32 erom_next(struct bcm *b, struct erom *e, int *type)
{
    u32 v = e->at < e->end ? bp_read(b, e->at) : DESC_EOT;      /* (a broken table ends) */
    e->at += 4;
    if (type) {
        *type = DESC_TYPE(v);
        if ((*type & ~DESC_GT32) == DESC_ADDRESS) *type = DESC_ADDRESS;
    }
    return v;
}
static int erom_regs(struct bcm *b, struct erom *e, u32 *base, u32 *wrap)
{
    int t, wraptype;
    *base = *wrap = 0;
    erom_next(b, e, &t);
    if (t == DESC_MASTER) wraptype = 3;
    else { e->at -= 4; if (t != DESC_ADDRESS) return -1; wraptype = 2; }
    do {
        u32 v; int sz, st;
        do {
            v = erom_next(b, e, &t);
            if (t == DESC_EOT) { e->at -= 4; return -1; }
        } while (t != DESC_ADDRESS && t != DESC_COMPONENT);
        if (t == DESC_COMPONENT) { e->at -= 4; return 0; }
        if (v & DESC_GT32) erom_next(b, e, 0);
        sz = v >> 4 & 3;
        if (sz == 3 && (erom_next(b, e, 0) & DESC_GT32)) erom_next(b, e, 0);
        if (sz > 1) continue;                       /* only 4 and 8 KB register regions */
        st = v >> 6 & 3;
        if (!*base && st == 0) *base = v & ~0xFFFu;
        if (!*wrap && st == wraptype) *wrap = v & ~0xFFFu;
    } while (!*base || !*wrap);
    return 0;
}
static void find_cores(struct bcm *b)
{
    struct erom e;
    int t = 0;
    e.at = bp_read(b, ENUM_BASE + CC_EROMPTR);
    e.end = e.at + 0x1000;
    b->ncores = 0;
    while (t != DESC_EOT) {
        u32 v = erom_next(b, &e, &t), base, wrap;
        u16 id;
        if (!(v & 1) || t != DESC_COMPONENT) continue;
        id = v >> 8 & 0xFFF;
        v = erom_next(b, &e, &t);
        if (DESC_TYPE(v) != DESC_COMPONENT) return;
        if (!(v >> 14 & 0x1F) && !(v >> 19 & 0x1F) && id != CORE_PMU && id != CORE_GCI) continue;
        if (erom_regs(b, &e, &base, &wrap)) continue;
        if (b->ncores < MAXCORES) {
            struct core *c = &b->cores[b->ncores++];
            c->id = id; c->rev = (u8)(v >> 24); c->base = base; c->wrap = wrap;
        }
    }
}

/* ---- RAM (brcmf_chip_get_raminfo) ---- */
static u32 ram_base(struct bcm *b)
{
    switch (b->chip) {
    case 0x4350: case 0x4354: case 0x4356: case 43567: case 43569: case 43570: case 0x4358: case 43602: case 0x4371:
        return 0x180000;
    case 43465: case 43525: case 0x4365: case 0x4366: case 43664: case 43666:
        return 0x200000;
    case 0x4359:
        return b->rev < 9 ? 0x180000 : 0x160000;
    }
    return 0;
}
static u32 ram_size(struct bcm *b)
{
    struct core *c;
    u32 size = 0;
    if ((c = bcm_core(b, CORE_ARM_CR4, 0))) {                   /* brcmf_chip_tcm_ramsize */
        u32 cap = bp_read(b, c->base + 0x04), n = (cap & 0xF) + (cap >> 4 & 0xF);
        for (u32 i = 0; i < n; i++) {
            u32 v;
            bp_write(b, c->base + 0x40, i);
            v = bp_read(b, c->base + 0x44);
            size += ((v & 0x7F) + 1) * ((v & 0x200) ? 1024 : 8192);
        }
    } else if ((c = bcm_core(b, CORE_SYS_MEM, 0))) {            /* brcmf_chip_sysmem_ramsize */
        u32 v, rom, n;
        if ((bp_read(b, c->wrap + IOCTL) & 3) != IOCTL_CLK || (bp_read(b, c->wrap + RESET_CTL) & 1)) core_reset(b, c, 0, 0, 0);
        v = bp_read(b, c->base);
        if (c->rev >= 12) { rom = v >> 24; n = v >> 16 & 0xFF; } else { rom = v >> 5 & 0x1F; n = v & 0x1F; }
        for (u32 i = 0; i < n; i++) {
            bp_write(b, c->base + 0x10, i + rom);
            size += ((bp_read(b, c->base + 0x40) & 0x7F) + 1) * 8192;
        }
    }
    return size;
}

/* ---- reset (brcmf_pcie_reset_device, for PCIe cores before rev 64) ---- */
static void reset_device(struct bcm *b)
{
    static const u16 cfg[] = { 0x4, 0x4C, 0x58, 0x5C, 0x60, 0x64, 0xDC, 0x228, 0x248, 0x4E0, 0x4F4 };
    u32 lsc = cfg32(b, CFG_LINK_CTRL), v;
    cfg32w(b, CFG_LINK_CTRL, lsc & ~3u);                        /* ASPM off meanwhile */
    bp_write(b, ENUM_BASE + CC_WATCHDOG, 4);
    wait_ms(100);
    b->win = ~0u;
    cfg32w(b, CFG_LINK_CTRL, lsc);
    if (bcm_core(b, CORE_PCIE2, 0)->rev <= 13)
        for (unsigned i = 0; i < ARRAY_LEN(cfg); i++) {
            pcie_write(b, PCIE_CONFIGADDR, cfg[i]);
            v = pcie_read(b, PCIE_CONFIGDATA);
            pcie_write(b, PCIE_CONFIGDATA, v);
        }
    v = pcie_read(b, PCIE_MAILBOXINT);
    if (v != 0xFFFFFFFF) pcie_write(b, PCIE_MAILBOXINT, v);
}

/* a memory BAR's size: decoding off while it's written with ones */
#ifndef BCM_SIM
static u32 bar_len(struct bcm *b, int reg)
{
    u32 cmd = cfg32(b, 4) & 0xFFFF, old = cfg32(b, reg), m;
    cfg32w(b, 4, cmd & ~7u);
    cfg32w(b, reg, 0xFFFFFFFF);
    m = cfg32(b, reg) & ~0xFu;
    cfg32w(b, reg, old);
    cfg32w(b, 4, cmd);
    return m ? ~m + 1 : 0;
}
#endif

/* brcmf_pcie_get_resource. Interrupts stay off: the card is polled. */
int bcm_map(struct bcm *b)
{
    b->win = ~0u;
#ifndef BCM_SIM
    K->pci_d0(&b->pci);
    b->tcm_len = bar_len(b, 0x18);
    b->regs = K->map_bar(&b->pci, 0, 32 * 1024);
    if (b->tcm_len) b->tcm = K->map_bar(&b->pci, 2, b->tcm_len);
    if (!b->tcm) b->tcm_len = 0;
    if (!b->regs) { LOG("its registers couldn't be mapped\n"); return E_IO; }
#else
    b->tcm_len = sim_tcm_size();
#endif
    cfg32w(b, 4, (cfg32(b, 4) & 0xFFFF) | 0x402);               /* memory, INTx off */
    return 0;
}

static void read_chip(struct bcm *b, u32 id)
{
    b->chip = id & 0xFFFF;
    b->rev = id >> 16 & 0xF;
    snprintf(b->chipname, sizeof b->chipname, b->chip > 0xA000 || b->chip < 0x4000 ? "BCM%d" : "BCM%x", b->chip);
}

int bcm_probe(struct bcm *b)
{
    struct core *p;
    u32 id;
    int e = bcm_map(b);
    if (e) return e;
    if (!b->tcm_len) { LOG("the card has no memory window (BAR 2)\n"); return E_IO; }
    id = bp_read(b, ENUM_BASE);
    if (id == 0xFFFFFFFF) { LOG("the chip doesn't answer\n"); return E_IO; }
    read_chip(b, id);
    if ((id >> 28) != 1) { LOG("%s: backplane type %u: not one of brcmfmac's\n", b->chipname, id >> 28); return E_UNSUP; }
    find_cores(b);
    p = bcm_core(b, CORE_PCIE2, 0);
    LOG("%s rev %u, %d cores, PCIe core rev %d\n", b->chipname, b->rev, b->ncores, p ? p->rev : -1);
    if (!p || !arm_core(b) || !bcm_core(b, CORE_80211, 0)) {
        for (int i = 0; i < b->ncores; i++)
            LOG("  core %03x rev %u at %08x, %08x\n", b->cores[i].id, b->cores[i].rev, b->cores[i].base, b->cores[i].wrap);
        LOG("not the cores of a card with its own firmware\n");
        return E_UNSUP;
    }
    if (p->rev >= 64) { LOG("a PCIe core this new (rev %u) isn't driven yet\n", p->rev); return E_UNSUP; }
    set_passive(b);
    reset_device(b);
    set_passive(b);
    b->rambase = ram_base(b);
    b->ramsize = ram_size(b);
    if (!b->rambase || !b->ramsize || b->ramsize > 4u << 20 || b->rambase + b->ramsize > b->tcm_len) {
        LOG("RAM: %u KB at %x, window %u KB: not usable\n", b->ramsize >> 10, b->rambase, b->tcm_len >> 10);
        return E_UNSUP;
    }
    LOG("RAM: %u KB at %x\n", b->ramsize >> 10, b->rambase);
    return 0;
}

/* ---- NVRAM (firmware.c: brcmf_fw_nvram_strip): the text file's name=value
   lines one after the other, NUL-ended, then a length word. Some files hold
   several cards' settings: ours are picked by PCI domain (Linux says 1, for
   real buses) and bus number. ---- */
static int starts(const u8 *p, const char *s) { return !strncmp((const char *)p, s, strlen(s)); }
#define NVRAM_MAX 64000

static void nv_pick_v1(u8 **nv, u32 *n, unsigned bus, int *boardrev)      /* devpath0=pcie/1/2/, 0:name=value */
{
    char a[24], c[24];
    u8 *o = zalloc(*n + 32), id = 0;
    u32 i, j = 0;
    int found = 0;
    snprintf(a, sizeof a, "=pci/1/%u", bus);
    snprintf(c, sizeof c, "=pcie/1/%u", bus);
    for (i = 0; i < *n && !found; i += strlen((char *)*nv + i) + 1)
        if (starts(*nv + i, "devpath") && (*nv)[i + 7] && (starts(*nv + i + 8, a) || starts(*nv + i + 8, c))) { id = (*nv)[i + 7]; found = 1; }
    if (o && found)
        for (i = 0; i < *n; i += strlen((char *)*nv + i) + 1)
            if ((*nv)[i] == id && (*nv)[i + 1] == ':') {
                if (starts(*nv + i + 2, "boardrev")) *boardrev = 1;
                strcpy((char *)o + j, (char *)*nv + i + 2);
                j += strlen((char *)o + j) + 1;
            }
    free(*nv);
    *nv = o; *n = j;
}
static void nv_pick_v2(u8 **nv, u32 *n, unsigned bus, int *boardrev)      /* pcie/1/2/name=value */
{
    char a[24];
    u8 *o = zalloc(*n + 32);
    u32 j = 0;
    unsigned l = snprintf(a, sizeof a, "pcie/1/%u/", bus);
    if (o)
        for (u32 i = 0; i < *n; i += strlen((char *)*nv + i) + 1)
            if (starts(*nv + i, a)) {
                if (starts(*nv + i + l, "boardrev")) *boardrev = 1;
                strcpy((char *)o + j, (char *)*nv + i + l);
                j += strlen((char *)o + j) + 1;
            }
    free(*nv);
    *nv = o; *n = j;
}

u8 *bcm_nvram(const u8 *in, u32 len, unsigned bus, u32 *outlen)
{
    u8 *nv = zalloc((len < NVRAM_MAX ? len : NVRAM_MAX) + 64);
    u32 n = 0, i = 0, tok;
    int v1 = 0, v2 = 0, boardrev = 0;
    if (!nv) return 0;
    while (i < len) {
        u32 s, e, eq;
        while (i < len && (in[i] == ' ' || in[i] == '\t' || in[i] == '\r' || in[i] == '\n' || !in[i])) i++;
        s = i;
        while (i < len && in[i] != '\n' && in[i]) i++;
        for (e = s; e < i && in[e] >= 0x20 && in[e] < 0x7F && in[e] != '#'; e++) ;     /* the value ends at a comment, a CR */
        for (eq = s; eq < e && in[eq] != '=' && in[eq] != ' '; eq++) ;
        if (s == e || eq == e || in[eq] != '=' || (e - s >= 4 && starts(in + s, "RAW1"))) continue;
        if (e - s > 7 && starts(in + s, "devpath")) v1 = 1;
        if (e - s > 5 && starts(in + s, "pcie/")) v2 = 1;
        if (e - s > 8 && starts(in + s, "boardrev")) boardrev = 1;
        if (n + (e - s) + 1 >= NVRAM_MAX) break;
        memcpy(nv + n, in + s, e - s);
        n += e - s;
        nv[n++] = 0;
    }
    if (v1) { boardrev = 0; nv_pick_v1(&nv, &n, bus, &boardrev); }
    else if (v2) { boardrev = 0; nv_pick_v2(&nv, &n, bus, &boardrev); }
    if (!nv || !n) { free(nv); return 0; }
    if (!boardrev) { strcpy((char *)nv + n, "boardrev=0xff"); n += 14; }
    nv[n++] = 0;
    while (n & 3) nv[n++] = 0;
    tok = n / 4;
    tok = ~tok << 16 | (tok & 0xFFFF);
    memcpy(nv + n, &tok, 4);
    *outlen = n + 4;
    return nv;
}

/* ---- the firmware ---- */
static void tcm_put(struct bcm *b, u32 at, const u8 *p, u32 n)
{
    u32 i = 0;
    for (; i + 4 <= n; i += 4) { u32 v; memcpy(&v, p + i, 4); tcm32w(b, at + i, v); }
    if (i < n) { u32 v = 0; memcpy(&v, p + i, n - i); tcm32w(b, at + i, v); }
}

/* brcmf_pcie_43602_apple_femctrl: some MacBook Pros' 5 GHz needs this bit */
static void apple_femctrl(struct bcm *b)
{
    u16 s = b->c->sub_device;
    u32 v;
    if (b->c->sub_vendor != 0x106B || (s != 0x0157 && s != 0x015A && s != 0x0173)) return;
    v = bp_read(b, ENUM_BASE + CC_CHIPCONTROL);
    if (!(v & 0x10)) bp_write(b, ENUM_BASE + CC_CHIPCONTROL, v | 0x10);
}

/* brcmf_pcie_init_share_ram_info */
static int read_shared(struct bcm *b, u32 at)
{
    b->shared = at;
    b->shflags = tcm32(b, at);
    b->shver = (u8)b->shflags;
    if (b->shver < 5 || b->shver > 7) { LOG("the firmware speaks protocol %u, not 5 to 7\n", b->shver); return E_UNSUP; }
    b->idx_sz = !(b->shflags & 0x10000) ? 0 : (b->shflags & 0x100000) ? 2 : 4;
    b->max_rxpost = tcm16(b, at + 34);
    if (!b->max_rxpost || b->max_rxpost > NRXBUF) b->max_rxpost = NRXBUF;
    b->rx_dataoffset = (u16)tcm32(b, at + 36);
    b->htod_mb = tcm32(b, at + 40);
    b->dtoh_mb = tcm32(b, at + 44);
    b->ringinfo = tcm32(b, at + 48);
    b->mb_via_ctl = 0;
    if (b->shver >= 6) {
        u32 cap = b->shver | 0x1000;                            /* (no out-of-band deep sleep) */
        b->mb_via_ctl = !(b->shflags & 0x2000000);
        if (b->shflags & 0x10000000) cap |= 0x400;              /* we tell it when the host is ready */
        tcm32w(b, at + 84, cap);
        tcm32w(b, at + 112, 0);
    }
    b->con_base = tcm32(b, at + 20);
    b->con_buf = b->con_size = 0;
    if (b->con_base && b->con_base + 20 <= b->tcm_len) {
        b->con_buf = tcm32(b, b->con_base + 8);
        b->con_size = tcm32(b, b->con_base + 12);
        if (b->con_size > 65536 || b->con_buf + b->con_size > b->tcm_len) b->con_size = 0;
    }
    return 0;
}

/* brcmf_pcie_download_fw_nvram */
static int download(struct bcm *b, const u8 *fw, u32 fwlen, const u8 *nv, u32 nvlen)
{
    struct core *a = arm_core(b);
    u32 top = b->rambase + b->ramsize, was, v, first;
    if (b->chip == 43602) {                                     /* brcmf_pcie_enter_download_state */
        apple_femctrl(b);
        for (u32 bank = 5; bank <= 7; bank += 2) {
            bp_write(b, a->base + 0x40, bank);
            bp_write(b, a->base + 0x4C, 0);
        }
    }
    tcm_put(b, b->rambase, fw, fwlen);
    first = le32(fw);
    tcm32w(b, top - 4, 0);
    if (nv) tcm_put(b, top - nvlen, nv, nvlen);
    if (tcm32(b, b->rambase) != first || tcm32(b, b->rambase + (fwlen / 2 & ~3u)) != le32(fw + (fwlen / 2 & ~3u))) {
        LOG("the firmware didn't reach the chip's memory\n");
        return E_IO;
    }
    was = tcm32(b, top - 4);
    if (b->chip == 43602) {                                     /* brcmf_pcie_exit_download_state */
        struct core *m = bcm_core(b, CORE_INTERNAL_MEM, 0);
        if (m) core_reset(b, m, 0, 0, 0);
    }
    tcm32w(b, 0, first);                                        /* the reset vector */
    core_reset(b, a, IOCTL_CPUHALT, 0, 0);
    /* it runs when it has put its shared area's address in the last word */
    for (int i = 0; i < 100; i++) {
        wait_ms(50);
        v = tcm32(b, top - 4);
        if (v != was) {
            if (v < b->rambase || v >= top) { LOG("the firmware's shared area is at %08x: not in its memory\n", v); return E_IO; }
            return read_shared(b, v);
        }
    }
    LOG("the firmware didn't start (5 seconds)\n");
    return E_TIMEOUT;
}

int bcm_boot(struct bcm *b)
{
    const char *const *f = bcm_firmware_for(b->chip, b->rev);
    const u8 *fw, *nvf, *p;
    u8 *nv = 0;
    u32 len, nvflen = 0, nvlen = 0;
    int e;

    b->alive = b->up = b->dead = 0;
    if (!f) { LOG("no firmware is known for %s rev %u\n", b->chipname, b->rev); return E_UNSUP; }
    b->fw_name = f[0];
    fw = K->firmware(f[0], &len);
    if (!fw || len < 1024) { LOG("no firmware file (%s in C:\\LIB\\FIRMWARE)\n", f[0]); return E_NOFW; }
    b->fw_len = len;

    set_passive(b);
    reset_device(b);
    set_passive(b);
    /* brcmf_pcie_attach: BAR 1's window may not be sized right */
    pcie_write(b, PCIE_CONFIGADDR, 0x4E0);
    pcie_write(b, PCIE_CONFIGDATA, pcie_read(b, PCIE_CONFIGDATA));
    pcie_write(b, PCIE_MAILBOXMASK, 0);

    cfg32w(b, 4, (cfg32(b, 4) & 0xFFFF) | 4);                   /* bus master: only now that nothing old runs in it */

    b->ramsize = ram_size(b);
    if (len >= 0x74 && le32(fw + 0x6C) == 0x534D4152) b->ramsize = le32(fw + 0x70);    /* the firmware says how much is its */
    if (len + 8192 > b->ramsize || b->rambase + b->ramsize > b->tcm_len) {
        LOG("firmware %u KB, RAM %u KB: the wrong file?\n", len >> 10, b->ramsize >> 10);
        return E_BAD;
    }
    nvf = K->firmware(f[1], &nvflen);
    if (nvf) {
        nv = bcm_nvram(nvf, nvflen, b->pci.bus, &nvlen);
        if (!nv) LOG("%s: nothing for this card in it: left out\n", f[1]);
        else if (nvlen + len + 4096 > b->ramsize) { LOG("%s: too big: left out\n", f[1]); free(nv); nv = 0; }
    }
    b->have_nvram = nv != 0;
    p = K->firmware(f[2], 0);
    b->have_clm = p != 0;
    LOG("starting %s (%u bytes)%s\n", f[0], len, nv ? ", with its NVRAM file" : "");
    e = download(b, fw, len, nv, nvlen);
    free(nv);
    if (e) { bcm_console(b, 12); return e; }
    LOG("firmware up: protocol %u, %u receive buffers, indices in %s memory\n", b->shver, b->max_rxpost, b->idx_sz ? "our" : "its");
    if ((e = bcm_rings_init(b)) != 0) return e;
    b->alive = 1;
    if (b->shflags & 0x10000000) pcie_write(b, 0x144, 1);      /* brcmf_pcie_hostready */
    return 0;
}

/* ---- mailbox data ---- */
/* brcmf_pcie_send_mb_data, for firmware that takes it in its memory */
static void send_mb_tcm(struct bcm *b, u32 data)
{
    for (int i = 0; tcm32(b, b->htod_mb); i++) {
        if (i == 100) return;
        wait_us(100);
    }
    tcm32w(b, b->htod_mb, data);
    cfg32w(b, CFG_SBMBX, 1);
    if (bcm_core(b, CORE_PCIE2, 0)->rev <= 13) cfg32w(b, CFG_SBMBX, 1);
}
/* brcmf_pcie_handle_mb_data */
void bcm_mbdata(struct bcm *b, u32 d)
{
    if (d & 2) {                                                /* it wants to sleep deeply: fine */
        if (b->mb_via_ctl) bcm_h2d_mb(b, 2); else send_mb_tcm(b, 2);
    }
    if (d & 0x10000000 && !b->dead) {
        LOG("the firmware stopped\n");
        b->dead = 1;
        bcm_console(b, 20);
    }
}

/* what the interrupt handler would look at (brcmf_pcie_isr_thread) */
void bcm_doorbell(struct bcm *b) { pcie_write(b, 0x140, 1); }
int bcm_check_mb(struct bcm *b)
{
    u32 st = pcie_read(b, PCIE_MAILBOXINT), d;
    if (st == 0xFFFFFFFF) {
        if (!b->dead) LOG("the card is gone from the bus\n");
        b->dead = 1;
        return -1;
    }
    if (st) pcie_write(b, PCIE_MAILBOXINT, st);
    if ((st & 0x300) && b->dtoh_mb && (d = tcm32(b, b->dtoh_mb)) != 0) {
        tcm32w(b, b->dtoh_mb, 0);
        bcm_mbdata(b, d);
    }
    return 0;
}

/* ---- the firmware's console: a ring of text in its memory ---- */
int bcm_console_text(struct bcm *b, char *out, unsigned room)
{
    u32 at, n, k = 0;
    if (!room) return 0;
    out[0] = 0;
    if (!b->con_size || !b->con_base) return 0;
    at = tcm32(b, b->con_base + 16);
    if (at >= b->con_size) return 0;
    n = room - 1 < b->con_size ? room - 1 : b->con_size;
    for (u32 i = b->con_size - n; i < b->con_size; i++) {
        u8 ch = tcm8(b, b->con_buf + (at + i) % b->con_size);
        if (ch == '\n' || (ch >= 32 && ch < 127)) out[k++] = (char)ch;
    }
    out[k] = 0;
    return (int)k;
}
void bcm_console(struct bcm *b, int lines)
{
    static char t[2048];
    int n = bcm_console_text(b, t, sizeof t), i = n;
    if (!n) return;
    if (i && t[i - 1] == '\n') t[--i] = 0;
    for (; i > 0; i--) if (t[i - 1] == '\n' && --lines <= 0) break;
    LOG("the firmware's own log:\n");
    for (char *p = t + i; *p;) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        if (*p) LOG("  | %s\n", p);
        if (!e) break;
        p = e + 1;
    }
}
