/* BCM43XX.VMD: scanning, joining and the vmdos card. From Linux brcmfmac
   cfg80211.c, fweh.c and common.c (Copyright (c) 2010, 2012 Broadcom
   Corporation, ISC licence). See bcm.h.

   Joining runs from the tick, a step at a time (time doesn't pass inside a
   DOS call):  J_SCAN  look for the network by name, all channels
               J_ASSOC the firmware associates with the best one found
               J_KEYS  WPA2's handshake
               J_UP    joined
               J_WAIT  it failed: a moment, then again
   The firmware's own roaming is off: a lost network is looked for afresh. */
#include "bcm.h"

/* commands (fwil.h) */
enum { C_GET_VERSION = 1, C_UP = 2, C_DOWN = 3, C_SET_INFRA = 20, C_SET_SSID = 26, C_DISASSOC = 52, C_SET_PM = 86,
       C_GET_RSSI = 127, C_SET_SCAN_CHANNEL_TIME = 185, C_SET_SCAN_UNASSOC_TIME = 187, C_SET_FAKEFRAG = 219,
       C_SET_SCAN_PASSIVE_TIME = 258 };
/* events (fweh.h) */
enum { EV_SET_SSID = 0, EV_AUTH = 3, EV_DEAUTH = 5, EV_DEAUTH_IND = 6, EV_ASSOC = 7, EV_DISASSOC_IND = 12,
       EV_LINK = 16, EV_IF = 54, EV_ESCAN_RESULT = 69 };
enum { ST_SUCCESS = 0, ST_NO_NETWORKS = 3, ST_PARTIAL = 8 };

/* the firmware's structures (fwil_types.h), aligned as C does it on both sides */
struct ssid_le { u32 len; u8 ssid[32]; };
struct scan_le { u32 version; u16 action, sync; struct ssid_le ssid; u8 bssid[6], bss_type, scan_type; u32 nprobes, active, passive, home, channels; };
struct bss_le {
    u32 version, length;
    u8 bssid[6]; u16 beacon, capability; u8 ssid_len, ssid[32];
    struct { u32 count; u8 rates[16]; } rateset;
    u16 chanspec, atim; u8 dtim; u16 rssi; signed char noise; u8 n_cap; u32 nbss_cap; u8 ctl_ch; u32 r32; u8 flags, r8[3], mcs[16];
    u16 ie_offset; u32 ie_length; u16 snr;
};
struct escan_le { u32 buflen, version; u16 sync, count; struct bss_le bss; };
struct join_le {
    struct ssid_le ssid;
    struct { u8 type; u32 nprobes, active, passive, home; } scan;
    struct { u8 bssid[6]; u32 nchan; u16 chan[1]; } assoc;
};
struct setssid_le { struct ssid_le ssid; struct { u8 bssid[6]; u32 nchan; u16 chan[1]; } assoc; };
struct key_le { u32 index, len; u8 data[32]; u32 p1[18], algo, flags, p2[3], iv_set, p3; struct { u32 hi; u16 lo; } iv; u32 p4[2]; u8 ea[6]; };
struct scb_le { u32 val; u8 ea[6]; };
_Static_assert(sizeof(struct scan_le) == 8 + 64, "scan");
_Static_assert(sizeof(struct bss_le) == 128 && offsetof(struct bss_le, ie_offset) == 116 && offsetof(struct bss_le, rssi) == 78, "bss");
_Static_assert(offsetof(struct escan_le, bss) == 12, "escan");
_Static_assert(offsetof(struct join_le, assoc) == 56 && offsetof(struct join_le, assoc.chan) == 68, "join");
_Static_assert(sizeof(struct key_le) == 164, "key");

static const u8 bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
static struct bcm *B;                           /* the card (one) */

static u32 now(void) { return *K->ticks; }
static int cmd_ok(struct bcm *b, const char *what, int e)
{
    if (e == E_FW) LOG("%s: the firmware says %d\n", what, b->fwerr);
    return e;
}

/* ---- the first commands (brcmf_c_preinit_dcmds) ---- */
/* channels and power per country, for firmware that keeps them apart
   (brcmf_c_process_clm_blob) */
static int load_clm(struct bcm *b)
{
    static struct { u16 flag, type; u32 len, crc; u8 data[1400]; } c;
    const char *const *f = bcm_firmware_for(b->chip, b->rev);
    u32 len, at = 0;
    const u8 *p = K->firmware(f[2], &len);
    if (!p) return 0;
    while (at < len) {
        u32 n = len - at < sizeof c.data ? len - at : sizeof c.data;
        c.flag = 0x1000 | (at ? 0 : 2) | (at + n == len ? 4 : 0);
        c.type = 2;
        c.len = n;
        c.crc = 0;
        memcpy(c.data, p + at, n);
        if (cmd_ok(b, "loading the CLM file", bcm_iovar_set(b, "clmload", &c, 12 + n))) return E_FW;
        at += n;
    }
    LOG("%s loaded\n", f[2]);
    return 0;
}

static int preinit(struct bcm *b)
{
    static const u8 bogus[6] = { 0x00, 0x90, 0x4C, 0xC5, 0x12, 0x38 };      /* in many NVRAM files */
    static const u8 evs[] = { EV_SET_SSID, EV_AUTH, EV_DEAUTH, EV_DEAUTH_IND, EV_ASSOC, EV_DISASSOC_IND, EV_LINK, EV_IF, EV_ESCAN_RESULT };
    u8 mac[8], mask[18];
    char *p;
    u32 v;
    int e;

    memset(mac, 0, sizeof mac);
    if ((e = cmd_ok(b, "reading its address", bcm_iovar_get(b, "cur_etheraddr", mac, 6))) != 0) return e;
    if (!memcmp(mac, bogus, 6) || !memcmp(mac, "\0\0\0\0\0\0", 6) || (mac[0] & 1)) {
        rnd_bytes(mac, 6);
        mac[0] = (mac[0] & 0xFC) | 2;
        LOG("the card has no address of its own: a random one\n");
        bcm_iovar_set(b, "cur_etheraddr", mac, 6);
    }
    memcpy(b->c->mac, mac, 6);
    load_clm(b);
    memset(b->fw_ver, 0, sizeof b->fw_ver);
    if (!bcm_iovar_get(b, "ver", b->fw_ver, sizeof b->fw_ver - 1) && (p = strchr(b->fw_ver, '\n'))) *p = 0;
    if (!memcmp(b->fw_ver, "ver", 4)) b->fw_ver[0] = 0;
    LOG("firmware: %s\n", b->fw_ver[0] ? b->fw_ver : "(no version)");
    v = 0;
    b->iotype = bcm_ioctl(b, C_GET_VERSION, &v, 4) ? 2 : (int)v;

    memset(mask, 0, sizeof mask);
    if ((e = cmd_ok(b, "events", bcm_iovar_get(b, "event_msgs", mask, sizeof mask))) != 0) return e;
    memset(mask, 0, sizeof mask);
    for (unsigned i = 0; i < sizeof evs; i++) mask[evs[i] / 8] |= 1 << evs[i] % 8;
    if ((e = cmd_ok(b, "events", bcm_iovar_set(b, "event_msgs", mask, sizeof mask))) != 0) return e;
    bcm_iovar_int(b, "mpc", 0);                 /* (radio not switched off when idle) */
    return 0;
}

/* the radio on (brcmf_config_dongle) */
static int radio_on(struct bcm *b)
{
    if (b->up) return 0;
    if (cmd_ok(b, "radio on", bcm_set_int(b, C_UP, 0))) return E_FW;
    bcm_set_int(b, C_SET_SCAN_CHANNEL_TIME, 40);
    bcm_set_int(b, C_SET_SCAN_UNASSOC_TIME, 40);
    bcm_set_int(b, C_SET_SCAN_PASSIVE_TIME, 120);
    bcm_set_int(b, C_SET_PM, 0);                /* power saving off */
    bcm_iovar_int(b, "bcn_timeout", 4);
    bcm_iovar_int(b, "roam_off", 1);
    if (cmd_ok(b, "station mode", bcm_set_int(b, C_SET_INFRA, 1))) return E_FW;
    bcm_iovar_int(b, "arpoe", 0);               /* DOS answers its own ARPs */
    bcm_iovar_int(b, "ndoe", 0);
    bcm_iovar_int(b, "allmulti", 1);
    bcm_set_int(b, C_SET_FAKEFRAG, 1);          /* frame bursts */
    b->up = 1;
    return b->dead ? E_IO : 0;
}

/* the firmware stopped, or never started: once more from the beginning */
static int revive(struct bcm *b)
{
    int e;
    if (b->alive && !b->dead) return 0;
    LOG("starting the card again\n");
    b->scan = b->scan_want = 0;
    if ((e = bcm_boot(b)) != 0 || (e = preinit(b)) != 0) return e;
    return 0;
}

/* ---- scanning (brcmf_run_escan) ---- */
static int scan_go(struct bcm *b, int kind, const char *ssid)
{
    struct scan_le s;
    memset(&s, 0, sizeof s);
    s.version = 1;
    s.action = 1;                               /* start */
    s.sync = 0x1234;
    if (ssid) { s.ssid.len = strlen(ssid); memcpy(s.ssid.ssid, ssid, s.ssid.len); }
    memcpy(s.bssid, bcast, 6);
    s.bss_type = 2;                             /* any */
    s.nprobes = s.active = s.passive = s.home = 0xFFFFFFFF;     /* as it likes */
    s.channels = 0;                             /* all */
    b->nbss = 0;
    b->scan_done = 0;
    if (cmd_ok(b, "scan", bcm_iovar_set(b, "escan", &s, sizeof s))) return E_FW;
    b->scan = kind;
    b->scan_since = now();
    return 0;
}

/* which security an access point wants, from its beacon's elements */
static void security(struct bss *n, u16 capability, const u8 *ie, unsigned len)
{
    static const u8 rsn_oui[3] = { 0x00, 0x0F, 0xAC };
    int wpa1 = 0;
    n->security = capability & 0x10 ? VMD_WIFI_WEP : VMD_WIFI_OPEN;
    n->joinable = !(capability & 0x10);
    n->rsn[0] = n->rsn[1] = 0;
    for (unsigned i = 0; i + 2 <= len && i + 2 + ie[i + 1] <= len; i += 2 + ie[i + 1]) {
        const u8 *p = ie + i;
        unsigned l = p[1], at, k, ccmp = 0, psk = 0, sae = 0, eap = 0;
        if (p[0] == 0xDD && l >= 4 && !memcmp(p + 2, "\x00\x50\xf2\x01", 4)) wpa1 = 1;
        if (p[0] != 0x30 || l < 2 || n->rsn[1]) continue;
        /* version, group cipher, count + pairwise ciphers, count + key managements */
        n->group_tkip = l >= 6 && !memcmp(p + 4, rsn_oui, 3) && p[7] == 2;
        at = 8;
        if (at + 2 > 2 + l) { ccmp = 1; eap = 1; }                  /* the defaults: CCMP, 802.1X */
        else {
            for (k = le16(p + at), at += 2; k && at + 4 <= 2 + l; k--, at += 4) if (!memcmp(p + at, rsn_oui, 3) && p[at + 3] == 4) ccmp = 1;
            if (at + 2 > 2 + l) eap = 1;
            else for (k = le16(p + at), at += 2; k && at + 4 <= 2 + l; k--, at += 4) {
                if (memcmp(p + at, rsn_oui, 3)) continue;
                if (p[at + 3] == 2) psk = 1;
                else if (p[at + 3] == 8 || p[at + 3] == 24) sae = 1;
                else if (p[at + 3] == 1 || p[at + 3] == 5) eap = 1;
            }
        }
        if (2 + l <= sizeof n->rsn) memcpy(n->rsn, p, 2 + l);
        n->security = psk || sae ? VMD_WIFI_WPA2 : VMD_WIFI_ENTERPRISE;
        n->wpa3 = sae && !psk;
        n->joinable = psk && ccmp && n->rsn[1];
        (void)eap;
    }
    if (n->security == VMD_WIFI_WEP && wpa1) n->security = VMD_WIFI_WPA;
}

static void scan_result(struct bcm *b, const u8 *data, unsigned len)
{
    struct escan_le r;
    struct bss n, *o;
    const u8 *ie;
    int i;
    if (len < sizeof r) return;
    memcpy(&r, data, sizeof r);
    if (r.count != 1 || r.buflen > len || r.bss.length < sizeof r.bss || r.bss.length > r.buflen - 12) return;
    if (r.bss.ie_offset > r.bss.length || r.bss.ie_length > r.bss.length - r.bss.ie_offset) return;
    if (r.bss.capability & 2) return;           /* ad hoc */
    memset(&n, 0, sizeof n);
    n.ssid_len = r.bss.ssid_len > 32 ? 32 : r.bss.ssid_len;
    memcpy(n.ssid, r.bss.ssid, n.ssid_len);
    memcpy(n.bssid, r.bss.bssid, 6);
    n.chanspec = r.bss.chanspec;
    n.channel = r.bss.n_cap && r.bss.ctl_ch ? r.bss.ctl_ch : r.bss.chanspec & 0xFF;
    n.rssi = (signed char)(int16_t)r.bss.rssi;
    ie = data + 12 + r.bss.ie_offset;
    security(&n, r.bss.capability, ie, r.bss.ie_length);
    for (i = 0; i < b->nbss; i++) {
        o = &b->bss[i];
        if (memcmp(o->bssid, n.bssid, 6)) continue;
        if (!n.ssid[0] && o->ssid[0]) return;   /* (a hidden one's beacon after its answer) */
        if (o->rssi > n.rssi && o->ssid[0]) n.rssi = o->rssi;
        *o = n;
        return;
    }
    if (b->nbss < MAXBSS) { b->bss[b->nbss++] = n; return; }
    for (o = b->bss, i = 1; i < MAXBSS; i++) if (b->bss[i].rssi < o->rssi) o = &b->bss[i];      /* full: the weakest goes */
    if (o->rssi < n.rssi) *o = n;
}

/* for VMWIFI: one line per name, the strongest access point's */
static void scan_publish(struct bcm *b)
{
    b->nnets = 0;
    for (int i = 0; i < b->nbss; i++) {
        struct bss *n = &b->bss[i];
        struct vmd_wifi_net *o = 0;
        for (int j = 0; j < b->nnets && n->ssid[0]; j++) if (!strcmp(b->nets[j].ssid, n->ssid)) o = &b->nets[j];
        if (o && o->signal >= n->rssi) continue;
        if (!o) o = &b->nets[b->nnets++];
        memset(o, 0, sizeof *o);
        strncpy(o->ssid, n->ssid, 32);
        memcpy(o->bssid, n->bssid, 6);
        o->channel = n->channel;
        o->signal = n->rssi;
        o->sigtype = VMD_WIFI_SIG_DBM;
        o->security = n->security;
    }
    LOG("scan: %d access points, %d networks\n", b->nbss, b->nnets);
}

/* ---- joining (brcmf_cfg80211_connect) ---- */
static void fail(struct bcm *b, int code, const char *why)
{
    if (!b->fail[0] || strcmp(b->fail, why)) LOG("\"%s\": %s\n", b->ssid, why);
    strncpy(b->fail, why, sizeof b->fail - 1);
    b->fail_code = code;
    b->js = J_WAIT;
    b->js_since = now();
}

static void leave(struct bcm *b, unsigned reason)
{
    struct scb_le s;
    memset(&s, 0, sizeof s);
    s.val = reason;
    memcpy(s.ea, b->ap.bssid, 6);
    bcm_ioctl(b, C_DISASSOC, &s, sizeof s);     /* (says no when there's nothing to leave) */
    b->assoc_ok = 0;
}

static int associate(struct bcm *b)
{
    struct bss *a = &b->ap;
    struct join_le j;
    struct setssid_le s;
    int wpa = a->security == VMD_WIFI_WPA2, e;
    u32 size = offsetof(struct join_le, assoc.chan);
    u8 *r = b->wpa.rsn;

    if (wpa) {                                  /* what we ask for: their group cipher, CCMP, PSK */
        static const u8 ie[22] = { 0x30, 20, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 2, 0, 0 };
        memcpy(r, ie, 22);
        if (a->group_tkip) r[7] = 2;
        memcpy(b->wpa.ap_rsn, a->rsn, sizeof a->rsn);
        memcpy(b->wpa.aa, a->bssid, 6);
        memcpy(b->wpa.spa, b->c->mac, 6);
        wpa_begin(&b->wpa);
    }
    if (cmd_ok(b, "wpaie", bcm_iovar_set(b, "wpaie", r, wpa ? 22 : 0)) && wpa) return E_FW;
    if (cmd_ok(b, "auth", bcm_iovar_int(b, "auth", 0))) return E_FW;
    if (cmd_ok(b, "wsec", bcm_iovar_int(b, "wsec", !wpa ? 0 : a->group_tkip ? 6 : 4))) return E_FW;     /* AES 4, TKIP 2 */
    bcm_iovar_int(b, "sup_wpa", 0);             /* the handshake is ours, not the firmware's */
    bcm_iovar_int(b, "mfp", 0);
    if (cmd_ok(b, "wpa_auth", bcm_iovar_int(b, "wpa_auth", wpa ? 0x80 : 0))) return E_FW;               /* WPA2-PSK */

    b->assoc_ok = b->ev_down = b->ev_fail = b->auth_failed = 0;
    b->eapol_len = 0;
    memset(&j, 0, sizeof j);
    j.ssid.len = strlen(b->ssid);
    memcpy(j.ssid.ssid, b->ssid, j.ssid.len);
    j.scan.type = 0xFF;
    j.scan.home = 0xFFFFFFFF;
    j.scan.active = 320; j.scan.passive = 400; j.scan.nprobes = 320 / 20;
    memcpy(j.assoc.bssid, a->bssid, 6);
    if (b->iotype == 2) {                       /* the main 20 MHz channel, 802.11ac's way of writing it */
        j.assoc.nchan = 1;
        j.assoc.chan[0] = a->channel | 0x1000 | (a->channel > 14 ? 0xC000 : 0);
        size += 2;
    } else j.scan.active = j.scan.passive = j.scan.nprobes = 0xFFFFFFFF;
    e = bcm_iovar_set(b, "join", &j, size);
    if (e == E_FW) {                            /* an older way */
        memset(&s, 0, sizeof s);
        s.ssid = j.ssid;
        memcpy(s.assoc.bssid, a->bssid, 6);
        s.assoc.nchan = j.assoc.nchan;
        s.assoc.chan[0] = j.assoc.chan[0];
        e = cmd_ok(b, "joining", bcm_ioctl(b, C_SET_SSID, &s, j.assoc.nchan ? sizeof s : sizeof s.ssid));
    }
    return e;
}

/* the RSN element as the firmware really sent it: message 2 must repeat it */
static void sent_rsn(struct bcm *b)
{
    static u8 ies[512];
    struct { u32 req, resp; } n = { 0, 0 };
    unsigned len;
    if (bcm_iovar_get(b, "assoc_info", &n, sizeof n) || !n.req || n.req > sizeof ies) return;
    memset(ies, 0, sizeof ies);
    if (bcm_iovar_get(b, "assoc_req_ies", ies, sizeof ies)) return;
    len = n.req;
    for (unsigned i = 0; i + 2 <= len && i + 2 + ies[i + 1] <= len; i += 2 + ies[i + 1])
        if (ies[i] == 0x30 && ies[i + 1] >= 18 && ies[i + 1] + 2u <= sizeof b->wpa.rsn) {
            if (memcmp(b->wpa.rsn, ies + i, ies[i + 1] + 2)) LOG("the firmware sent its own RSN element (%u bytes)\n", ies[i + 1]);
            memcpy(b->wpa.rsn, ies + i, ies[i + 1] + 2);
            return;
        }
}

/* a key into the firmware (brcmf_cfg80211_add_key) */
static int put_key(struct bcm *b, int pair)
{
    struct key_le k;
    struct wpa *w = &b->wpa;
    int e;
    memset(&k, 0, sizeof k);
    if (pair) {
        k.len = 16;
        memcpy(k.data, w->ptk + 32, 16);
        k.algo = 4;                             /* AES-CCM */
        memcpy(k.ea, w->aa, 6);
    } else {
        k.index = w->gtk_idx;
        k.len = w->gtk_len;
        memcpy(k.data, w->gtk, w->gtk_len);
        k.algo = w->gtk_len == 16 ? 4 : 2;      /* TKIP: with its MIC keys, in the access point's order */
        k.flags = 2;                            /* primary */
        k.iv.hi = le32(w->rsc + 2);
        k.iv.lo = le16(w->rsc);
        k.iv_set = 1;
    }
    e = cmd_ok(b, pair ? "pairwise key" : "group key", bcm_iovar_set(b, "wsec_key", &k, sizeof k));
    memset(&k, 0, sizeof k);
    return e;
}

/* a handshake frame from the access point; the keys go in from the tick,
   once our answer is out (it must go unencrypted) */
static void eapol(struct bcm *b, const u8 *f, unsigned len)
{
    static u8 out[14 + 512];
    unsigned n, was = b->wpa.want_ptk | b->wpa.want_gtk;
    if (memcmp(f + 6, b->ap.bssid, 6)) return;
    n = wpa_rx(&b->wpa, f + 14, len - 14, out + 14);
    if (!was && (b->wpa.want_ptk | b->wpa.want_gtk)) b->wpa.want_since = now();
    if (!n) return;
    memcpy(out, b->ap.bssid, 6);
    memcpy(out + 6, b->c->mac, 6);
    put_be16(out + 12, 0x888E);
    if (!bcm_tx(b, out, 14 + n, 1)) LOG("no room to answer the handshake\n");
}

/* ---- from the rings: frames and events ---- */
void bcm_rx_eth(struct bcm *b, const u8 *f, unsigned len)
{
    if (be16(f + 12) == 0x888E) {
        rnd_stir(f, len < 128 ? len : 128);
        if (b->ap.security != VMD_WIFI_WPA2) return;
        if (b->js == J_KEYS || b->js == J_UP) eapol(b, f, len);
        else if (b->js == J_ASSOC && len <= sizeof b->eapol) { memcpy(b->eapol, f, len); b->eapol_len = len; }
        return;
    }
    if (b->js != J_UP) return;
    b->rx_frames++;
    if (b->mode == 1) return;
    if (!K->rx_room(b->c)) { b->rx_full++; return; }
    K->rx(b->c, f, len > 1514 ? 1514 : len);
}

/* brcmf_fweh_process_skb: an Ethernet header, Broadcom's, the event (big-endian) */
void bcm_event(struct bcm *b, const u8 *f, unsigned len)
{
    u32 type, status, reason, dlen;
    unsigned flags;
    if (len < 72 || be16(f + 12) != 0x886C || memcmp(f + 19, "\x00\x10\x18", 3) || be16(f + 22) != 1) return;
    flags = be16(f + 26);
    type = be32(f + 28);
    status = be32(f + 32);
    reason = be32(f + 36);
    dlen = be32(f + 44);
    if (dlen > len - 72) return;
    rnd_stir(f + 24, 24);
    switch (type) {
    case EV_ESCAN_RESULT:
        if (!b->scan) break;
        if (status == ST_PARTIAL) scan_result(b, f + 72, dlen);
        else { b->scan_done = 1; b->scan_ok = status == ST_SUCCESS; }
        break;
    case EV_SET_SSID:
        if (b->js != J_ASSOC) break;
        if (status == ST_SUCCESS) b->assoc_ok = 1; else { b->ev_fail = 1; b->ev_status = status; }
        break;
    case EV_AUTH: case EV_ASSOC:
        if (status != ST_SUCCESS && b->js == J_ASSOC) {
            b->auth_failed = type == EV_AUTH ? 1 : 2;
            LOG("%s refused: status %u, reason %u\n", type == EV_AUTH ? "authentication" : "association", status, reason);
        }
        break;
    case EV_LINK:
        if (flags & 1) break;
        if (status == ST_NO_NETWORKS && b->js == J_ASSOC) { b->ev_fail = 1; b->ev_status = status; break; }
        /* fall through */
    case EV_DEAUTH: case EV_DEAUTH_IND: case EV_DISASSOC_IND:
        /* (leaving a network before joining another also says so) */
        if (b->js == J_KEYS || b->js == J_UP || (b->js == J_ASSOC && b->assoc_ok)) {
            if (!b->ev_down || type != EV_LINK) b->ev_reason = reason;
            b->ev_down = 1;
        }
        break;
    }
}

/* ---- the steps ---- */
static struct bss *best(struct bcm *b, struct bss **any)
{
    struct bss *r = 0;
    *any = 0;
    for (int i = 0; i < b->nbss; i++) {
        struct bss *n = &b->bss[i];
        if (strcmp(n->ssid, b->ssid)) continue;
        if (!*any || n->rssi > (*any)->rssi) *any = n;
        if (n->joinable && (n->security == VMD_WIFI_WPA2) == (b->key[0] != 0) && (!r || n->rssi > r->rssi)) r = n;
    }
    return r;
}

static void joined(struct bcm *b)
{
    b->js = J_UP;
    b->js_since = now();
    b->fail[0] = 0;
    b->joins++;
    b->rssi = b->ap.rssi;
    b->rssi_valid = 0;
    LOG("joined \"%s\" (%02x:%02x:%02x:%02x:%02x:%02x, channel %u, %d dBm)\n", b->ssid, b->ap.bssid[0], b->ap.bssid[1],
        b->ap.bssid[2], b->ap.bssid[3], b->ap.bssid[4], b->ap.bssid[5], b->ap.channel, b->ap.rssi);
}

static void step(struct bcm *b)
{
    u32 t = now() - b->js_since;
    struct bss *a, *any;
    struct wpa *w = &b->wpa;

    /* scans */
    if (b->scan && !b->scan_done && now() - b->scan_since > 15000) {
        LOG("the scan never ended\n");
        b->scan_done = 1;
        b->scan_ok = 0;
    }
    if (b->scan && b->scan_done) {
        int kind = b->scan;
        b->scan = 0;
        if (kind == 1) scan_publish(b);
        else if (b->js == J_SCAN) {
            a = best(b, &any);
            if (a) {
                b->ap = *a;
                LOG("\"%s\": trying %02x:%02x:%02x:%02x:%02x:%02x, channel %u, %d dBm\n", b->ssid, a->bssid[0], a->bssid[1], a->bssid[2],
                    a->bssid[3], a->bssid[4], a->bssid[5], a->channel, a->rssi);
                b->js = J_ASSOC;
                b->js_since = now();
                if (associate(b)) fail(b, b->fwerr, "the card's firmware refused to join");
            } else if (!any) fail(b, ST_NO_NETWORKS, "network not found");
            else if (any->wpa3) fail(b, 0, "WPA3 only: this driver does WPA2");
            else if (any->security == VMD_WIFI_ENTERPRISE) fail(b, 0, "an enterprise (802.1X) network");
            else if (any->security == VMD_WIFI_WEP || any->security == VMD_WIFI_WPA) fail(b, 0, "WEP and WPA1 aren't supported, only WPA2");
            else if (any->security == VMD_WIFI_WPA2) fail(b, 0, b->key[0] ? "its encryption isn't supported (not AES)" : "the network needs a passphrase");
            else fail(b, 0, "an open network: join it without a passphrase");
        }
        return;
    }
    if (!b->scan && b->scan_want) {
        b->scan_want = 0;
        if (b->js != J_ASSOC && b->js != J_KEYS) { if (scan_go(b, 1, 0)) b->nnets = 0; return; }
        b->scan_want = 1;                       /* after the join */
    }

    /* keys the handshake made: when our answer is out (or a second has passed: Linux waits as long) */
    if ((w->want_ptk || w->want_gtk) && (b->js == J_KEYS || b->js == J_UP) && !b->ev_down &&
        (b->eapol_out <= 0 || now() - w->want_since > 950)) {
        int p = w->want_ptk, g = w->want_gtk;
        w->want_ptk = w->want_gtk = 0;
        if ((p && put_key(b, 1)) || (g && put_key(b, 0))) { leave(b, 1); fail(b, b->fwerr, "the card refused the network's keys"); return; }
        if (b->js == J_KEYS) joined(b);
        return;
    }

    switch (b->js) {
    case J_SCAN:
        if (!b->scan && scan_go(b, 2, b->ssid)) fail(b, b->fwerr, "the card's firmware refused to scan");
        break;
    case J_ASSOC:
        if (b->assoc_ok && !b->ev_down) {
            b->js_since = now();
            if (b->ap.security == VMD_WIFI_WPA2) {
                sent_rsn(b);
                b->js = J_KEYS;
                if (b->eapol_len) { unsigned n = b->eapol_len; b->eapol_len = 0; eapol(b, b->eapol, n); }
            } else joined(b);
        } else if (b->ev_fail || b->ev_down)
            fail(b, (int)b->ev_status, b->auth_failed == 1 ? "the access point refused authentication" :
                 b->auth_failed == 2 || b->ev_status != ST_NO_NETWORKS ? "the access point refused to associate" : "network not found");
        else if (t > 10000) { leave(b, 3); fail(b, E_TIMEOUT, "the access point didn't answer"); }
        break;
    case J_KEYS:
        if (b->ev_down || t > 10000) {
            if (!b->ev_down) leave(b, 15);
            LOG("handshake: message 1 %u times, message 3 %u, bad MIC %u, ignored %u, reason %u\n", w->msg1, w->msg3, w->bad_mic, w->ignored,
                b->ev_down ? b->ev_reason : 0);
            fail(b, b->ev_down ? (int)b->ev_reason : E_TIMEOUT, w->why ? w->why : !w->msg1 ? "the access point never began the handshake" :
                 "security handshake failed: wrong passphrase?");
        }
        break;
    case J_UP:
        if (b->ev_down) {
            LOG("the connection dropped (reason %u)\n", b->ev_reason);
            b->drops++;
            fail(b, (int)b->ev_reason, "the connection dropped: joining again");
            b->js_since = now() - 4000;         /* soon */
        }
        break;
    case J_WAIT:
        if (t > 5000 && !b->scan) { b->js = J_SCAN; b->js_since = now(); }
        break;
    case J_OFF:
        break;
    }
}

static void run(struct bcm *b, int steps)
{
    if (b->busy || !b->alive || b->dead) return;
    b->busy = 1;
    if (!bcm_poll(b) && !b->dead && steps) step(b);
    b->busy = 0;
}

/* ---- the vmdos card ---- */
#ifdef BCM_SIM
static int n_match(uint32_t id, uint32_t sub) { (void)sub; return id == 0x20001022; }       /* QEMU's pcnet */
#else
static int n_match(uint32_t id, uint32_t sub) { (void)sub; return (id & 0xFFFF) == 0x14E4 && bcm_is_fullmac(id >> 16); }
#endif

static struct bcm the_bcm;
static char start_why[96];                      /* why the card isn't usable, for VMMOD */

static int n_start(struct vmd_card *c)
{
    struct bcm *b = &the_bcm;
    int e;
    if (B) { LOG("one card at a time\n"); return 0; }
    memset(b, 0, sizeof *b);
    b->c = c;
    b->pci = c->pci;
    b->nnets = -1;
    b->busy = 1;
    if ((e = bcm_probe(b)) != 0) { snprintf(start_why, sizeof start_why, "The chip didn't come up (DMESG says more)."); return 0; }
    snprintf(c->name, sizeof c->name, "WiFi %s", b->chipname);
    if ((e = bcm_boot(b)) != 0 || (e = preinit(b)) != 0) {
        if (e == E_NOFW) snprintf(start_why, sizeof start_why, "%s: it needs its firmware in C:\\LIB\\FIRMWARE\\BRCM:\r\n  %s", b->chipname, bcm_firmware_for(b->chip, b->rev)[0] + 5);
        else snprintf(start_why, sizeof start_why, "%s: its firmware didn't start (DMESG says more).", b->chipname);
        cfg32w(b, 4, (cfg32(b, 4) & 0xFFFF) & ~4u);     /* no bus mastering for a card left alone */
        return 0;
    }
    B = b;
    c->priv = b;
    b->busy = 0;
    LOG("ready: VMWIFI joins a network\n");
    return 1;
}
static int n_link(struct vmd_card *c) { struct bcm *b = c->priv; return b && b->js == J_UP && !b->dead; }
static void n_mode(struct vmd_card *c, int m) { struct bcm *b = c->priv; if (b) b->mode = m; }
static void n_poll(struct vmd_card *c) { if (c->priv) run(c->priv, 0); }
static void n_tick(struct vmd_card *c) { if (c->priv) run(c->priv, 1); }
static int n_send(struct vmd_card *c, const uint8_t *f, unsigned len)
{
    static u8 t[1514];
    struct bcm *b = c->priv;
    int ok;
    if (!b || b->js != J_UP || b->busy || len < 14 || len > sizeof t) return 0;
    b->busy = 1;
    memcpy(t, f, len);
    memcpy(t + 6, c->mac, 6);                   /* the source is always ours */
    ok = bcm_tx(b, t, len, 0);
    b->busy = 0;
    return ok;
}

/* leave (if joined) and start looking for b->ssid */
static void rejoin(struct bcm *b)
{
    if (b->js == J_ASSOC || b->js == J_KEYS || b->js == J_UP) leave(b, 3);
    b->fail[0] = 0;
    b->fail_code = 0;
    b->js = J_SCAN;
    b->js_since = now();
}

/* DOS already uses another card's address (VMNIC switched): this one takes it */
static void n_mac(struct vmd_card *c, const uint8_t *a)
{
    struct bcm *b = c->priv;
    int e;
    if (!b || b->busy || !memcmp(c->mac, a, 6)) return;
    memcpy(c->mac, a, 6);
    if (!b->alive || b->dead) return;
    b->busy = 1;
    LOG("taking DOS's address\n");
    if (b->js == J_ASSOC || b->js == J_KEYS || b->js == J_UP) leave(b, 3);
    e = bcm_iovar_set(b, "cur_etheraddr", a, 6);
    if (e == E_FW && b->up) {                   /* only with the radio off, then */
        bcm_set_int(b, C_DOWN, 0);
        b->up = 0;
        e = bcm_iovar_set(b, "cur_etheraddr", a, 6);
        radio_on(b);
    }
    cmd_ok(b, "its new address", e);
    if (b->js != J_OFF) { b->js = J_SCAN; b->js_since = now(); }
    b->busy = 0;
}

/* ---- VMWIFI ---- */
static int ready(struct bcm *b) { return !revive(b) && !radio_on(b); }

static int w_scan_start(struct vmd_card *c)
{
    struct bcm *b = c->priv;
    int e = 2;
    if (!b || b->busy) return 2;
    b->busy = 1;
    if (ready(b)) { b->nnets = -1; b->scan_want = 1; e = 0; }
    b->busy = 0;
    return e;
}
static int w_scan_results(struct vmd_card *c, struct vmd_wifi_net *n, int max)
{
    struct bcm *b = c->priv;
    if (!b) return 0;
    if ((b->scan_want || b->scan == 1) && !b->dead) return -VMD_CTL_PENDING;
    if (b->nnets < 0) return 0;
    if (max > b->nnets) max = b->nnets;
    memcpy(n, b->nets, max * sizeof *n);
    return max;
}
static int w_connect(struct vmd_card *c, const char *ssid, const char *key)
{
    struct bcm *b = c->priv;
    unsigned l = strlen(key);
    int e = 2;
    if (!b || !ssid[0] || (l && (l < 8 || l > 63))) return 3;
    if (b->busy) return 2;
    b->busy = 1;
    memset(b->ssid, 0, sizeof b->ssid);
    memset(b->key, 0, sizeof b->key);
    strncpy(b->ssid, ssid, sizeof b->ssid - 1);
    strncpy(b->key, key, sizeof b->key - 1);
    LOG("joining \"%s\"%s\n", b->ssid, l ? " (passphrase set)" : "");
    if (l) wpa_pmk(b->key, b->ssid, strlen(b->ssid), b->wpa.pmk);
    if (ready(b)) { rejoin(b); e = 0; }
    else { b->js = J_OFF; strncpy(b->fail, "the card's firmware doesn't start", sizeof b->fail - 1); }
    b->busy = 0;
    return e;
}
static int w_disconnect(struct vmd_card *c)
{
    struct bcm *b = c->priv;
    if (!b) return 2;
    b->busy = 1;
    if (b->js == J_ASSOC || b->js == J_KEYS || b->js == J_UP) leave(b, 3);
    b->js = J_OFF;
    b->fail[0] = 0;
    b->scan = b->scan_want = 0;
    memset(b->ssid, 0, sizeof b->ssid);
    memset(b->key, 0, sizeof b->key);
    memset(&b->wpa, 0, sizeof b->wpa);
    if (b->up && !b->dead) { bcm_set_int(b, C_DOWN, 0); b->up = 0; }
    b->busy = 0;
    LOG("disconnected\n");
    return 0;
}
static int w_status(struct vmd_card *c, struct vmd_wifi_status *s)
{
    struct bcm *b = c->priv;
    if (!b) return 2;
    strncpy(s->ssid, b->ssid, sizeof s->ssid - 1);
    s->sigtype = VMD_WIFI_SIG_DBM;
    if (b->js == J_UP && !b->dead) {
        if (!b->busy && (!b->rssi_valid || now() - b->rssi_time > 1000)) {
            struct scb_le r;
            memset(&r, 0, sizeof r);
            b->busy = 1;
            if (!bcm_ioctl(b, C_GET_RSSI, &r, sizeof r) && (s32)r.val < 0 && (s32)r.val > -120) b->rssi = (signed char)r.val;
            b->busy = 0;
            b->rssi_time = now();
            b->rssi_valid = 1;
        }
        s->state = VMD_WIFI_JOINED;
        s->signal = b->rssi;
        s->channel = b->ap.channel;
        s->security = b->ap.security;
        memcpy(s->bssid, b->ap.bssid, 6);
    } else if (b->dead && b->js != J_OFF) {
        s->state = VMD_WIFI_FAILED;
        s->error = E_IO;
        strncpy(s->error_text, "the card's firmware stopped: join again", sizeof s->error_text - 1);
    } else if (b->fail[0]) {
        s->state = VMD_WIFI_FAILED;
        s->error = (int16_t)b->fail_code;
        strncpy(s->error_text, b->fail, sizeof s->error_text - 1);
    } else s->state = b->js == J_OFF ? VMD_WIFI_OFF : b->js == J_SCAN ? VMD_WIFI_SEARCHING : VMD_WIFI_JOINING;
    return 0;
}
static const struct vmd_wifi_ops wifi_ops = {
    .scan_start = w_scan_start, .scan_results = w_scan_results, .connect = w_connect, .status = w_status, .disconnect = w_disconnect,
};

/* ---- VMMOD bcm43xx: the driver's own diagnostics ---- */
static int id_control(int op, void *buf, unsigned len);
static int n_control(struct vmd_card *c, int op, void *vbuf, unsigned len)
{
    static const char *const js[] = { "off", "searching", "associating", "handshake", "joined", "waiting to try again" };
    struct bcm *b = c->priv;
    char *buf = vbuf;
    int n;
    if (!b) return id_control(op, vbuf, len);
    if (op == VMD_CTL_SET && !strncmp(buf, "console", 7)) {
        if (!bcm_console_text(b, buf, len < 1600 ? len : 1600)) snprintf(buf, len, "The firmware has written nothing.");
        return 0;
    }
    if (op != VMD_CTL_STATUS) return snprintf(buf, len, "bcm43xx: console (the firmware's own log). VMWIFI joins networks."), 1;
    n = snprintf(buf, len,
        "bcm43xx: %s rev %u (%04x:%04x, board %04x:%04x), RAM %u KB\r\n"
        "  cores:", b->chipname, b->rev, c->vendor, c->device, c->sub_vendor, c->sub_device, b->ramsize >> 10);
    for (int i = 0; i < b->ncores && n < (int)len - 40; i++) n += snprintf(buf + n, len - n, " %03x/%u", b->cores[i].id, b->cores[i].rev);
    if (n > (int)len - 900) return 0;
    n += snprintf(buf + n, len - n,
        "\r\n  firmware: %s (%u bytes%s%s), %s, protocol %u\r\n  %s\r\n"
        "  %s%s%s, radio %s\r\n",
        b->fw_name, b->fw_len, b->have_nvram ? ", NVRAM file" : "", b->have_clm ? ", CLM file" : "", b->dead ? "STOPPED" : "running", b->shver,
        b->fw_ver, js[b->js], b->fail[0] ? ": " : "", b->fail, b->up ? "on" : "off");
    n += snprintf(buf + n, len - n,
        "  received %lu (DOS's queue full %lu, bad %lu), sent %lu (refused %lu), events %lu\r\n"
        "  buffers with the chip: %u receive, %u to send; send ring %s\r\n"
        "  joined %lu times, dropped %lu; handshake: message 1 %u, 3 %u, group %u, bad MIC %u, ignored %u",
        b->rx_frames, b->rx_full, b->rx_bad, b->tx_frames, b->tx_refused, b->events, b->nrx,
        ({ unsigned k = 0; for (int i = 0; i < NTXBUF; i++) k += b->tx_used[i] != 0; k; }),
        b->flow_state == FLOW_OPEN ? "open" : b->flow_state == FLOW_ASKED ? "asked for" : "none",
        b->joins, b->drops, b->wpa.msg1, b->wpa.msg3, b->wpa.group, b->wpa.bad_mic, b->wpa.ignored);
    return 0;
}

static const struct vmd_netdev_ops ops = {
    .match = n_match, .start = n_start, .link = n_link, .set_mode = n_mode, .set_mac = n_mac, .poll = n_poll,
    .send = n_send, .tick = n_tick, .control = n_control, .wifi = &wifi_ops,
};

/* no card for this driver: VMMOD bcm43xx (and loading it) tells which
   Broadcom wireless cards there are and what they need */
static int id_control(int op, void *buf, unsigned len)
{
    char *p = buf;
    int n = 0;
    (void)op;
    if (start_why[0]) n = snprintf(p, len, "BCM43XX: %s\r\n", start_why);
    if (n < (int)len) bcm_identify(p + n, len - n);
    return 0;
}

static int m_init(const struct vmd_kapi *k)
{
    static char text[1024];
    if (vmdlib_init(k, 256u << 10)) return 10;
    rnd_stir(0, 0);
    if (k->register_netdev(&ops)) return 0;
    if (!bcm_identify(text, sizeof text) && !start_why[0]) { vmdlib_exit(); return VMD_ERR_NODEV; }
    LOG("%s%s\n", start_why, text);
    if (k->size <= offsetof(struct vmd_kapi, set_control)) return VMD_ERR_NODEV;
    return k->set_control(id_control);
}

/* what VMMOD should bring from C:\LIB\FIRMWARE: only the files for the chip
   that is here (the kernel calls this before init; an older kernel uses the
   list below) */
const char *const *vmd_firmware(const struct vmd_kapi *k)
{
#ifndef BCM_SIM
    static const char *const none[] = { 0 };
    static struct bcm t;
    K = k;
    for (int bus = 0; bus < 256; bus++)
        for (int dev = 0; dev < 32; dev++)
            for (int fn = 0; fn < 8; fn++) {
                struct vmd_pci p = { (u8)bus, (u8)dev, (u8)fn };
                u32 id = k->pci_read(&p, 0), chip;
                const char *const *f;
                if ((id & 0xFFFF) == 0xFFFF) { if (!fn) break; continue; }
                if ((id & 0xFFFF) != 0x14E4 || !bcm_is_fullmac(id >> 16)) {
                    if (!fn && !(k->pci_read(&p, 0x0C) & 0x800000)) break;
                    continue;
                }
                memset(&t, 0, sizeof t);
                t.pci = p;
                if (bcm_map(&t)) continue;
                chip = bcm_bp_read(&t, 0x18000000);
                f = bcm_firmware_for(chip & 0xFFFF, chip >> 16 & 0xF);
                if (f) return f;
            }
    return none;
#else
    (void)k;
    return bcm_firmware_for(0x4350, 8);
#endif
}

static const char *const fw_list[] = {
    "brcm/brcmfmac43602-pcie.bin", "brcm/brcmfmac43602-pcie.txt", "brcm/brcmfmac4350-pcie.bin", "brcm/brcmfmac4350c2-pcie.bin",
    "brcm/brcmfmac4356-pcie.bin", "brcm/brcmfmac4356-pcie.txt", "brcm/brcmfmac4371-pcie.bin", 0
};

const struct vmd_module vmd_module = {
    VMD_MAGIC, VMD_ABI, "bcm43xx", "Broadcom WiFi (brcmfmac), built " __DATE__ " " __TIME__ ", gcc " __VERSION__, fw_list, m_init,
};
