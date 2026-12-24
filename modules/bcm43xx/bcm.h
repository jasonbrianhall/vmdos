/* BCM43XX.VMD: Broadcom wireless cards.

   "bcm43xx" is three unrelated kinds of card, with a Linux driver each:

     brcmfmac  FullMAC: the card's own processor runs firmware that does the
               802.11 side; the host sends it commands and Ethernet frames
               over message rings (BCM4350, 4356, 4358, 43570, 43602, 4366,
               4371, ... on PCIe). This module drives these.
     b43       SoftMAC: the host does everything (BCM4306 .. 4331).
     brcmsmac  SoftMAC (BCM4313, 43224, 43225).

   For the last two, and the ones no open driver works with, the module only
   says which card it is and what it needs (bcm_ident.c).

   Ported from Linux's brcmfmac (ISC licence; the commit is in UPSTREAM):
     bcm_chip.c    chip.c, pcie.c, firmware.c: cores, reset, firmware
     bcm_msgbuf.c  msgbuf.c, commonring.c, fwil.c: the rings and commands
     bcm_wifi.c    cfg80211.c, fweh.c, common.c: scan, join, events, and the
                   vmdos card (struct vmd_netdev_ops, vmd_wifi_ops)
     bcm_wpa.c     the WPA2-PSK handshake (vmdos's own: Linux leaves it to
                   wpa_supplicant)
   Functions name the Linux one they come from.

   Built with BCM_SIM the hardware is modules/bcm43sim's pretend chip: every
   access to it goes through the few functions at the end of this file. */
#ifndef BCM_H
#define BCM_H

#include "../vmdlib.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t s32;

#define LOG(...) K->log("bcm43xx: " __VA_ARGS__)
#define barrier() __asm__ __volatile__("" : : : "memory")
#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

/* ---- errors (negative) ---- */
enum {
    E_IO = -1, E_NOMEM = -2, E_TIMEOUT = -3, E_NOFW = -4, E_BAD = -5,
    E_FW = -6,                      /* the firmware refused a command (b->fwerr) */
    E_UNSUP = -7,
};

/* ---- cores (include/linux/bcma/bcma.h) ---- */
enum {
    CORE_CHIPCOMMON = 0x800, CORE_INTERNAL_MEM = 0x80E, CORE_80211 = 0x812, CORE_PMU = 0x827,
    CORE_ARM_CM3 = 0x82A, CORE_PCIE2 = 0x83C, CORE_ARM_CR4 = 0x83E, CORE_GCI = 0x840,
    CORE_ARM_CA7 = 0x847, CORE_SYS_MEM = 0x849,
};
struct core { u16 id; u8 rev; u32 base, wrap; };
#define MAXCORES 32

/* ---- a message ring ---- */
struct ring {
    u8 *buf;
    u16 depth, item;
    u16 r, w;                       /* our copies of the indices */
    u32 w_idx, r_idx;               /* where the shared ones are (TCM, or an offset in idxbuf) */
};
enum { R_H2D_CTL = 0, R_H2D_RXPOST = 1, R_D2H_CTL = 2, R_D2H_TX = 3, R_D2H_RX = 4, NCOMMON = 5 };

#define NRXBUF      255             /* at most (the firmware may want fewer) */
#define RXBUF_SIZE  2048
#define NEVBUF      8
#define NIOCBUF     8
#define CTLBUF_SIZE 8192
#define NTXBUF      64
#define TXBUF_SIZE  2048
#define FLOW_ITEMS  512
#define FLOW_ITEM   48
/* packet IDs: 0 isn't used (as in Linux) */
#define ID_RX       1
#define ID_EV       (ID_RX + NRXBUF)
#define ID_IOC      (ID_EV + NEVBUF)
#define ID_END      (ID_IOC + NIOCBUF)

enum flow_state { FLOW_NONE = 0, FLOW_ASKED, FLOW_OPEN };

#define MAXBSS 48
struct bss {                        /* a network a scan saw */
    char ssid[33];
    u8 ssid_len;
    u8 bssid[6];
    u8 channel;
    signed char rssi;
    u16 chanspec;
    u8 security;                    /* VMD_WIFI_* */
    u8 joinable;                    /* open, or WPA2-PSK with CCMP */
    u8 wpa3;                        /* WPA3 only */
    u8 group_tkip;
    u8 rsn[64];                     /* its RSN element, as it sent it (rsn[1] + 2 bytes; 0: none) */
};

enum join_state { J_OFF = 0, J_SCAN, J_ASSOC, J_KEYS, J_UP, J_WAIT };

struct wpa {                        /* the handshake (bcm_wpa.c) */
    u8 pmk[32], ptk[48];
    u8 tptk[48];                    /* a new one, until message 3 proves the access point has it too */
    u8 have_tptk;
    u8 anonce[32], snonce[32];
    u8 aa[6], spa[6];               /* the access point, us */
    u8 rsn[64];                     /* our RSN element: as sent when associating */
    u8 ap_rsn[64];                  /* the access point's, from its beacon */
    u8 replay[8];
    u8 have_replay, have_ptk, installed;
    u8 gtk[32], gtk_len, gtk_idx;
    u8 rsc[8];
    u8 want_ptk, want_gtk;          /* keys to give the firmware once the answer is out */
    u32 want_since;
    unsigned msg1, msg3, group, bad_mic, ignored;
    const char *why;                /* what went wrong, for the log and VMWIFI */
};

struct bcm {
    struct vmd_card *c;
    struct vmd_pci pci;
    volatile u8 *regs, *tcm;        /* BAR 0 (a 4 KB window on the backplane, ...), BAR 2 (the chip's RAM) */
    u32 tcm_len;
    u32 win;                        /* where the window is (~0: unknown) */

    u16 chip; u8 rev;
    char chipname[12];
    struct core cores[MAXCORES]; int ncores;
    u32 rambase, ramsize;

    const char *fw_name;            /* the firmware file used */
    u32 fw_len;
    int have_nvram, have_clm;
    char fw_ver[128];

    /* what the firmware shares (pcie.c: brcmf_pcie_shared_info) */
    u32 shared, shflags;
    u8 shver;
    u16 rx_dataoffset; u16 max_rxpost;
    u32 htod_mb, dtoh_mb, ringinfo;
    int mb_via_ctl;
    u32 con_base, con_buf, con_size;
    u8 idx_sz;                      /* 0: indices in TCM; else in idxbuf, this far apart */
    u8 *idxbuf;
    u32 idxbuf_len;

    struct ring ring[NCOMMON], flow;
    void *scratch, *ringupd;
    enum flow_state flow_state;

    u8 *rxmem, *ctlmem, *txmem, *iocbuf;
    u8 rx_out[ID_END];              /* the chip has this buffer */
    unsigned nrx, nev, nioc;        /* how many it has */
    u8 tx_used[NTXBUF];             /* 0 free, 1 waiting for the flow ring, 2 with the chip */
    u16 tx_len[NTXBUF];
    u8 tx_eapol[NTXBUF];
    u8 tx_fifo[NTXBUF];             /* waiting: slots in order */
    unsigned tx_wait, tx_next;
    int eapol_out;                  /* handshake frames not sent yet */

    /* commands */
    int ioc_done, ioc_status;
    u32 ioc_len, ioc_id;
    u16 ioc_seq;
    int fwerr;                      /* the firmware's answer to the last one */
    int in_ioctl;

    int alive;                      /* firmware running, rings made */
    int up;                         /* radio on (C_UP) */
    int dead;                       /* the firmware stopped */
    int iotype;                     /* chanspec format: 1 802.11n, 2 802.11ac */
    int busy;                       /* in a call: the tick stays out */

    /* wireless */
    int mode;                       /* packet driver receive mode */
    int scan;                       /* 0 none, 1 for VMWIFI, 2 for joining */
    int scan_done, scan_ok, scan_want;
    u32 scan_since;
    struct bss bss[MAXBSS]; int nbss;
    struct vmd_wifi_net nets[MAXBSS]; int nnets;    /* the last whole scan (-1: none) */

    enum join_state js;
    u32 js_since;
    char ssid[33], key[65];
    int have_pmk; char pmk_ssid[33], pmk_key[65];
    struct bss ap;
    int assoc_ok;
    int ev_down; u32 ev_reason;     /* the link went, and why */
    int ev_fail; u32 ev_status;     /* the join failed */
    int auth_failed;
    char fail[48]; int fail_code;
    signed char rssi; u32 rssi_time; int rssi_valid;
    struct wpa wpa;
    u8 eapol[512]; unsigned eapol_len;      /* one that came before the join was reported */

    /* counters */
    unsigned long rx_frames, rx_full, rx_bad, tx_frames, tx_refused, events, joins, drops;
};

/* ---- bcm_chip.c ---- */
int bcm_probe(struct bcm *b);                   /* map, find the cores, reset, RAM */
int bcm_boot(struct bcm *b);                    /* reset, firmware, rings, buffers: alive */
struct core *bcm_core(struct bcm *b, u16 id, int unit);
void bcm_console(struct bcm *b, int lines);     /* the firmware's own log, its last lines, to ours */
int bcm_console_text(struct bcm *b, char *out, unsigned room);
const char *const *bcm_firmware_for(u16 chip, u8 rev);
int bcm_is_fullmac(u16 device);                 /* a PCI device ID this driver drives */
u32 bcm_bp_read(struct bcm *b, u32 addr);
u16 bcm_bp_read16(struct bcm *b, u32 addr);
int bcm_map(struct bcm *b);
u8 *bcm_nvram(const u8 *in, u32 len, unsigned bus, u32 *outlen);   /* (malloc'd) */

/* ---- bcm_msgbuf.c ---- */
int bcm_rings_init(struct bcm *b);
int bcm_poll(struct bcm *b);                    /* what the chip has for us */
int bcm_ioctl(struct bcm *b, u32 cmd, void *buf, u32 len);      /* in and out in buf */
int bcm_set_int(struct bcm *b, u32 cmd, u32 v);
int bcm_iovar_set(struct bcm *b, const char *name, const void *data, u32 len);
int bcm_iovar_get(struct bcm *b, const char *name, void *data, u32 len);
int bcm_iovar_int(struct bcm *b, const char *name, u32 v);
int bcm_tx(struct bcm *b, const u8 *frame, unsigned len, int eapol);   /* 1: taken */
void bcm_mbdata(struct bcm *b, u32 data);       /* bcm_chip.c: mailbox data from the firmware */
int bcm_h2d_mb(struct bcm *b, u32 data);
void bcm_doorbell(struct bcm *b);               /* bcm_chip.c */
int bcm_check_mb(struct bcm *b);                /* bcm_chip.c: 0, or -1: the card is gone */

/* ---- bcm_wifi.c ---- */
void bcm_event(struct bcm *b, const u8 *frame, unsigned len);
void bcm_rx_eth(struct bcm *b, const u8 *frame, unsigned len);

/* ---- bcm_wpa.c ---- */
void wpa_pmk(const char *pass, const char *ssid, unsigned ssid_len, u8 pmk[32]);
void wpa_begin(struct wpa *w);                  /* a new association (aa, spa, rsn, ap_rsn, pmk set) */
/* an EAPOL frame from the access point (from its EAPOL header): the length
   of the answer put in out (512 bytes), 0: none */
unsigned wpa_rx(struct wpa *w, const u8 *e, unsigned len, u8 *out);
void rnd_stir(const void *p, unsigned n);
void rnd_bytes(u8 *out, unsigned n);
void sha1(const void *data, unsigned len, u8 out[20]);
void hmac_sha1(const u8 *key, unsigned klen, const void *data, unsigned len, u8 out[20]);
void prf_sha1(const u8 *key, unsigned klen, const char *label, const void *data, unsigned dlen, u8 *out, unsigned olen);
void aes_encrypt(const u8 key[16], const u8 in[16], u8 out[16]);
void aes_decrypt(const u8 key[16], const u8 in[16], u8 out[16]);
int aes_unwrap(const u8 kek[16], const u8 *in, unsigned len, u8 *out);   /* 0: good; out gets len - 8 */

/* ---- bcm_ident.c ---- */
int bcm_identify(char *out, unsigned room);     /* the Broadcom wireless cards here that the driver doesn't drive: how many */

/* ---- the hardware ---- */
#ifdef BCM_SIM
u32 sim_reg_read(struct bcm *b, u32 off, int size);
void sim_reg_write(struct bcm *b, u32 off, u32 v);
u32 sim_tcm_read(struct bcm *b, u32 off, int size);
void sim_tcm_write(struct bcm *b, u32 off, u32 v, int size);
u32 sim_cfg_read(struct bcm *b, int off);
void sim_cfg_write(struct bcm *b, int off, u32 v);
void sim_step(void);
u32 sim_tcm_size(void);
#define reg32(b, o) sim_reg_read(b, o, 4)
#define reg16(b, o) ((u16)sim_reg_read(b, o, 2))
#define reg32w(b, o, v) sim_reg_write(b, o, v)
#define tcm8(b, o) ((u8)sim_tcm_read(b, o, 1))
#define tcm16(b, o) ((u16)sim_tcm_read(b, o, 2))
#define tcm32(b, o) sim_tcm_read(b, o, 4)
#define tcm16w(b, o, v) sim_tcm_write(b, o, v, 2)
#define tcm32w(b, o, v) sim_tcm_write(b, o, v, 4)
#define cfg32(b, o) sim_cfg_read(b, o)
#define cfg32w(b, o, v) sim_cfg_write(b, o, v)
#define wait_us(us) do { sim_step(); udelay(us); } while (0)
#else
static inline u32 reg32(struct bcm *b, u32 o) { return *(volatile u32 *)(b->regs + o); }
static inline u16 reg16(struct bcm *b, u32 o) { return *(volatile u16 *)(b->regs + o); }
static inline void reg32w(struct bcm *b, u32 o, u32 v) { *(volatile u32 *)(b->regs + o) = v; }
static inline u8 tcm8(struct bcm *b, u32 o) { return b->tcm[o]; }
static inline u16 tcm16(struct bcm *b, u32 o) { return *(volatile u16 *)(b->tcm + o); }
static inline u32 tcm32(struct bcm *b, u32 o) { return *(volatile u32 *)(b->tcm + o); }
static inline void tcm16w(struct bcm *b, u32 o, u16 v) { *(volatile u16 *)(b->tcm + o) = v; }
static inline void tcm32w(struct bcm *b, u32 o, u32 v) { *(volatile u32 *)(b->tcm + o) = v; }
static inline u32 cfg32(struct bcm *b, int o) { return K->pci_read(&b->pci, o); }
static inline void cfg32w(struct bcm *b, int o, u32 v) { K->pci_write(&b->pci, o, v); }
#define wait_us(us) udelay(us)
#endif
static inline void wait_ms(u32 ms) { while (ms--) wait_us(1000); }

/* unaligned, and network order */
static inline u16 be16(const u8 *p) { return (u16)(p[0] << 8 | p[1]); }
static inline u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static inline void put_be16(u8 *p, unsigned v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static inline void put_be32(u8 *p, u32 v) { put_be16(p, v >> 16); put_be16(p + 2, v); }
static inline u32 le32(const u8 *p) { return (u32)p[3] << 24 | (u32)p[2] << 16 | (u32)p[1] << 8 | p[0]; }
static inline u16 le16(const u8 *p) { return (u16)(p[1] << 8 | p[0]); }

#endif
