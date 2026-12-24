/* RTLWIFI.VMD: Realtek's rtlwifi family of PCIe 802.11 chips, as in Linux
   drivers/net/wireless/realtek/rtlwifi: one core (rtl_core.c) and a small
   part per chip (rtl8723be.c, ...), chosen by PCI ID.

   The core does what every chip in the family does the same way: register
   access, power sequences, reading the efuse, finding and loading firmware,
   net80211, VMMOD's status. A chip (struct rtl_chip) brings its register
   tables and the steps that differ: power on and off, the firmware download,
   what it keeps in the efuse.

   Chips in the family (Linux rtlwifi, PCIe): RTL8188EE, RTL8188CE/8192CE,
   RTL8192SE, RTL8192DE, RTL8192EE, RTL8723AE, RTL8723BE, RTL8821AE/8812AE.
   Here so far: RTL8723BE. */
#ifndef RTL_H
#define RTL_H

#include <stdint.h>
#include <ipxe/pci.h>
#include <ipxe/net80211.h>
#include "../../src/vmd.h"
#include "pwrseqcmd.h"			/* (third_party/rtlwifi: struct wlan_pwr_cfg) */

extern const struct vmd_kapi *K;	/* (vmdlib) */

#define LOG( ... ) K->log ( "rtlwifi: " __VA_ARGS__ )

#define RTL_EFUSE_MAP_MAX	512	/* the largest logical efuse map (HWSET_MAX_SIZE) */

/* DMA rings (Linux: rtl_pci's, fewer entries). Each RX buffer is told
   to the chip as 9100 bytes, as Linux does (an 8 KB A-MSDU), and lies in
   its own 16 KB of pages, outside the module's heap: a frame the chip
   writes past what it should can't reach the heap's block headers. */
#define RTL_RX_RING		128		/* as many as memory allows, RTL_RX_MIN at least (Linux: 512) */
#define RTL_RX_MIN		32
#define RTL_RX_BUF		9100		/* (rtl_pci: rxbuffersize) */
#define RTL_RX_ALLOC		16384
#define RTL_TX_RING		64
enum rtl_queue {			/* the TX queues used (Linux has 9) */
	RTL_Q_MGMT = 0,			/* management frames */
	RTL_Q_BE,			/* data (best effort) */
	RTL_NQ,
};

/* What a received descriptor says */
struct rtl_rx {
	unsigned offset;		/* where the frame starts in the buffer */
	unsigned len;			/* its length, FCS included */
	int error;			/* CRC or ICV error */
	int report;			/* a firmware report (C2H), not a frame */
	int signal;			/* dBm (0: none) */
	unsigned rate;			/* 100 kbps (0: HT or unknown) */
};

struct rtl_dev;

enum rtl_fw_state {
	RTL_FW_NONE = 0,		/* not tried */
	RTL_FW_MISSING,			/* no file */
	RTL_FW_BAD,			/* too big, or not this chip's */
	RTL_FW_CHKSUM,			/* the chip didn't take it (checksum) */
	RTL_FW_NOT_READY,		/* taken, but it didn't start */
	RTL_FW_RUNNING,
};

/* Where a chip keeps the common fields in its efuse map (Linux: the params
   of rtl_get_hwinfo) */
struct rtl_efuse_layout {
	uint16_t id;			/* the value at offset 0 when the map is valid */
	uint16_t vid, did, svid, smid, mac, channel_plan, version, customer_id;
	uint16_t map_size;		/* HWSET_MAX_SIZE */
	uint16_t sections;		/* EFUSE_MAX_SECTION */
	uint16_t real_len;		/* EFUSE_REAL_CONTENT_LEN: physical bytes */
};

/* One chip of the family. Every step returns 0 or a negative error. */
struct rtl_chip {
	const char *name;				/* "RTL8723BE" */
	const char *const *firmware;			/* files under C:\LIB\FIRMWARE, best first (0-terminated) */
	const struct rtl_efuse_layout *efuse;
	size_t priv_size;				/* its own state (rtl->chip_priv) */
	int ht;						/* 802.11n: HT20, one stream (MCS 0-7) */

	/* the chip's version, then its own efuse fields (rtl->efuse is read
	   by then, when autoload worked) */
	void ( * read_version ) ( struct rtl_dev *rtl );
	void ( * efuse_power ) ( struct rtl_dev *rtl, int on );	/* (efuse_power_switch, for reading) */
	void ( * read_info ) ( struct rtl_dev *rtl );

	int ( * power_on ) ( struct rtl_dev *rtl );
	void ( * power_off ) ( struct rtl_dev *rtl );
	/* fw: the whole file. Sets rtl->fw_version/fw_subversion. Returns
	   -EINVAL (not its firmware), -EIO (checksum), other (didn't start). */
	int ( * load_fw ) ( struct rtl_dev *rtl, const uint8_t *fw, uint32_t len );

	/* lines for VMMOD's status (each "\r\n  ..."): how much it wrote */
	int ( * status ) ( struct rtl_dev *rtl, char *buf, unsigned len );

	/* ---- the radio (open: powered on, firmware running, rings made) */
	unsigned rx_desc_size;				/* bytes per RX ring entry */
	unsigned tx_desc_size;				/* bytes per TX ring entry */
	/* an RX entry for the hardware: buffer at bus address buf, len bytes;
	   last: the ring's end */
	void ( * rx_desc_init ) ( struct rtl_dev *rtl, void *desc, uint32_t buf, unsigned len, int last );
	/* 0: still the hardware's; else rx filled in (buf: its buffer) */
	int ( * rx_desc_query ) ( struct rtl_dev *rtl, void *desc, const uint8_t *buf, struct rtl_rx *rx );
	/* link a TX ring's n entries at bus address dma into a circle */
	void ( * tx_ring_init ) ( struct rtl_dev *rtl, void *ring, unsigned n, uint32_t dma );
	/* an 802.11 frame (no FCS) at data, len bytes, at rate (100 kbps;
	   0: the firmware's rate adaptation picks, with fallback), for the
	   hardware */
	void ( * tx_desc_fill ) ( struct rtl_dev *rtl, void *desc, enum rtl_queue q,
				  const void *data, unsigned len, unsigned rate );
	int ( * tx_desc_done ) ( struct rtl_dev *rtl, void *desc );	/* sent (or given up) */
	void ( * tx_kick ) ( struct rtl_dev *rtl, enum rtl_queue q );	/* look at the ring */
	/* the rest of the chip's start (rtl*_hw_init after the firmware):
	   baseband, RF, MAC, rings (rtl->rx_dma, rtl->tx[q].dma), receive on */
	int ( * start ) ( struct rtl_dev *rtl );
	void ( * set_channel ) ( struct rtl_dev *rtl, unsigned channel );
	/* joined bssid (rtl->link_rates: the rates it has), or 0: none */
	void ( * set_link ) ( struct rtl_dev *rtl, const uint8_t *bssid );
	/* the access point's signal, 0-100 (rate adaptation; 0: none) */
	void ( * rssi_report ) ( struct rtl_dev *rtl, unsigned percent );
	/* every 2 s with the radio on: adapt to the noise (percent: the
	   access point's signal, 0: not joined) (0: none) */
	void ( * adapt ) ( struct rtl_dev *rtl, unsigned percent );
	void ( * set_slot ) ( struct rtl_dev *rtl, int short_slot );
	void ( * set_mac ) ( struct rtl_dev *rtl, const uint8_t *mac );
	/* use antenna 0 (main) or 1 (aux), now if the radio's on; -1: only
	   ask. Returns the one in use (0: none to choose) */
	int ( * antenna ) ( struct rtl_dev *rtl, int which );

	/* stop any DMA left running (a warm boot from another OS), before
	   the PCI bus mastering goes on (0: none) */
	void ( * quiesce ) ( struct rtl_dev *rtl );
	/* the chip's DMA hung (non-zero: what it says) (0: none) */
	unsigned ( * dma_hung ) ( struct rtl_dev *rtl );
	/* registers worth logging when the radio has to be restarted */
	int ( * snapshot ) ( struct rtl_dev *rtl, char *buf, unsigned len );

	/* VMMOD rtlwifi args (for testing): 0 done, 1 failed, -1 unknown
	   (0: none) */
	int ( * control ) ( struct rtl_dev *rtl, char *buf, unsigned len );
};

struct rtl_txq {
	void *ring;
	uint32_t dma;
	struct io_buffer *iob[RTL_TX_RING];
	unsigned head, tail, used;	/* next to fill, next to finish, in flight */
	uint32_t busy_since;		/* (ms) the tail frame was given to the chip; */
	int stuck_told;			/* ... it was reported stuck */
};

struct rtl_dev {
	struct net80211_device *dev;
	struct pci_device *pci;
	const struct rtl_chip *chip;
	void *chip_priv;
	volatile uint8_t *regs;
	struct net80211_hw_info *hwinfo;
	int powered;

	/* efuse (rtl_get_hwinfo) */
	uint8_t efuse[RTL_EFUSE_MAP_MAX];
	unsigned efuse_used;		/* physical bytes in use */
	int efuse_read;			/* the map was read (autoload worked) */
	int efuse_ok;			/* ... and its ID is right */
	uint16_t eeprom_id, vid, did, svid, smid, eeprom_version;
	uint8_t channel_plan, customer_id;
	uint8_t mac[ETH_ALEN];
	int mac_from_efuse;

	/* firmware */
	enum rtl_fw_state fw;
	const char *fw_file;
	uint32_t fw_len;
	uint16_t fw_version;
	uint8_t fw_subversion;
	uint32_t fw_reg;		/* the chip's download register when it finished */

	/* radio */
	int open;
	unsigned channel;
	void *rx_ring;
	uint32_t rx_dma;
	uint8_t *rx_buf[RTL_RX_RING];
	unsigned rx_n;				/* how many of them there are */
	unsigned rx_idx;
	struct rtl_txq tx[RTL_NQ];
	unsigned long rx_frames, rx_errors, rx_reports, rx_nomem;
	unsigned long tx_frames, tx_full, tx_stuck;
	/* the watchdog (once a second): restarts of the radio, and why */
	uint32_t wd_time, rx_quiet_since;
	unsigned long wd_rx_frames;
	unsigned long restarts;
	uint32_t restart_time;
	const char *restart_why;
	int signal;			/* the last frame's, dBm */

	/* joined */
	int linked;
	uint32_t link_rates;		/* the access point's: bit 0 1 Mbps .. bit 11 54 Mbps,
					   bits 12-19 MCS 0-7 (802.11n in use) */
	int link_ht;			/* 802.11n in use (net80211's dev->ht) */
	int link_sgi;			/* ... with the short guard interval (the AP can) */
	int ap_signal;			/* its frames' signal, averaged, dBm (0: none yet) */
	uint32_t link_time;		/* when it joined (ms) */
	int ant_fixed;			/* antenna=main|aux: don't try the other */
	unsigned ant_swaps;
	int no_answer;			/* access points heard, none answering: restart the radio */
	/* the antenna test (ant_test): 0 to do or under way, 1 done, 2 done
	   and one is clearly better */
	int ant_judged, ant_second;	/* (second: on the other antenna) */
	uint8_t ant_bssid[ETH_ALEN];
	uint32_t ant_since;
	int ant_n[2], ant_sum[2];	/* beacons, their dBm: first antenna, second */
	int ant_first;			/* which that was */
	unsigned long rx_nosignal;
	uint32_t adapt_time;
	uint32_t rssi_sent;		/* when it was last told to the firmware (ms) */
	unsigned long tx_fw_rate, tx_fixed_rate;
	/* data frames from the access point: how many, how many sent again
	   (its Retry bit: it missed our ACK), at which rate (1..54 Mbps, HT) */
	unsigned long ap_data, ap_retry, ap_rate[13];
	unsigned long c2h_id[8];	/* firmware reports by ID (0-6, 7: others) */
};

/* bus address of memory (identity-mapped: the same) */
static inline uint32_t rtl_bus ( const void *p ) {
	return ( uint32_t ) ( unsigned long ) p;
}

/* ---- registers (rtl_read_byte .. rtl_write_dword, with the read back
   after each write that write_readback asks for) */
static inline uint8_t rtl_rd8 ( struct rtl_dev *rtl, unsigned r ) {
	return rtl->regs[r];
}
static inline uint16_t rtl_rd16 ( struct rtl_dev *rtl, unsigned r ) {
	return *( volatile uint16_t * ) ( rtl->regs + r );
}
static inline uint32_t rtl_rd32 ( struct rtl_dev *rtl, unsigned r ) {
	return *( volatile uint32_t * ) ( rtl->regs + r );
}
static inline void rtl_wr8 ( struct rtl_dev *rtl, unsigned r, uint8_t v ) {
	rtl->regs[r] = v;
	( void ) rtl_rd8 ( rtl, r );
}
static inline void rtl_wr16 ( struct rtl_dev *rtl, unsigned r, uint16_t v ) {
	*( volatile uint16_t * ) ( rtl->regs + r ) = v;
	( void ) rtl_rd16 ( rtl, r );
}
static inline void rtl_wr32 ( struct rtl_dev *rtl, unsigned r, uint32_t v ) {
	*( volatile uint32_t * ) ( rtl->regs + r ) = v;
	( void ) rtl_rd32 ( rtl, r );
}

/* ---- the core's helpers for chips (rtl_core.c) */
const char * rtl_hex ( const char *s, uint32_t *v );
void * rtl_pages ( size_t n );			/* zeroed DMA-able pages, outside the heap */
void rtl_set_bbreg ( struct rtl_dev *rtl, unsigned r, uint32_t mask, uint32_t v );
int rtl_pwrseq ( struct rtl_dev *rtl, const struct wlan_pwr_cfg *cmd );
uint8_t rtl_efuse_byte ( struct rtl_dev *rtl, unsigned addr );
int rtl_efuse_one_byte ( struct rtl_dev *rtl, unsigned addr, uint8_t *out );
uint16_t rtl_efuse16 ( struct rtl_dev *rtl, unsigned off );
void rtl_fw_page_write ( struct rtl_dev *rtl, unsigned mcufwdl, unsigned page,
			 const uint8_t *data, uint32_t len, uint32_t padded );

/* ---- the chips */
extern const struct rtl_chip rtl8723be_chip;

#endif
