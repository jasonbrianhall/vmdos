/* BCM43SIM.VMD: a pretend BCM4350 under BCM43XX.VMD's code (built with
   BCM_SIM: every register, chip memory and PCI configuration access comes
   here). It is meant to be fussier than the real one: what a real chip or its
   firmware wouldn't take is counted in sim_errors and logged.

   The chip: backplane window, the table of cores, their wrappers and resets,
   the ARM's RAM banks, the PCIe core's mailbox. Its "firmware" starts when
   the ARM is let go with a whole firmware image in its memory, and speaks the
   message ring protocol (version sim_proto: 5, 6 or 7), commands and events.
   Around it are access points:
     vmdos-sim   open, channel 6
     vmdos-wpa   WPA2-PSK, AES, channel 36 (and a weaker one on channel 1)
     vmdos-mix   WPA2-PSK, AES with a TKIP group key, channel 11
     vmdos-hid   hidden, WPA2-PSK, channel 3
     vmdos-wpa3 (SAE only), vmdos-ent (802.1X), vmdos-wep
   Passphrase: vmdospass1. Each joined one answers broadcasts of type 88B5h
   (PKTTEST.COM's) from 02:00:00:00:00:99, and sends message 3 twice.

   In QEMU: -device pcnet, VMMOD LOAD BCM43SIM (it wants a real
   brcm/brcmfmac4350-pcie.bin, or any file of that name and size). */
#include "../bcm43xx/bcm.h"

int sim_proto = 5;
int sim_dma_idx;                    /* 0, 2 or 4: ring indices in the host's memory */
int sim_errors;
int sim_ssb;                        /* the chip is an old BCM4312 (for bcm_ident.c) */
int sim_mute;                       /* 1: the firmware never starts; 2: it answers no more */
int sim_own_rsn;                    /* the firmware changes the RSN element it's given */
int sim_keys_pair, sim_keys_group;  /* keys installed */
int sim_echoed;
int sim_rekey;                      /* set: a new group key, now */
int sim_kick;                       /* set: the access point sends us away */

#define ERR(...) do { sim_errors++; K->log("bcm43sim: ERROR: " __VA_ARGS__); } while (0)
#define RAMBASE 0x180000u
#define RAMSIZE 0xC0000u
#define TCMSIZE 0x400000u
#define SHARED  (RAMBASE + 0xB0000)
#define RINGINF (SHARED + 0x100)
#define RINGMEM (SHARED + 0x200)
#define IDX     (SHARED + 0x400)
#define CONS    (SHARED + 0xC00)
#define CONBUF  (SHARED + 0xD00)
#define NSUB    8

static u8 *ram;                     /* TCM up to the end of the RAM */
static u32 cfgsp[64], window;
static u32 mbint, cfgaddr;
static u32 bankidx;
static struct { u32 id, rev, base, ioctl, reset; } core[] = {
    { 0x800, 48, 0x18000000, 1, 0 }, { 0x812, 42, 0x18001000, 1, 0 }, { 0x83E, 4, 0x18002000, 1, 0 }, { 0x83C, 11, 0x18003000, 1, 0 },
};
enum { NCORE = 4, ARM = 2 };
static u32 erom[64]; static int nerom;

static u32 boot_at; static int running, booting;

static u32 rd32(u32 a) { u32 v; memcpy(&v, ram + a, 4); return v; }
static u16 rd16(u32 a) { u16 v; memcpy(&v, ram + a, 2); return v; }
static void wr32(u32 a, u32 v) { memcpy(ram + a, &v, 4); }
static void wr16(u32 a, u16 v) { memcpy(ram + a, &v, 2); }

static void setup(void)
{
    if (ram) return;
    ram = K->page_alloc(RAMBASE + RAMSIZE);
    for (int i = 0; i < NCORE; i++) {
        erom[nerom++] = 0x4BF00001 | core[i].id << 8;
        erom[nerom++] = core[i].rev << 24 | 1 << 14 | 1 << 9 | 1 << 4 | 1;
        erom[nerom++] = 0x00000003;                             /* master port */
        erom[nerom++] = core[i].base | 5;                       /* 4 KB, slave */
        if (i == 1) { erom[nerom++] = 0x18200000 | 3 << 4 | 5; erom[nerom++] = 0x00100000; }   /* a big region: skipped */
        erom[nerom++] = (core[i].base + 0x100000) | 3 << 6 | 5; /* its wrapper */
    }
    erom[nerom++] = 0xF;
    cfgsp[0x18 / 4] = 0xE000000C;
}
u32 sim_tcm_size(void) { setup(); return TCMSIZE; }

void sim_chip_reset(void)
{
    running = booting = 0;
    window = 0x18000000;
    for (int i = 0; i < NCORE; i++) { core[i].ioctl = 1; core[i].reset = 0; }
    core[ARM].ioctl = 0x21;
    mbint = 0;
}

/* ---- PCI configuration ---- */
u32 sim_cfg_read(struct bcm *b, int off) { setup(); return off == 0x80 ? window : cfgsp[off / 4 & 63]; }
void sim_cfg_write(struct bcm *b, int off, u32 v)
{
    setup();
    if (off == 0x80) { if (v & 0xFFF) ERR("window %08x\n", v); window = v; }
    else if (off == 0x98) mbint |= 0;
    else cfgsp[off / 4 & 63] = v;
}

static void dongle(void);

/* ---- registers ---- */
u32 sim_reg_read(struct bcm *b, u32 off, int size)
{
    u32 a = window + off;
    if (off >= 0x1000) { ERR("register offset %x\n", off); return 0xFFFFFFFF; }
    if (sim_ssb) {                  /* a BCM4312: ChipCommon, 802.11 (LP-PHY), PCIe, one core each 4 KB */
        static const u32 id[3] = { 0x800, 0x812, 0x820 };
        u32 i = (a - 0x18000000) >> 12;
        if (a == 0x18000000) return 0x03114312;
        if (i < 3 && (a & 0xFFF) == 0xFFC) return 0x42430000 | id[i] << 4 | (i == 1 ? 15 : 2);
        if (i == 1 && (a & 0xFFF) == 0xF98) return 0x00010000;
        if (i == 1 && (a & 0xFFF) == 0x3E0 && size == 2) return 0x7501;
        return 0xFFFFFFFF;
    }
    if (a == 0x18000000) return 1u << 28 | 8 << 16 | 0x4350;
    if (a == 0x180000FC) return 0x18109000;
    if (a >= 0x18109000 && a < 0x18109000 + 4 * (u32)nerom) return erom[(a - 0x18109000) / 4];
    for (int i = 0; i < NCORE; i++) {
        if (a == core[i].base + 0x100000 + 0x408) return core[i].ioctl;
        if (a == core[i].base + 0x100000 + 0x800) return core[i].reset;
        if ((a & ~0xFFFu) == core[i].base && core[i].reset) { ERR("core %x read in reset\n", core[i].id); return 0xFFFFFFFF; }
    }
    if (a == 0x18002004) return 0x24;                           /* 4 + 2 banks */
    if (a == 0x18002044) return 15;                             /* of 128 KB */
    if (a == 0x18003048) { dongle(); return mbint; }
    if (a == 0x18003124) return cfgaddr == 0x4E0 ? 0x16 : 0;
    if (a == 0x180013E0) return 0xB01;                          /* AC-PHY rev 1 */
    if (a == 0x18000028 || a == 0x18003120 || a == 0x1800304C) return 0;
    ERR("read of %08x\n", a);
    return 0xFFFFFFFF;
}
static void arm_start(void)
{
    u32 tok = rd32(RAMBASE + RAMSIZE - 4);
    if (rd32(0) != rd32(RAMBASE)) { ERR("no reset vector: %08x, not %08x\n", rd32(0), rd32(RAMBASE)); return; }
    if (tok && ((tok ^ tok >> 16) & 0xFFFF) != 0xFFFF) { ERR("NVRAM length word %08x\n", tok); return; }
    if (sim_mute == 1) return;
    booting = 1;
    boot_at = 3;
}
void sim_reg_write(struct bcm *b, u32 off, u32 v)
{
    u32 a = window + off;
    if (sim_ssb) { ERR("write to the old chip\n"); return; }
    if (off >= 0x1000) { ERR("register offset %x\n", off); return; }
    if (a == 0x18000080) { if (v) sim_chip_reset(); return; }
    for (int i = 0; i < NCORE; i++) {
        if (a == core[i].base + 0x100000 + 0x408) {
            int was = core[i].ioctl;
            core[i].ioctl = v;
            if (i == ARM && !core[i].reset && (was & 0x20) && !(v & 0x20)) arm_start();
            return;
        }
        if (a == core[i].base + 0x100000 + 0x800) {
            int was = core[i].reset;
            core[i].reset = v & 1;
            if (i == ARM && v & 1) running = booting = 0;
            else if (i == ARM && was && !(core[i].ioctl & 0x20)) arm_start();
            return;
        }
        if ((a & ~0xFFFu) == core[i].base && core[i].reset) { ERR("core %x written in reset\n", core[i].id); return; }
    }
    if (a == 0x18002040) { bankidx = v; return; }
    if (a == 0x1800204C) return;
    if (a == 0x18003048) { mbint &= ~v; return; }
    if (a == 0x1800304C) return;
    if (a == 0x18003120) { cfgaddr = v; return; }
    if (a == 0x18003124) return;
    if (a == 0x18003140 || a == 0x18003144) return;             /* the doorbell: dongle() looks anyway */
    ERR("write of %08x to %08x\n", v, a);
}

/* ---- the chip's memory ---- */
u32 sim_tcm_read(struct bcm *b, u32 off, int size)
{
    if (off + size > RAMBASE + RAMSIZE || off & (size - 1)) { ERR("memory read at %x\n", off); return 0xFFFFFFFF; }
    return size == 1 ? ram[off] : size == 2 ? rd16(off) : rd32(off);
}
void sim_tcm_write(struct bcm *b, u32 off, u32 v, int size)
{
    if (off + size > RAMBASE + RAMSIZE || off & (size - 1)) { ERR("memory write at %x\n", off); return; }
    if (size == 2) wr16(off, (u16)v); else wr32(off, v);
}

/* ================ the firmware ================ */
static void con(const char *s)
{
    u32 at = rd32(CONS + 16);
    for (; *s; s++) { ram[CONBUF + at] = (u8)*s; at = (at + 1) % 512; }
    wr32(CONS + 16, at);
}

static u32 h_r[3], d_w[3];          /* what we've read of h2d ctl, rxpost, flow; written of d2h */
static u8 *flowbuf; static int flow_on;
static u32 q_ev[16], q_ioc[16], q_rx[2100]; static u32 q_eva[16], q_ioca[16], q_rxa[2100];
static int n_ev, n_ioc, n_rx;

static u32 ringfield(int i, int off) { return rd32(RINGMEM + 16 * i + off); }
static u16 *hostidx(int kind, int i)    /* 0 h2d w, 1 h2d r, 2 d2h w, 3 d2h r */
{
    return (u16 *)(uintptr_t)(rd32(RINGINF + 20 + 8 * kind) + i * sim_dma_idx);
}
static u32 get_idx(int kind, int i) { return sim_dma_idx ? *hostidx(kind, i) : rd16(IDX + kind * 0x40 + 4 * i); }
static void set_idx(int kind, int i, u32 v) { if (sim_dma_idx) *hostidx(kind, i) = (u16)v; else wr16(IDX + kind * 0x40 + 4 * i, (u16)v); }

static void d2h(int ring, const void *msg, unsigned len)       /* ring: 0 ctl, 1 tx, 2 rx */
{
    u32 depth = ringfield(2 + ring, 4) & 0xFFFF, item = ringfield(2 + ring, 4) >> 16;
    u8 *buf = (u8 *)(uintptr_t)ringfield(2 + ring, 8);
    if ((d_w[ring] + 1) % depth == get_idx(3, ring)) { ERR("ring %d to the host is full\n", ring); return; }
    memset(buf + d_w[ring] * item, 0, item);
    memcpy(buf + d_w[ring] * item, msg, len < item ? len : item);
    d_w[ring] = (d_w[ring] + 1) % depth;
    set_idx(2, ring, d_w[ring]);
    mbint |= 0x10000;
}

/* ---- the access points ---- */
struct ap {
    const char *ssid; u8 bssid[6]; u8 ch; signed char rssi; u8 kind;    /* 0 open, 1 WPA2, 2 WPA2 with TKIP group, 3 SAE, 4 802.1X, 5 WEP */
    u8 hidden;
};
static const struct ap aps[] = {
    { "vmdos-sim", { 2, 0, 0, 0, 0, 1 }, 6, -50, 0, 0 }, { "vmdos-wpa", { 2, 0, 0, 0, 0, 2 }, 1, -70, 1, 0 },
    { "vmdos-wpa", { 2, 0, 0, 0, 0, 3 }, 36, -45, 1, 0 }, { "vmdos-mix", { 2, 0, 0, 0, 0, 4 }, 11, -60, 2, 0 },
    { "vmdos-hid", { 2, 0, 0, 0, 0, 5 }, 3, -62, 1, 1 }, { "vmdos-wpa3", { 2, 0, 0, 0, 0, 6 }, 40, -55, 3, 0 },
    { "vmdos-ent", { 2, 0, 0, 0, 0, 7 }, 44, -56, 4, 0 }, { "vmdos-wep", { 2, 0, 0, 0, 0, 8 }, 9, -57, 5, 0 },
};
static unsigned rsn_of(const struct ap *a, u8 *o)
{
    static const u8 t[22] = { 0x30, 20, 1, 0, 0, 0x0F, 0xAC, 4, 1, 0, 0, 0x0F, 0xAC, 4, 1, 0, 0, 0x0F, 0xAC, 2, 0x0C, 0 };
    if (a->kind < 1 || a->kind > 4) return 0;
    memcpy(o, t, 22);
    if (a->kind == 2) o[7] = 2;
    if (a->kind == 3) { o[19] = 8; o[20] = 0xCC; }
    if (a->kind == 4) o[19] = 1;
    return 22;
}

static u8 mac[6] = { 0x00, 0x10, 0x18, 0x43, 0x50, 0x01 };
static u8 evmask[18], wpaie[64]; static unsigned wpaie_len;
static int radio, infra, wsec, wpa_auth, scanning, scan_at; static u32 scan_t; static char scan_ssid[33];
static const struct ap *cur;        /* associated with */
static const struct ap *join; static int join_t;
static u8 pmk[32], anonce[32], ptk[48], gtk[32], gtk2[32]; static unsigned gtk_len, gtk_id;
static uint64_t replay; static int hs, hs_t, hs_try, open4data; static u8 tk_in[16]; static int tk_have;

static void event(u32 type, u32 status, u32 reason, unsigned flags, const u8 *addr, const void *data, unsigned dlen)
{
    struct { u8 t, ifidx, fl, r; u32 id; u16 st, ring; u16 len, seq, r2[4]; } m;
    u8 *f;
    if (!(evmask[type / 8] >> type % 8 & 1)) return;
    if (!n_ev) { ERR("no event buffer\n"); return; }
    f = (u8 *)(uintptr_t)q_eva[0];
    memset(&m, 0, sizeof m);
    m.t = 0xE; m.id = q_ev[0]; m.len = (u16)(72 + dlen);
    n_ev--;
    memmove(q_ev, q_ev + 1, 4 * n_ev); memmove(q_eva, q_eva + 1, 4 * n_ev);
    memset(f, 0, 72);
    memcpy(f, mac, 6);
    put_be16(f + 12, 0x886C);
    put_be16(f + 14, 0x8001); f[18] = 0; memcpy(f + 19, "\x00\x10\x18", 3); put_be16(f + 22, 1);
    put_be16(f + 24, 2); put_be16(f + 26, flags); put_be32(f + 28, type); put_be32(f + 32, status); put_be32(f + 36, reason);
    put_be32(f + 44, dlen);
    if (addr) memcpy(f + 48, addr, 6);
    memcpy(f + 54, "wl0", 4);
    if (dlen) memcpy(f + 72, data, dlen);
    d2h(0, &m, sizeof m);
}

static void rx_frame(const u8 *f, unsigned len)
{
    struct { u8 t, ifidx, fl, r; u32 id; u16 st, ring, mlen, len, off, flags; u32 s0, s1, r2; } m;
    if (!n_rx) { ERR("no receive buffer\n"); return; }
    memcpy((u8 *)(uintptr_t)q_rxa[0], f, len);
    memset(&m, 0, sizeof m);
    m.t = 0x12; m.id = q_rx[0]; m.len = (u16)len; m.flags = 1;
    n_rx--;
    memmove(q_rx, q_rx + 1, 4 * n_rx); memmove(q_rxa, q_rxa + 1, 4 * n_rx);
    d2h(2, &m, sizeof m);
}

/* ---- the authenticator ---- */
static void wrap(const u8 *kek, const u8 *in, int n, u8 *out)      /* RFC 3394, n 8-byte blocks */
{
    u8 a[8], x[16];
    memset(a, 0xA6, 8);
    memmove(out + 8, in, 8 * n);
    for (int j = 0; j < 6; j++)
        for (int i = 1; i <= n; i++) {
            memcpy(x, a, 8); memcpy(x + 8, out + 8 * i, 8);
            aes_encrypt(kek, x, x);
            memcpy(a, x, 8);
            a[7] ^= (u8)(n * j + i);
            memcpy(out + 8 * i, x + 8, 8);
        }
    memcpy(out, a, 8);
}
static void eapol_out(unsigned info, const u8 *kd, unsigned kl)
{
    u8 f[14 + 99 + 128], *e = f + 14, mic[20];
    memset(f, 0, sizeof f);
    memcpy(f, mac, 6); memcpy(f + 6, cur->bssid, 6); put_be16(f + 12, 0x888E);
    e[0] = 2; e[1] = 3; put_be16(e + 2, 95 + kl);
    e[4] = 2; put_be16(e + 5, info | 2); put_be16(e + 7, 16);
    replay++;
    put_be32(e + 9, (u32)(replay >> 32)); put_be32(e + 13, (u32)replay);
    if (info & 8) memcpy(e + 17, anonce, 32);
    put_be16(e + 97, kl);
    memcpy(e + 99, kd, kl);
    if (info & 0x100) { hmac_sha1(ptk, 16, e, 99 + kl, mic); memcpy(e + 81, mic, 16); }
    rx_frame(f, 14 + 99 + kl);
}
static void msg1(void) { hs = 1; hs_t = *K->ticks; hs_try++; eapol_out(0x88, 0, 0); }
static void keys_msg(int pair)
{
    u8 d[96], w[104]; unsigned n = 0;
    memset(d, 0, sizeof d);
    if (pair) n = rsn_of(cur, d);
    d[n] = 0xDD; d[n + 1] = (u8)(6 + gtk_len); memcpy(d + n + 2, "\x00\x0f\xac\x01", 4); d[n + 6] = (u8)gtk_id;
    memcpy(d + n + 8, gtk, gtk_len);
    n += 8 + gtk_len;
    if (n & 7) { d[n++] = 0xDD; while (n & 7) d[n++] = 0; }
    wrap(ptk + 16, d, (int)n / 8, w);
    eapol_out(pair ? 0x13C8 : 0x1380, w, n + 8);
}
static void deauth(unsigned reason)
{
    const struct ap *a = cur;
    cur = 0; hs = 0; open4data = 0;
    event(6, 0, reason, 0, a->bssid, 0, 0);
    event(16, 0, 2, 0, a->bssid, 0, 0);
}
static void sta_eapol(const u8 *e, unsigned len)
{
    u8 t[512], mic[20];
    unsigned info = be16(e + 5), kl = be16(e + 97);
    if (len < 99 || e[1] != 3 || e[4] != 2 || len != 99 + kl || be16(e + 2) != 95 + kl) { ERR("a broken handshake frame (%u bytes)\n", len); return; }
    if (hs == 1) {                                              /* message 2 */
        u8 d[76]; int ka = memcmp(cur->bssid, mac, 6) < 0, kn = memcmp(anonce, e + 17, 32) < 0;
        memcpy(d, ka ? cur->bssid : mac, 6); memcpy(d + 6, ka ? mac : cur->bssid, 6);
        memcpy(d + 12, kn ? anonce : e + 17, 32); memcpy(d + 44, kn ? e + 17 : anonce, 32);
        prf_sha1(pmk, 32, "Pairwise key expansion", d, 76, ptk, 48);
        if (info != 0x10A) ERR("message 2's key information %04x\n", info);
        if (kl != wpaie[1] + 2u || memcmp(e + 99, wpaie, kl)) ERR("message 2's RSN element isn't the association's\n");
    } else if (hs == 3) { if (info != 0x30A) ERR("message 4's key information %04x\n", info); if (kl) ERR("message 4 has data\n"); }
    else if (hs == 5) { if (info != 0x302) ERR("group message 2's key information %04x\n", info); }
    else { ERR("a handshake frame nobody asked for (%d)\n", hs); return; }
    memcpy(t, e, len); memset(t + 81, 0, 16);
    hmac_sha1(ptk, 16, t, len, mic);
    if (memcmp(mic, e + 81, 16)) { K->log("bcm43sim: bad MIC (wrong passphrase?)\n"); return; }
    if (be32(e + 13) > (u32)replay) ERR("a replay counter from the future\n");
    if (hs == 1) { hs = 3; hs_t = *K->ticks; hs_try = 1; keys_msg(1); keys_msg(1); }   /* message 3, and again as if 4 were lost */
    else if (hs == 3) { if (tk_have && hs_try == 1) ERR("the pairwise key went in before message 4\n"); hs_try++; if (hs_try == 3) hs = 4; }
    else if (hs == 5) hs = 4;
}
static void from_host(const u8 *eth, const u8 *data, unsigned len)
{
    u8 f[1600];
    if (!cur) return;
    if (memcmp(eth + 6, mac, 6)) ERR("a frame with another source address\n");
    if (be16(eth + 12) == 0x888E) { if (cur->kind) sta_eapol(data, len); return; }
    if (cur->kind && !(sim_keys_pair && sim_keys_group && open4data)) { ERR("a frame before the keys\n"); return; }
    if (be16(eth + 12) == 0x88B5 && eth[0] == 0xFF) {
        memcpy(f, mac, 6); memcpy(f + 6, "\2\0\0\0\0\x99", 6); put_be16(f + 12, 0x88B5);
        memcpy(f + 14, data, len);
        rx_frame(f, 14 + len);
        sim_echoed++;
    }
}

/* ---- commands ---- */
static void begin_join(const u8 *p, unsigned len)
{
    char ssid[33]; u32 n = le32(p);
    const u8 *bssid = p + 56;
    unsigned ch = len >= 70 ? le16(p + 68) : 0;
    memset(ssid, 0, 33);
    if (n > 32 || len < 68) { ERR("join of %u bytes\n", len); return; }
    memcpy(ssid, p + 4, n);
    if (len >= 70 && le32(p + 64) != 1) ERR("join: %u channels\n", le32(p + 64));
    join = 0; join_t = 2;
    for (unsigned i = 0; i < ARRAY_LEN(aps); i++)
        if (!strcmp(aps[i].ssid, ssid) && !memcmp(aps[i].bssid, bssid, 6) &&
            (!ch || ch == (aps[i].ch | 0x1000u | (aps[i].ch > 14 ? 0xC000 : 0)))) join = &aps[i];
    if (!join) K->log("bcm43sim: nothing to join there\n");
    else if ((join->kind == 1 || join->kind == 2) && (!(wsec & 4) || wpa_auth != 0x80 || wpaie_len < 22)) { ERR("join without its security set up\n"); }
    else if (!join->kind && (wsec || wpa_auth || wpaie_len)) ERR("security set for an open network\n");
}
static int set_var(const char *n, const u8 *v, unsigned len)
{
    if (!strcmp(n, "cur_etheraddr")) { if (radio && cur) return -4; if (len != 6) ERR("address of %u bytes\n", len); memcpy(mac, v, 6); return 0; }
    if (!strcmp(n, "event_msgs")) { memcpy(evmask, v, len < 18 ? len : 18); return 0; }
    if (!strcmp(n, "escan")) {
        if (!radio) return -9;
        if (len != 72 || le32(v) != 1 || le16(v + 4) != 1) ERR("escan of %u bytes\n", len);
        memset(scan_ssid, 0, 33); if (le32(v + 8) <= 32) memcpy(scan_ssid, v + 12, le32(v + 8));
        scanning = 1; scan_at = 0; scan_t = *K->ticks;
        return 0;
    }
    if (!strcmp(n, "join")) { if (!radio || !infra) return -9; begin_join(v, len); return 0; }
    if (!strcmp(n, "wpaie")) {
        wpaie_len = len; memcpy(wpaie, v, len < 60 ? len : 60);
        if (len && sim_own_rsn) { wpaie[20] = 0x80; }
        return 0;
    }
    if (!strcmp(n, "wsec")) { wsec = le32(v); return 0; }
    if (!strcmp(n, "wpa_auth")) { wpa_auth = le32(v); return 0; }
    if (!strcmp(n, "auth")) return le32(v) ? -2 : 0;
    if (!strcmp(n, "wsec_key")) {
        u32 idx = le32(v), l = le32(v + 4), algo = le32(v + 112), fl = le32(v + 116);
        if (len != 164) ERR("a key of %u bytes\n", len);
        if (!cur) return -17;
        if (!memcmp(v + 156, "\0\0\0\0\0\0", 6)) {
            if (idx != gtk_id || l != gtk_len || memcmp(v + 8, gtk, l) || fl != 2 || algo != (l == 16 ? 4u : 2u)) ERR("the wrong group key\n");
            sim_keys_group++;
        } else {
            if (memcmp(v + 156, cur->bssid, 6) || idx || l != 16 || algo != 4 || fl || memcmp(v + 8, ptk + 32, 16)) ERR("the wrong pairwise key\n");
            if (tk_have && !memcmp(tk_in, v + 8, 16)) ERR("the same pairwise key put in again (KRACK)\n");
            memcpy(tk_in, v + 8, 16); tk_have = 1;
            sim_keys_pair++;
        }
        if (sim_keys_pair && sim_keys_group) open4data = 1;
        return 0;
    }
    if (!strcmp(n, "clmload")) return len > 12 ? 0 : -2;
    if (!strcmp(n, "mpc") || !strcmp(n, "bcn_timeout") || !strcmp(n, "roam_off") || !strcmp(n, "allmulti") || !strcmp(n, "sup_wpa")) return 0;
    if (!strcmp(n, "mfp") || !strcmp(n, "arpoe") || !strcmp(n, "ndoe")) return -23;
    ERR("unknown variable %s\n", n);
    return -23;
}
static int get_var(const char *n, u8 *out, unsigned room, unsigned *len)
{
    *len = room;
    memset(out, 0, room);
    if (!strcmp(n, "cur_etheraddr")) memcpy(out, mac, 6);
    else if (!strcmp(n, "event_msgs")) memcpy(out, evmask, 18);
    else if (!strcmp(n, "ver")) strcpy((char *)out, "wl0: Dec 24 2026 version 7.35.180.sim (pretend) FWID 01-51ab1e\n");
    else if (!strcmp(n, "assoc_info")) out[0] = (u8)(wpaie_len + 6);
    else if (!strcmp(n, "assoc_req_ies")) { memcpy(out, "\1\4\x82\x84\x8b\x96", 6); memcpy(out + 6, wpaie, wpaie_len); }
    else { *len = 0; return -23; }
    return 0;
}
static int command(u32 cmd, const u8 *in, unsigned inlen, u8 *out, unsigned room, unsigned *len)
{
    u32 v = inlen >= 4 ? le32(in) : 0;
    unsigned k;
    *len = 0;
    switch (cmd) {
    case 1: put_be32(out, 0x02000000); *len = 4; return 0;
    case 2: radio = 1; return 0;
    case 3: radio = 0; cur = 0; scanning = 0; return 0;
    case 20: infra = (int)v; return 0;
    case 52: if (!cur) return -17; { const struct ap *a = cur; cur = 0; hs = 0; open4data = 0; event(16, 0, 1, 0, a->bssid, 0, 0); } return 0;
    case 86: case 185: case 187: case 219: case 258: return radio ? 0 : -4;
    case 127: { s32 r = cur ? cur->rssi : 0; memcpy(out, &r, 4); *len = 12; return 0; }
    case 262: case 263:
        for (k = 0; k < inlen && in[k]; k++) ;
        if (k == inlen) { ERR("a variable without an end\n"); return -2; }
        if (cmd == 263) return set_var((const char *)in, in + k + 1, inlen - k - 1);
        return get_var((const char *)in, out, room, len);
    }
    ERR("unknown command %u\n", cmd);
    return -23;
}

/* ---- the scan's answers ---- */
static void scan_step(void)
{
    static u8 r[12 + 128 + 64];
    const struct ap *a;
    if (*K->ticks - scan_t < 20) return;
    scan_t = *K->ticks;
    if (scan_at == (int)ARRAY_LEN(aps)) { scanning = 0; event(69, 0, 0, 0, 0, 0, 0); return; }
    a = &aps[scan_at++];
    if (scan_ssid[0] && strcmp(a->ssid, scan_ssid) && !a->hidden) return;
    {
        int show = !a->hidden || !strcmp(scan_ssid, a->ssid);
        unsigned l = strlen(a->ssid), ie;
        u8 *p = r + 12;
        memset(r, 0, sizeof r);
        ie = rsn_of(a, p + 128);
        put_be32(p, 0x6D000000);                                /* version 109 */
        *(u32 *)(void *)(p + 4) = 128 + ie;
        memcpy(p + 8, a->bssid, 6);
        p[16] = a->kind ? 0x11 : 0x01;
        if (show) { p[18] = (u8)l; memcpy(p + 19, a->ssid, l); }
        *(u16 *)(void *)(p + 72) = a->ch | 0x1000 | (a->ch > 14 ? 0xC000 : 0);
        *(int16_t *)(void *)(p + 78) = a->rssi;
        p[81] = 1; p[88] = a->ch;
        p[116] = 128; p[120] = (u8)ie;
        *(u32 *)(void *)r = 12 + 128 + ie;
        r[4] = 109; r[8] = 0x34; r[9] = 0x12; r[10] = 1;
        event(69, 8, 0, 0, 0, r, 12 + 128 + ie);
    }
}

static void ctl_message(const u8 *m)
{
    u32 id = le32(m + 4);
    switch (m[0]) {
    case 0xB: case 0xD:
        if (le16(m + 8) < 1024 || !le32(m + 16)) ERR("a control buffer of %u bytes\n", le16(m + 8));
        if (m[0] == 0xD) { if (n_ev < 16) { q_ev[n_ev] = id; q_eva[n_ev++] = le32(m + 16); } }
        else if (n_ioc < 16) { q_ioc[n_ioc] = id; q_ioca[n_ioc++] = le32(m + 16); }
        break;
    case 9: {
        struct { u8 t, ifidx, fl, r; u32 id; u16 st, ring, len, seq; u32 cmd, r2; } a;
        unsigned len = 0;
        if (sim_mute == 2) return;
        if (id != 0xFFFE) ERR("a command's packet ID is %x\n", id);
        if (!n_ioc) { ERR("no buffer for a command's answer\n"); return; }
        memset(&a, 0, sizeof a);
        a.t = 0xC; a.id = q_ioc[0]; a.cmd = le32(m + 8); a.seq = le16(m + 12);
        a.st = (u16)command(a.cmd, (const u8 *)(uintptr_t)le32(m + 24), le16(m + 14), (u8 *)(uintptr_t)q_ioca[0], le16(m + 16), &len);
        a.len = (u16)len;
        n_ioc--;
        memmove(q_ioc, q_ioc + 1, 4 * n_ioc); memmove(q_ioca, q_ioca + 1, 4 * n_ioc);
        d2h(0, &a, sizeof a);
        break; }
    case 3: {
        struct { u8 t, ifidx, fl, r; u32 id; u16 st, ring; u32 r2[3]; } a;
        memset(&a, 0, sizeof a);
        a.t = 4; a.ring = le16(m + 22);
        if (a.ring != 2 || le16(m + 28) != 512 || le16(m + 30) != 48) ERR("a send ring like that: %u, %u of %u\n", a.ring, le16(m + 28), le16(m + 30));
        flowbuf = (u8 *)(uintptr_t)le32(m + 32);
        flow_on = 1; h_r[2] = 0;
        d2h(0, &a, sizeof a);
        break; }
    case 0x23: break;
    default: ERR("control message %x\n", m[0]);
    }
}

static void boot(void)
{
    static const u8 z[0x1000];
    memcpy(ram + SHARED, z, 0x1000);
    wr32(SHARED, sim_proto | (sim_dma_idx ? 0x10000 : 0) | (sim_dma_idx == 2 ? 0x100000 : 0));
    wr32(SHARED + 20, CONS);
    wr16(SHARED + 34, 64);                                      /* receive buffers it wants */
    wr32(SHARED + 40, SHARED + 0x80); wr32(SHARED + 44, SHARED + 0x84);
    wr32(SHARED + 48, RINGINF);
    wr32(RINGINF, RINGMEM);
    for (int i = 0; i < 4; i++) wr32(RINGINF + 4 + 4 * i, IDX + 0x40 * i);
    wr16(RINGINF + 52, sim_proto >= 6 ? NSUB - 2 : NSUB); wr16(RINGINF + 54, NSUB); wr16(RINGINF + 56, 3);
    wr32(CONS + 8, CONBUF); wr32(CONS + 12, 512);
    memset(h_r, 0, sizeof h_r); memset(d_w, 0, sizeof d_w);
    n_ev = n_ioc = n_rx = 0; flow_on = 0; radio = 0; cur = 0; scanning = 0; hs = 0; join = 0; join_t = 0;
    con("RTE (PCIE-MSG_BUF) 7.35.180 (pretend) on BCM4350 r8\n");
    wr32(RAMBASE + RAMSIZE - 4, SHARED);
    running = 1;
}

static void dongle(void)
{
    if (!running) return;
    if (!ringfield(4, 8)) return;                               /* rings not there yet */
    for (u32 w = get_idx(0, 0); h_r[0] != w;) {                 /* commands */
        const u8 *m = (const u8 *)(uintptr_t)ringfield(0, 8) + 40 * h_r[0];
        u8 c[40];
        memcpy(c, m, 40);
        h_r[0] = (h_r[0] + 1) % 64;
        set_idx(1, 0, h_r[0]);
        ctl_message(c);
    }
    for (u32 w = get_idx(0, 1); h_r[1] != w;) {                 /* receive buffers */
        const u8 *m = (const u8 *)(uintptr_t)ringfield(1, 8) + 32 * h_r[1];
        if (m[0] != 0x11 || le16(m + 10) != 2048 || n_rx >= 2048) ERR("receive buffer message %x\n", m[0]);
        else { q_rx[n_rx] = le32(m + 4); q_rxa[n_rx++] = le32(m + 24); }
        h_r[1] = (h_r[1] + 1) % 2048;
        set_idx(1, 1, h_r[1]);
    }
    if (n_rx > 64) ERR("%d receive buffers, not 64\n", n_rx);
    if (flow_on)
        for (u32 w = get_idx(0, 2); h_r[2] != w;) {             /* frames */
            const u8 *m = flowbuf + 48 * h_r[2];
            struct { u8 t, ifidx, fl, r; u32 id; u16 st, ring, ml, ts; } a;
            if (m[0] != 0xF || m[22] != 1 || m[23] != 1 || !le32(m + 4)) ERR("frame message %x flags %x segments %u\n", m[0], m[22], m[23]);
            from_host(m + 8, (const u8 *)(uintptr_t)le32(m + 32), le16(m + 42));
            memset(&a, 0, sizeof a);
            a.t = 0x10; a.id = le32(m + 4); a.ring = 2;
            d2h(1, &a, sizeof a);
            h_r[2] = (h_r[2] + 1) % 512;
            set_idx(1, 2, h_r[2]);
        }
    if (scanning) scan_step();
    if (join_t && !--join_t) {
        if (!join) event(0, 3, 0, 0, 0, 0, 0);
        else {
            cur = join;
            sim_keys_pair = sim_keys_group = open4data = tk_have = 0;
            replay = 0; hs_try = 0;
            if (cur->kind) {                                    /* message 1 right away, before the join is reported */
                wpa_pmk("vmdospass1", cur->ssid, strlen(cur->ssid), pmk);
                rnd_bytes(anonce, 32); rnd_bytes(gtk, 32);
                gtk_len = cur->kind == 2 ? 32 : 16; gtk_id = 1;
                msg1();
            }
            event(16, 0, 0, 1, cur->bssid, 0, 0);
            event(0, 0, 0, 0, cur->bssid, 0, 0);
        }
    }
    if (cur && hs == 1 && *K->ticks - hs_t > 1000) { if (hs_try >= 4) deauth(15); else msg1(); }
    if (cur && sim_rekey && hs == 4) { sim_rekey = 0; memcpy(gtk2, gtk, 32); rnd_bytes(gtk, 32); gtk_id ^= 3; hs = 5; keys_msg(0); }
    if (cur && sim_kick) { sim_kick = 0; deauth(7); }
}

/* time passes while the driver waits */
void sim_step(void)
{
    if (booting && boot_at && !--boot_at) { booting = 0; boot(); }
    dongle();
}
