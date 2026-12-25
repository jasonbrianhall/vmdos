/* smac.h: between the two halves of BRCMSMAC.VMD, which can't share headers:
   linux.c (Linux's brcmsmac and what stands in for its kernel) and
   brcmsmac.c (iPXE's 802.11 stack, as ATH9K.VMD uses it). */
#ifndef VMD_SMAC_H
#define VMD_SMAC_H
#include <stdint.h>

struct smac_pci { uint8_t bus, dev, fn, rev; uint16_t vendor, device, sub_vendor, sub_device; };

/* what net80211 wants of the card now: smac_config() passes on the changes */
struct smac_bss {
	uint8_t channel;		/* 1..13 */
	uint8_t bssid[6];		/* all 0: none yet */
	uint8_t assoc;
	uint16_t aid, beacon_int;
	uint8_t short_slot;
	uint32_t basic;			/* basic rates, bits in smac_rates' order */
	char ssid[33];
};
/* a frame's rate: indexes in this order (Linux's, 100 kbps units) */
#define SMAC_RATES 12
extern const uint16_t smac_rates[SMAC_RATES];	/* 1 2 5.5 11 6 9 12 18 24 36 48 54 Mbps */
#define SMAC_TX_CTS 1				/* protect it from 802.11b stations (CTS to self) */
#define SMAC_TX_SHORT 2				/* short preamble */

#define SMAC_RF_SWITCH 1			/* smac_open: the wireless switch is off */

int smac_attach(const struct smac_pci *p);	/* 0, or -errno */
void smac_detach(void);
const uint8_t *smac_mac(void);
int smac_channel(int ch, int *max_dbm);		/* 0: may be used; its power limit */
int smac_open(const uint8_t *mac, const struct smac_bss *b);	/* 0; SMAC_RF_SWITCH; -errno */
void smac_close(void);
void smac_config(const struct smac_bss *b);
/* cookie: given back to smac_tx_done, once, whatever happens (0 returned).
   Not 0: not taken, no smac_tx_done. */
int smac_tx(const uint8_t *frame, unsigned len, int rate, int fallback, int flags, void *cookie);
void smac_poll(void);
int smac_status(char *buf, unsigned len);

/* the other way */
void smac_rx(const uint8_t *frame, unsigned len, int dbm, int rate);
void smac_tx_done(void *cookie, int acked, int tries);
#endif
