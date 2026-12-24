/* RTLWIFI.VMD's core: what every chip of Realtek's rtlwifi family does the
   same way (see rtl.h), ported from Linux rtlwifi's core (core.c, efuse.c,
   base.c, pci.c), as an iPXE net80211 driver: the bridge
   (modules/ath9k/vmd_ipxe.c, built again as RTLWIFI.VMD) and iPXE's 802.11
   stack and WPA do the rest. Each function names the Linux one it comes
   from.

   probe   PCI, the registers, the chip's version, the efuse (MAC address
           and the chip's settings), power on and the firmware download
           (C:\LIB\FIRMWARE\rtlwifi\...): then it registers with net80211.
           (Linux loads the firmware at open: here at probe too, so VMMOD
           rtlwifi tells whether it works before anything else.)
   open    (VMWIFI's first scan or join) the chip's start: baseband, RF,
           MAC, the DMA rings; receive on. Polled, every tick: no
           interrupts.
   close   powered off; the next open powers on and loads the firmware.
   VMMOD rtlwifi shows what probe found and the radio's counters.

   802.11n: HT20, one stream (MCS 0-7), with the firmware's rate
   adaptation; net80211 does the association, QoS and block ack requests,
   the hardware the block acks.

   Not yet: 40 MHz, the chip's own encryption (net80211 does WPA in
   software), TX rate reports (the rate stays what net80211 picks), power
   saving. */

FILE_LICENCE ( GPL2_ONLY );

/* (iPXE's error codes name the file they come from: this one's, unused by iPXE) */
#define ERRFILE_rtl_core	( ERRFILE_DRIVER | 0x00f80000 )

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <ipxe/pci.h>
#include <ipxe/malloc.h>
#include <ipxe/net80211.h>
#include <ipxe/iobuf.h>
#include <ipxe/ethernet.h>
#include "rtl.h"

/* zeroed pages from the kernel, outside the module's heap (identity-mapped:
   their address is the bus address) */
void * rtl_pages ( size_t n ) {
	return K->page_alloc ( ( n + 4095 ) & ~( size_t ) 4095 );
}

/* Firmware VMMOD loads for us: every chip's (VMMOD skips the missing ones).
   Each chip lists its own, best first, in its rtl_chip. */
const char *const vmd_driver_firmware[] = {
	"rtlwifi/rtl8723befw_36.bin",	/* RTL8723BE */
	"rtlwifi/rtl8723befw.bin",
	NULL,
};

static const char *const fw_states[] = {
	"not loaded", "missing", "not this chip's", "checksum failed", "didn't start", "running",
};

/* ---------------------------------------------------------------- registers */

/* rtl_set_bbreg (rtl*_phy_set_bb_reg): the field under mask */
void rtl_set_bbreg ( struct rtl_dev *rtl, unsigned r, uint32_t mask, uint32_t v ) {
	unsigned shift = 0;

	if ( mask != 0xffffffff ) {
		while ( ! ( mask & ( 1u << shift ) ) )
			shift++;
		v = ( rtl_rd32 ( rtl, r ) & ~mask ) | ( ( v << shift ) & mask );
	}
	rtl_wr32 ( rtl, r, v );
}

/* ---------------------------------------------------------------- power sequences
   (core.c: rtl_hal_pwrseqcmdparsing, for any cut and fab, on PCIe) */

int rtl_pwrseq ( struct rtl_dev *rtl, const struct wlan_pwr_cfg *cmd ) {
	unsigned polls = 0;
	uint8_t v;

	for ( ; ; cmd++ ) {
		if ( ! ( cmd->fab_msk & PWR_FAB_ALL_MSK ) || ! ( cmd->cut_msk & PWR_CUT_ALL_MSK ) ||
		     ! ( cmd->interface_msk & PWR_INTF_PCI_MSK ) )
			continue;
		switch ( cmd->cmd ) {
		case PWR_CMD_READ:
			break;
		case PWR_CMD_WRITE:
			v = rtl_rd8 ( rtl, cmd->offset );
			v = ( v & ~cmd->msk ) | ( cmd->value & cmd->msk );
			rtl_wr8 ( rtl, cmd->offset, v );
			break;
		case PWR_CMD_POLLING:
			for ( ; ; ) {
				v = rtl_rd8 ( rtl, cmd->offset ) & cmd->msk;
				if ( v == ( cmd->value & cmd->msk ) )
					break;
				udelay ( 10 );
				if ( polls++ > 5000 ) {
					LOG ( "power sequence: register %#04x never became %#02x (mask %#02x)\n",
					      cmd->offset, cmd->value, cmd->msk );
					return -ETIMEDOUT;
				}
			}
			break;
		case PWR_CMD_DELAY:
			if ( cmd->value == PWRSEQ_DELAY_US )
				udelay ( cmd->offset );
			else
				mdelay ( cmd->offset );
			break;
		case PWR_CMD_END:
			return 0;
		}
	}
}

/* ---------------------------------------------------------------- efuse
   (efuse.c; REG_EFUSE_CTRL is 0x30 on every chip of the family) */

#define REG_EFUSE_CTRL		0x0030

/* read_efuse_byte: one byte of the physical efuse */
uint8_t rtl_efuse_byte ( struct rtl_dev *rtl, unsigned addr ) {
	unsigned tries = 0;
	uint8_t b;

	rtl_wr8 ( rtl, REG_EFUSE_CTRL + 1, addr & 0xff );
	b = rtl_rd8 ( rtl, REG_EFUSE_CTRL + 2 );
	rtl_wr8 ( rtl, REG_EFUSE_CTRL + 2, ( ( addr >> 8 ) & 0x03 ) | ( b & 0xfc ) );
	b = rtl_rd8 ( rtl, REG_EFUSE_CTRL + 3 );
	rtl_wr8 ( rtl, REG_EFUSE_CTRL + 3, b & 0x7f );
	while ( ! ( rtl_rd32 ( rtl, REG_EFUSE_CTRL ) & 0x80000000 ) && tries < 10000 )
		tries++;
	udelay ( 50 );
	return rtl_rd32 ( rtl, REG_EFUSE_CTRL ) & 0xff;
}

/* efuse_one_byte_read */
int rtl_efuse_one_byte ( struct rtl_dev *rtl, unsigned addr, uint8_t *out ) {
	unsigned tries = 0;

	rtl_wr8 ( rtl, REG_EFUSE_CTRL + 1, addr & 0xff );
	rtl_wr8 ( rtl, REG_EFUSE_CTRL + 2, ( ( addr >> 8 ) & 0x03 ) | ( rtl_rd8 ( rtl, REG_EFUSE_CTRL + 2 ) & 0xfc ) );
	rtl_wr8 ( rtl, REG_EFUSE_CTRL + 3, 0x72 );
	while ( ! ( rtl_rd8 ( rtl, REG_EFUSE_CTRL + 3 ) & 0x80 ) && tries < 100 )
		tries++;
	if ( tries >= 100 ) {
		*out = 0xff;
		return 0;
	}
	*out = rtl_rd8 ( rtl, REG_EFUSE_CTRL );
	return 1;
}

uint16_t rtl_efuse16 ( struct rtl_dev *rtl, unsigned off ) {
	return rtl->efuse[off] | ( rtl->efuse[off + 1] << 8 );
}

/* read_efuse: the logical map from the physical efuse's packets (a header:
   which section, and which of its 4 words follow) */
static void efuse_read_map ( struct rtl_dev *rtl ) {
	static uint16_t words[RTL_EFUSE_MAP_MAX / 8][4];
	const struct rtl_efuse_layout *lay = rtl->chip->efuse;
	unsigned addr = 0, used = 0, i, j, end = lay->real_len;
	uint8_t b, section, wren, hi;

	memset ( words, 0xff, sizeof ( words ) );
	b = rtl_efuse_byte ( rtl, addr );
	if ( b != 0xff ) {
		used++;
		addr++;
	}
	while ( b != 0xff && addr < end ) {
		if ( ( b & 0x1f ) == 0x0f ) {			/* extended header */
			hi = ( b & 0xe0 ) >> 5;
			b = rtl_efuse_byte ( rtl, addr );
			if ( ( b & 0x0f ) == 0x0f ) {
				addr++;
				b = rtl_efuse_byte ( rtl, addr );
				if ( b != 0xff && addr < end )
					addr++;
				continue;
			}
			section = ( ( b & 0xf0 ) >> 1 ) | hi;
			wren = b & 0x0f;
			addr++;
		} else {
			section = ( b >> 4 ) & 0x0f;
			wren = b & 0x0f;
		}
		if ( section < lay->sections ) {
			for ( i = 0; i < 4; i++ ) {
				if ( ! ( wren & 0x01 ) ) {
					words[section][i] = rtl_efuse_byte ( rtl, addr++ );
					used++;
					if ( addr >= end )
						break;
					words[section][i] |= rtl_efuse_byte ( rtl, addr++ ) << 8;
					used++;
					if ( addr >= end )
						break;
				}
				wren >>= 1;
			}
		}
		b = rtl_efuse_byte ( rtl, addr );
		if ( b != 0xff && addr < end ) {
			used++;
			addr++;
		}
	}
	for ( i = 0; i < lay->sections; i++ )
		for ( j = 0; j < 4; j++ ) {
			rtl->efuse[i * 8 + j * 2] = words[i][j] & 0xff;
			rtl->efuse[i * 8 + j * 2 + 1] = words[i][j] >> 8;
		}
	rtl->efuse_used = used;
}

/* rtl_efuse_shadow_map_update and rtl_get_hwinfo: the map, then the
   fields every chip has. (The caller checked autoload: REG_9346CR.) */
static void read_hwinfo ( struct rtl_dev *rtl ) {
	const struct rtl_efuse_layout *lay = rtl->chip->efuse;

	rtl->chip->efuse_power ( rtl, 1 );
	efuse_read_map ( rtl );
	rtl->chip->efuse_power ( rtl, 0 );
	rtl->efuse_read = 1;
	rtl->eeprom_id = rtl_efuse16 ( rtl, 0 );
	if ( rtl->eeprom_id != lay->id ) {
		LOG ( "efuse ID %04x, not %04x: ignoring it\n", rtl->eeprom_id, lay->id );
		return;
	}
	rtl->efuse_ok = 1;
	rtl->vid = rtl_efuse16 ( rtl, lay->vid );
	rtl->did = rtl_efuse16 ( rtl, lay->did );
	rtl->svid = rtl_efuse16 ( rtl, lay->svid );
	rtl->smid = rtl_efuse16 ( rtl, lay->smid );
	memcpy ( rtl->mac, &rtl->efuse[lay->mac], ETH_ALEN );
	rtl->mac_from_efuse = ! ( rtl->mac[0] & 0x01 ) &&	/* (not multicast, not all 0 or all 1) */
		memcmp ( rtl->mac, "\0\0\0\0\0\0", ETH_ALEN ) != 0;
	rtl->channel_plan = rtl->efuse[lay->channel_plan];
	rtl->eeprom_version = rtl_efuse16 ( rtl, lay->version );
	rtl->customer_id = rtl->efuse[lay->customer_id];
}

/* ---------------------------------------------------------------- firmware */

/* rtl_fw_page_write, rtl_fw_block_write: one page (of 4 KB) of firmware
   through the window at 0x1000, a byte at a time; past len up to padded
   (rtl_fill_dummy), zeros. mcufwdl: the chip's REG_MCUFWDL (0x80). */
void rtl_fw_page_write ( struct rtl_dev *rtl, unsigned mcufwdl, unsigned page,
			 const uint8_t *data, uint32_t len, uint32_t padded ) {
	uint32_t i;
	uint8_t b = rtl_rd8 ( rtl, mcufwdl + 2 );

	rtl_wr8 ( rtl, mcufwdl + 2, ( b & 0xf8 ) | ( page & 0x07 ) );
	for ( i = 0; i < padded; i++ )
		rtl_wr8 ( rtl, 0x1000 + i, i < len ? data[i] : 0 );
}

/* rtl_fw_cb, the chip's download: the first of its files VMMOD gave us */
static void load_firmware ( struct rtl_dev *rtl ) {
	const char *const *name;
	const uint8_t *fw = NULL;
	uint32_t len = 0;
	int rc;

	for ( name = rtl->chip->firmware; *name; name++ )
		if ( ( fw = K->firmware ( *name, &len ) ) != NULL )
			break;
	if ( ! fw ) {
		LOG ( "no firmware: copy %s (linux-firmware; uncompressed) to C:\\LIB\\FIRMWARE\\%s\n",
		      rtl->chip->firmware[0], rtl->chip->firmware[0] );
		rtl->fw = RTL_FW_MISSING;
		return;
	}
	rtl->fw_file = *name;
	rtl->fw_len = len;
	rc = rtl->chip->load_fw ( rtl, fw, len );
	rtl->fw = rc == 0 ? RTL_FW_RUNNING : rc == -EINVAL ? RTL_FW_BAD :
		  rc == -EIO ? RTL_FW_CHKSUM : RTL_FW_NOT_READY;
	LOG ( "%s: version %u.%u, %u bytes: %s\n", *name, rtl->fw_version, rtl->fw_subversion,
	      ( unsigned ) len, fw_states[rtl->fw] );
}

/* ---------------------------------------------------------------- rings
   (pci.c: _rtl_pci_init_rx_ring, _rtl_pci_init_tx_ring; made once, at the
   first open, from the module's DMA-able heap) */

static int rings_alloc ( struct rtl_dev *rtl ) {
	const struct rtl_chip *chip = rtl->chip;
	unsigned i, q;

	if ( rtl->rx_ring )
		return 0;
	/* (pages from the kernel, not the heap: see rtl.h) */
	rtl->rx_ring = rtl_pages ( chip->rx_desc_size * RTL_RX_RING );
	if ( ! rtl->rx_ring )
		return -ENOMEM;
	rtl->rx_dma = rtl_bus ( rtl->rx_ring );
	for ( i = 0; i < RTL_RX_RING; i++ )
		if ( ! ( rtl->rx_buf[i] = rtl_pages ( RTL_RX_ALLOC ) ) )
			break;
	if ( ( rtl->rx_n = i ) < RTL_RX_MIN )
		return -ENOMEM;
	for ( q = 0; q < RTL_NQ; q++ ) {
		rtl->tx[q].ring = rtl_pages ( chip->tx_desc_size * RTL_TX_RING );
		if ( ! rtl->tx[q].ring )
			return -ENOMEM;
		rtl->tx[q].dma = rtl_bus ( rtl->tx[q].ring );
	}
	return 0;
}

/* every RX entry the hardware's, every TX entry free */
static void rings_reset ( struct rtl_dev *rtl ) {
	const struct rtl_chip *chip = rtl->chip;
	unsigned i, q;

	memset ( rtl->rx_ring, 0, chip->rx_desc_size * RTL_RX_RING );
	for ( i = 0; i < rtl->rx_n; i++ )
		chip->rx_desc_init ( rtl, ( uint8_t * ) rtl->rx_ring + i * chip->rx_desc_size,
				     rtl_bus ( rtl->rx_buf[i] ), RTL_RX_BUF, i == rtl->rx_n - 1 );
	rtl->rx_idx = 0;
	for ( q = 0; q < RTL_NQ; q++ ) {
		memset ( rtl->tx[q].ring, 0, chip->tx_desc_size * RTL_TX_RING );
		chip->tx_ring_init ( rtl, rtl->tx[q].ring, RTL_TX_RING, rtl->tx[q].dma );
		rtl->tx[q].head = rtl->tx[q].tail = rtl->tx[q].used = 0;
		rtl->tx[q].stuck_told = 0;
	}
}

/* frames still in the TX rings: given back, failed (close) */
static void tx_drop_all ( struct rtl_dev *rtl ) {
	unsigned q;

	for ( q = 0; q < RTL_NQ; q++ ) {
		struct rtl_txq *t = &rtl->tx[q];
		while ( t->used ) {
			net80211_tx_complete ( rtl->dev, t->iob[t->tail], 0, -ECANCELED );
			t->iob[t->tail] = NULL;
			t->tail = ( t->tail + 1 ) % RTL_TX_RING;
			t->used--;
		}
	}
}

/* ---------------------------------------------------------------- net80211 */

static unsigned current_channel ( struct net80211_device *dev ) {
	return dev->channels[dev->channel].channel_nr;
}

static int rtl_open ( struct net80211_device *dev ) {
	struct rtl_dev *rtl = dev->priv;
	const struct rtl_chip *chip = rtl->chip;
	int rc;

	/* (closed: powered off) power on, the firmware again */
	if ( ! rtl->powered ) {
		if ( ( rc = chip->power_on ( rtl ) ) != 0 )
			return rc;
		rtl->powered = 1;
		load_firmware ( rtl );
	}
	if ( rtl->fw != RTL_FW_RUNNING ) {
		LOG ( "no radio without the firmware (%s)\n", fw_states[rtl->fw] );
		return -ENOENT;
	}
	if ( ( rc = rings_alloc ( rtl ) ) != 0 ) {
		LOG ( "no memory for the DMA rings\n" );
		return rc;
	}
	rings_reset ( rtl );
	if ( ( rc = chip->start ( rtl ) ) != 0 ) {
		LOG ( "the radio didn't start (%d)\n", rc );
		return rc;
	}
	chip->set_mac ( rtl, dev->netdev->ll_addr );
	rtl->channel = current_channel ( dev );
	chip->set_channel ( rtl, rtl->channel );
	chip->set_link ( rtl, NULL );
	rtl->open = 1;
	rtl->wd_time = rtl->rx_quiet_since = *K->ticks;
	rtl->wd_rx_frames = rtl->rx_frames;
	LOG ( "radio on, channel %u\n", rtl->channel );
	return 0;
}

static void rtl_close ( struct net80211_device *dev ) {
	struct rtl_dev *rtl = dev->priv;

	if ( ! rtl->open )
		return;
	rtl->open = 0;
	rtl->linked = 0;
	tx_drop_all ( rtl );
	rtl->chip->power_off ( rtl );		/* (Linux: rtl8723be_card_disable) */
	rtl->powered = 0;
	rtl->fw = RTL_FW_NONE;
	LOG ( "radio off\n" );
}

/* an EAPOL frame (the WPA handshake): data, LLC/SNAP, type 888e */
static int is_eapol ( const uint8_t *frame, size_t len ) {
	size_t hdr = ( frame[0] & 0x80 ) ? 26 : 24;		/* (QoS data: 2 more) */
	static const uint8_t snap[8] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x88, 0x8e };

	return len >= hdr + 8 && memcmp ( frame + hdr, snap, 8 ) == 0;
}

/* ARP or DHCP in the clear (rtl_is_special_data; ports 67 and 68) */
static int is_arp_dhcp ( const uint8_t *frame, size_t len ) {
	const uint8_t *p = frame + ( ( frame[0] & 0x80 ) ? 26 : 24 );
	size_t n = len - ( p - frame ), ihl;

	if ( ( frame[1] & 0x40 ) || len < 26 + 8 + 20 )		/* (encrypted: can't tell) */
		return 0;
	if ( p[0] != 0xaa || p[1] != 0xaa || p[6] != 0x08 )
		return 0;
	if ( p[7] == 0x06 )
		return 1;
	ihl = ( p[8] & 0x0f ) * 4;
	if ( p[7] != 0x00 || p[8 + 9] != 17 || n < 8 + ihl + 4 )
		return 0;
	p += 8 + ihl;
	return p[0] == 0 && p[2] == 0 && ( ( p[1] == 68 && p[3] == 67 ) || ( p[1] == 67 && p[3] == 68 ) );
}

/* the frame's rate (rtl_get_tcb_desc): management, group, EAPOL, ARP and
   DHCP frames at the lowest basic rate (1 Mbps before joining); once
   joined, the rest at the firmware's choice (0: its rate adaptation, with
   fallback), as Linux does. Everything in the first 3 s after joining goes
   at the lowest too: an open network has no handshake first, so DHCP
   starts before the firmware has heard the signal or tried a rate; and
   with WPA the driver can't see which frames are ARP and DHCP (net80211
   has encrypted them; Linux looks before the chip does). */
static unsigned tx_rate ( struct rtl_dev *rtl, struct net80211_device *dev, const uint8_t *frame, size_t len ) {
	unsigned i;

	if ( ( frame[0] & 0x0c ) != 0x08 || ( frame[4] & 0x01 ) || is_eapol ( frame, len ) ||
	     is_arp_dhcp ( frame, len ) ||
	     ( rtl->linked && ( uint32_t ) ( *K->ticks - rtl->link_time ) < 3000 ) ) {
		for ( i = 0; i < dev->nr_rates; i++ )
			if ( dev->basic_rates & ( 1u << i ) )
				return dev->rates[i];
		return 10;
	}
	if ( rtl->linked && rtl->chip->rssi_report )
		return 0;
	return dev->rates[dev->rate];
}

/* The frame goes in a ring, or back to the caller with an error (the
   caller frees it then: never here as well) */
static int rtl_transmit ( struct net80211_device *dev, struct io_buffer *iob ) {
	struct rtl_dev *rtl = dev->priv;
	const uint8_t *frame = iob->data;
	enum rtl_queue q = ( ( frame[0] & 0x0c ) == 0x08 ) ? RTL_Q_BE : RTL_Q_MGMT;
	struct rtl_txq *t = &rtl->tx[q];
	unsigned rate;

	if ( ! rtl->open )
		return -ENETDOWN;
	if ( t->used == RTL_TX_RING - 1 ) {	/* (one left empty, as Linux does) */
		rtl->tx_full++;
		return -ENOBUFS;
	}
	if ( ! t->used )
		t->busy_since = *K->ticks;
	t->iob[t->head] = iob;
	rate = tx_rate ( rtl, dev, frame, iob_len ( iob ) );
	if ( rate )
		rtl->tx_fixed_rate++;
	else
		rtl->tx_fw_rate++;
	rtl->chip->tx_desc_fill ( rtl, ( uint8_t * ) t->ring + t->head * rtl->chip->tx_desc_size, q,
				  iob->data, iob_len ( iob ), rate );
	t->head = ( t->head + 1 ) % RTL_TX_RING;
	t->used++;
	rtl->tx_frames++;
	rtl->chip->tx_kick ( rtl, q );
	return 0;
}

/* (pci.c: _rtl_pci_tx_isr) frames sent: back to net80211. (Linux gets no
   ACK report here either: retries 0.) */
static void tx_poll ( struct rtl_dev *rtl ) {
	unsigned q;

	for ( q = 0; q < RTL_NQ; q++ ) {
		struct rtl_txq *t = &rtl->tx[q];
		while ( t->used &&
			rtl->chip->tx_desc_done ( rtl, ( uint8_t * ) t->ring + t->tail * rtl->chip->tx_desc_size ) ) {
			net80211_tx_complete ( rtl->dev, t->iob[t->tail], 0, 0 );
			t->iob[t->tail] = NULL;
			t->tail = ( t->tail + 1 ) % RTL_TX_RING;
			t->used--;
			t->busy_since = *K->ticks;
			t->stuck_told = 0;
		}
		/* the chip holding a frame for 2 s: stuck. Said once, and the
		   queue looked at again (a lost kick) */
		if ( t->used && ( uint32_t ) ( *K->ticks - t->busy_since ) >= 2000 && ! t->stuck_told ) {
			t->stuck_told = 1;
			rtl->tx_stuck++;
			LOG ( "TX queue %u stuck: %u frames held by the chip for 2 s\n", q, t->used );
			rtl->chip->tx_kick ( rtl, q );
		}
	}
}

/* (pci.c: _rtl_pci_rx_interrupt) frames in: copied out, and the entry
   given back to the hardware */
/* Which antenna? The efuse says, but on some laptops wrongly (Linux has
   ant_sel for them). So the first time there's an access point to join,
   and it's heard less than well: ANT_BEACONS of its beacons on this
   antenna, as many on the other, and the one that hears it ANT_BETTER dB
   louder is it. Under a second, once; antenna=main|aux says instead. */
#define ANT_BEACONS 4
#define ANT_GOOD (-45)
#define ANT_BETTER 6

static void ant_test_end ( struct rtl_dev *rtl, int judged ) {
	if ( rtl->ant_second && judged < 3 )
		rtl->chip->antenna ( rtl, rtl->ant_first );	/* (3: the second's better) */
	rtl->ant_second = 0;
	rtl->ant_judged = judged > 2 ? 2 : judged;
	if ( ! judged )
		rtl->ant_n[0] = rtl->ant_n[1] = rtl->ant_sum[0] = rtl->ant_sum[1] = 0;
}

static void ant_test ( struct rtl_dev *rtl, const uint8_t *f, unsigned len, int signal ) {
	static const char *const names[2] = { "main", "aux" };
	uint32_t now = *K->ticks;
	int k = rtl->ant_second, a, b;

	if ( rtl->ant_judged || rtl->ant_fixed || ! rtl->chip->antenna || ! signal || len < 24 || f[0] != 0x80 ||
	     ! ( rtl->dev->state & NET80211_PROBED ) || memcmp ( f + 16, rtl->dev->bssid, ETH_ALEN ) != 0 )
		return;
	if ( ! rtl->ant_n[0] && rtl->linked && ( uint32_t ) ( now - rtl->link_time ) < 10000 )
		return;					/* (DHCP first) */
	if ( memcmp ( rtl->ant_bssid, rtl->dev->bssid, ETH_ALEN ) != 0 ) {
		ant_test_end ( rtl, 0 );
		memcpy ( rtl->ant_bssid, rtl->dev->bssid, ETH_ALEN );
		k = 0;
	}
	if ( k && ( uint32_t ) ( now - rtl->ant_since ) < 30 )
		return;					/* (it may be from before the switch) */
	rtl->ant_sum[k] += signal;
	if ( ++rtl->ant_n[k] < ANT_BEACONS )
		return;
	a = rtl->ant_sum[0] / rtl->ant_n[0];
	if ( ! k ) {
		rtl->ant_first = rtl->chip->antenna ( rtl, -1 );
		if ( a >= ANT_GOOD ) {
			ant_test_end ( rtl, 2 );
			return;
		}
		rtl->ant_second = 1;
		rtl->ant_since = now;
		rtl->chip->antenna ( rtl, ! rtl->ant_first );
		return;
	}
	b = rtl->ant_sum[1] / rtl->ant_n[1];
	ant_test_end ( rtl, b >= a + ANT_BETTER ? 3 : a >= b + ANT_BETTER ? 2 : 1 );
	LOG ( "antenna test: %s %d dBm, %s %d dBm: using %s\n", names[rtl->ant_first], a, names[! rtl->ant_first], b,
	      names[!! rtl->chip->antenna ( rtl, -1 )] );
}

/* the test's second antenna hears nothing, or the join moved on */
static void ant_test_poll ( struct rtl_dev *rtl ) {
	if ( ! rtl->ant_second )
		return;
	if ( ! ( rtl->dev->state & NET80211_PROBED ) ) {
		ant_test_end ( rtl, 0 );
	} else if ( ( uint32_t ) ( *K->ticks - rtl->ant_since ) > 1500 ) {
		LOG ( "antenna test: the %s antenna hears nothing\n", rtl->ant_first ? "main" : "aux" );
		ant_test_end ( rtl, 2 );
	}
}

static void rx_poll ( struct rtl_dev *rtl ) {
	const struct rtl_chip *chip = rtl->chip;
	unsigned n;

	for ( n = 0; n < rtl->rx_n; n++ ) {
		unsigned i = rtl->rx_idx;
		void *desc = ( uint8_t * ) rtl->rx_ring + i * chip->rx_desc_size;
		struct rtl_rx rx;
		struct io_buffer *iob;

		memset ( &rx, 0, sizeof ( rx ) );
		if ( ! chip->rx_desc_query ( rtl, desc, rtl->rx_buf[i], &rx ) )
			break;
		__asm__ __volatile__ ( "" : : : "memory" );
		if ( rx.report ) {
			uint8_t id = rtl->rx_buf[i][rx.offset];
			rtl->rx_reports++;
			rtl->c2h_id[id < 7 ? id : 7]++;
		} else if ( rx.error || rx.len <= 4 || rx.offset + rx.len > RTL_RX_BUF ) {
			rtl->rx_errors++;
		} else if ( ! ( iob = alloc_iob ( rx.len ) ) ) {
			rtl->rx_nomem++;
		} else {
			const uint8_t *f = rtl->rx_buf[i] + rx.offset;
			memcpy ( iob_put ( iob, rx.len ), f, rx.len );
			rtl->rx_frames++;
			if ( rx.signal )
				rtl->signal = rx.signal;
			/* the access point's signal (addr2: its frames), for the
			   firmware's rate adaptation */
			if ( rtl->linked && rx.len >= 16 && memcmp ( f + 10, rtl->dev->bssid, ETH_ALEN ) == 0 ) {
				static const uint16_t rates[12] = { 10, 20, 55, 110, 60, 90, 120, 180, 240, 360, 480, 540 };
				unsigned r;
				if ( rx.signal )
					rtl->ap_signal = rtl->ap_signal ? ( rtl->ap_signal * 7 + rx.signal ) / 8 : rx.signal;
				if ( ( f[0] & 0x0c ) == 0x08 ) {		/* data */
					rtl->ap_data++;
					if ( f[1] & 0x08 )
						rtl->ap_retry++;
					for ( r = 0; r < 12 && rates[r] != rx.rate; r++ )
						;
					rtl->ap_rate[r]++;			/* (12: HT or unknown) */
				}
			}
			else
				rtl->rx_nosignal++;
			ant_test ( rtl, f, rx.len, rx.signal );
			/* (no signal with it: neither good nor bad; 0 dBm would make
			   it the best access point to join) */
			net80211_rx ( rtl->dev, iob, rx.signal ? rx.signal : -70, rx.rate );
		}
		__asm__ __volatile__ ( "" : : : "memory" );
		chip->rx_desc_init ( rtl, desc, rtl_bus ( rtl->rx_buf[i] ), RTL_RX_BUF, i == rtl->rx_n - 1 );
		rtl->rx_idx = ( i + 1 ) % rtl->rx_n;
	}
}

/* rtl_query_rxpwrpercentage */
static unsigned rssi_percent ( int dbm ) {
	return dbm <= -100 ? 0 : dbm >= 0 ? 100 : ( unsigned ) ( 100 + dbm );
}

/* The radio stopped (the chip's DMA hung, a TX queue held, nothing
   received while joined): what the chip says goes to the log, then a
   restart, as a close and an open (power off, on, the firmware, the
   start), and net80211 joins again. Not more than once in 10 s. */
static void rtl_restart ( struct rtl_dev *rtl, const char *why ) {
	struct net80211_device *dev = rtl->dev;
	char buf[200];

	if ( rtl->restarts && ( uint32_t ) ( *K->ticks - rtl->restart_time ) < 10000 )
		return;
	rtl->restarts++;
	rtl->restart_time = *K->ticks;
	rtl->restart_why = why;
	buf[0] = 0;
	if ( rtl->chip->snapshot )
		rtl->chip->snapshot ( rtl, buf, sizeof ( buf ) );
	LOG ( "radio stopped (%s): restarting it; RX ring at %u, TX in flight %u/%u; %s\n", why,
	      rtl->rx_idx, rtl->tx[RTL_Q_MGMT].used, rtl->tx[RTL_Q_BE].used, buf );
	rtl_close ( dev );
	if ( rtl_open ( dev ) != 0 ) {
		LOG ( "the radio didn't come back\n" );
		return;
	}
	rtl->wd_time = rtl->rx_quiet_since = *K->ticks;
	rtl->wd_rx_frames = rtl->rx_frames;
	net80211_autoassociate ( dev );
}

static void watchdog ( struct rtl_dev *rtl ) {
	uint32_t now = *K->ticks;
	unsigned q, hung;

	if ( ( uint32_t ) ( now - rtl->wd_time ) < 1000 )
		return;
	rtl->wd_time = now;
	if ( rtl->no_answer ) {
		rtl->no_answer = 0;
		ant_test_end ( rtl, 0 );		/* (what it measured may be the fault's doing) */
		rtl_restart ( rtl, "access points heard, but none answered" );
		return;
	}
	if ( rtl->rx_frames != rtl->wd_rx_frames ) {
		rtl->wd_rx_frames = rtl->rx_frames;
		rtl->rx_quiet_since = now;
	}
	if ( rtl->chip->dma_hung && ( hung = rtl->chip->dma_hung ( rtl ) ) != 0 ) {
		rtl_restart ( rtl, hung & 2 ? "the chip's RX DMA hung" : "the chip's TX DMA hung" );
		return;
	}
	for ( q = 0; q < RTL_NQ; q++ )
		if ( rtl->tx[q].stuck_told ) {
			rtl_restart ( rtl, "a TX queue held by the chip" );
			return;
		}
	/* (beacons alone come ten times a second) */
	if ( rtl->linked && ( uint32_t ) ( now - rtl->rx_quiet_since ) >= 3000 )
		rtl_restart ( rtl, "nothing received for 3 s" );
}

static void rtl_poll ( struct net80211_device *dev ) {
	struct rtl_dev *rtl = dev->priv;

	if ( ! rtl->open )
		return;
	tx_poll ( rtl );
	rx_poll ( rtl );
	ant_test_poll ( rtl );
	watchdog ( rtl );
	if ( ! rtl->open )
		return;
	/* (rtl8723be_dm_watchdog, every 2 s: the sensitivity ...) */
	if ( rtl->chip->adapt && ( uint32_t ) ( *K->ticks - rtl->adapt_time ) >= 2000 &&
	     ( ! rtl->linked || rtl->ap_signal ) && ! rtl->ant_second ) {
		rtl->adapt_time = *K->ticks;
		rtl->chip->adapt ( rtl, rtl->linked ? rssi_percent ( rtl->ap_signal ) : 0 );
	}
	/* (... and rtl8723be_dm_check_rssi_monitor) */
	if ( rtl->linked && rtl->ap_signal && rtl->chip->rssi_report &&
	     ( uint32_t ) ( *K->ticks - rtl->rssi_sent ) >= 2000 ) {
		rtl->rssi_sent = *K->ticks;
		rtl->chip->rssi_report ( rtl, rssi_percent ( rtl->ap_signal ) );
	}
}

static void rtl_irq ( struct net80211_device *dev __unused, int enable __unused ) {
	/* (polled: the chip's interrupts stay masked) */
}

static int rtl_config ( struct net80211_device *dev, int changed ) {
	struct rtl_dev *rtl = dev->priv;

	if ( ! rtl->open )
		return 0;
	if ( changed & NET80211_CFG_CHANNEL ) {
		rtl->channel = current_channel ( dev );
		rtl->chip->set_channel ( rtl, rtl->channel );
	}
	if ( changed & NET80211_CFG_ASSOC ) {
		static const uint16_t rates[12] = { 10, 20, 55, 110, 60, 90, 120, 180, 240, 360, 480, 540 };
		unsigned i, j;

		rtl->linked = !! ( dev->state & NET80211_ASSOCIATED );
		rtl->link_time = *K->ticks;
		rtl->link_rates = 0;
		rtl->ap_signal = 0;
		rtl->ap_data = rtl->ap_retry = 0;
		memset ( rtl->ap_rate, 0, sizeof ( rtl->ap_rate ) );
		rtl->link_ht = rtl->linked && dev->ht;
		rtl->link_sgi = rtl->link_ht && ( dev->ap_ht_info & IEEE80211_HT_CAP_SGI20 );
		if ( rtl->linked )
			for ( i = 0; i < dev->nr_rates; i++ )
				for ( j = 0; j < 12; j++ )
					if ( dev->rates[i] == rates[j] )
						rtl->link_rates |= 1u << j;
		if ( rtl->link_ht )
			rtl->link_rates |= ( uint32_t ) dev->ap_mcs << 12;	/* (MCS 0-7, ours too) */
		rtl->chip->set_link ( rtl, rtl->linked ? dev->bssid : NULL );
	}
	if ( changed & NET80211_CFG_PHY_PARAMS )
		rtl->chip->set_slot ( rtl, !! ( dev->phy_flags & NET80211_PHY_USE_SHORT_SLOT ) );
	/* (NET80211_CFG_RATE: each frame carries its rate) */
	return 0;
}

static struct net80211_device_operations rtl_ops = {
	.open = rtl_open,
	.close = rtl_close,
	.transmit = rtl_transmit,
	.poll = rtl_poll,
	.irq = rtl_irq,
	.config = rtl_config,
};

/* a hex number (0x optional): past it, or NULL when there's none */
const char * rtl_hex ( const char *s, uint32_t *v ) {
	const char *start;
	uint32_t n = 0;

	while ( *s == ' ' )
		s++;
	if ( s[0] == '0' && ( s[1] == 'x' || s[1] == 'X' ) )
		s += 2;
	for ( start = s; ; s++ ) {
		char c = *s;
		if ( c >= '0' && c <= '9' )
			n = n << 4 | ( c - '0' );
		else if ( c >= 'a' && c <= 'f' )
			n = n << 4 | ( c - 'a' + 10 );
		else if ( c >= 'A' && c <= 'F' )
			n = n << 4 | ( c - 'A' + 10 );
		else
			break;
	}
	if ( s == start )
		return NULL;
	*v = n;
	return s;
}

/* VMMOD rtlwifi rd=, wr=, ...: the chip's */
int vmd_driver_control ( struct net80211_device *dev, char *buf, unsigned len ) {
	struct rtl_dev *rtl = dev->priv;

	if ( strncmp ( buf, "antenna=", 8 ) == 0 && rtl->chip->antenna ) {
		const char *w = buf + 8;
		int which = strcmp ( w, "main" ) == 0 ? 0 : strcmp ( w, "aux" ) == 0 ? 1 : -1;

		if ( which < 0 && strcmp ( w, "auto" ) != 0 )
			return snprintf ( buf, len, "antenna=main, antenna=aux or antenna=auto" ), 1;
		ant_test_end ( rtl, 0 );
		rtl->ant_fixed = which >= 0;
		rtl->ant_swaps = 0;
		which = rtl->chip->antenna ( rtl, which );
		snprintf ( buf, len, "Antenna: %s%s", which ? "aux" : "main",
			   rtl->ant_fixed ? "." : "; tested against the other at the next join." );
		return 0;
	}
	if ( ! rtl->chip->control )
		return -1;
	if ( ! rtl->powered ) {
		snprintf ( buf, len, "rtlwifi: the chip is off (VMWIFI /L turns the radio on)" );
		return 1;
	}
	return rtl->chip->control ( rtl, buf, len );
}

extern unsigned vmd_refused;			/* (net80211.c) */

/* an access point that's heard but answers nothing: try the other antenna.
   (After the 1st, 3rd, 5th failure ...: with the access points taking
   turns, each gets both antennas.) Not found on it at all: back. */
void vmd_driver_join_failed ( struct net80211_device *dev, unsigned n, int no_answer ) {
	struct rtl_dev *rtl = dev->priv;
	int which;

	/* (after the 2nd, 5th ...: the radio off and on, as a chip that
	   started badly may only be cured by that) */
	if ( rtl->open && no_answer && n % 3 == 2 )
		rtl->no_answer = 1;
	if ( ! rtl->open || rtl->ant_fixed || rtl->ant_judged == 2 || ! rtl->chip->antenna )
		return;
	if ( no_answer ? ! ( n & 1 ) : ( vmd_refused || ! ( rtl->ant_swaps & 1 ) || ( dev->state & NET80211_PROBED ) ) )
		return;
	if ( rtl->ant_second )
		ant_test_end ( rtl, 0 );
	which = ! rtl->chip->antenna ( rtl, -1 );
	rtl->chip->antenna ( rtl, which );
	rtl->ant_swaps++;
	LOG ( "%s: trying the %s antenna\n", no_answer ? "no answer" : "not heard", which ? "aux" : "main" );
}

/* DOS's address: the card takes it (the bridge joins again after) */
void vmd_driver_set_mac ( struct net80211_device *dev, const uint8_t *mac ) {
	struct rtl_dev *rtl = dev->priv;

	if ( rtl->open )
		rtl->chip->set_mac ( rtl, mac );
}

/* 2.4 GHz, channels 1-13 (Linux's default plan, COUNTRY_CODE_WORLD_WIDE_13).
   (5 GHz, for the chips that have it: with them.) */
static void fill_hwinfo ( struct rtl_dev *rtl, struct net80211_hw_info *hw ) {
	static const uint16_t rates[] = { 10, 20, 55, 110, 60, 90, 120, 180, 240, 360, 480, 540 };
	int i;

	memcpy ( hw->hwaddr, rtl->mac, ETH_ALEN );
	hw->modes = NET80211_MODE_B | NET80211_MODE_G;
	hw->bands = NET80211_BAND_BIT_2GHZ;
	hw->flags = NET80211_HW_RX_HAS_FCS;		/* (RCR_APPFCS) */
	if ( rtl->chip->ht )
		hw->flags |= NET80211_HW_HT;		/* (HT20, MCS 0-7: net80211 asks for it) */
	hw->signal_type = NET80211_SIGNAL_DBM;
	hw->signal_max = 0;
	for ( i = 0; i < 13; i++ ) {
		hw->channels[i].band = NET80211_BAND_2GHZ;
		hw->channels[i].channel_nr = i + 1;
		hw->channels[i].center_freq = 2412 + 5 * i;
		hw->channels[i].hw_value = i + 1;
		hw->channels[i].maxpower = 20;
	}
	hw->nr_channels = 13;
	for ( i = 0; i < ( int ) ( sizeof ( rates ) / sizeof ( rates[0] ) ); i++ )
		hw->rates[NET80211_BAND_2GHZ][i] = rates[i];
	hw->nr_rates[NET80211_BAND_2GHZ] = i;
	hw->channel_change_time = 5000;
}

/* ---------------------------------------------------------------- VMMOD rtlwifi */

int vmd_driver_status ( struct net80211_device *dev, char *buf, unsigned len ) {
	struct rtl_dev *rtl = dev->priv;
	int n = 0;

	/* (snprintf says how much it would have written: kept inside buf) */
#define ADD( ... ) do {								\
		if ( ( unsigned ) n + 1 < len )					\
			n += snprintf ( buf + n, len - n, __VA_ARGS__ );	\
		if ( len && ( unsigned ) n >= len )				\
			n = len - 1;						\
	} while ( 0 )

	ADD ( "\r\n  %s: %s", rtl->chip->name, rtl->powered ? "powered on" : "off" );
	ADD ( "\r\n  efuse: %s, %u bytes used; ID %04x, %04x:%04x subsystem %04x:%04x,"
	      " version %u, customer %02x",
	      rtl->efuse_ok ? "read" : rtl->efuse_read ? "wrong ID" : "autoload failed",
	      rtl->efuse_used, rtl->eeprom_id, rtl->vid, rtl->did, rtl->svid, rtl->smid,
	      rtl->eeprom_version, rtl->customer_id );
	ADD ( "\r\n  MAC %s (%s), channel plan %02x", eth_ntoa ( rtl->mac ),
	      rtl->mac_from_efuse ? "efuse" : "made up", rtl->channel_plan );
	ADD ( "\r\n  firmware: %s", fw_states[rtl->fw] );
	if ( rtl->fw == RTL_FW_MISSING )
		ADD ( " (C:\\LIB\\FIRMWARE\\%s)", rtl->chip->firmware[0] );
	if ( rtl->fw_file )
		ADD ( " (%s, version %u.%u, %u bytes)", rtl->fw_file,
		      rtl->fw_version, rtl->fw_subversion, ( unsigned ) rtl->fw_len );
	if ( rtl->fw > RTL_FW_BAD )
		ADD ( "; download register %08x", rtl->fw_reg );
	if ( rtl->chip->status && ( unsigned ) n + 1 < len )
		n += rtl->chip->status ( rtl, buf + n, len - n );
	if ( rtl->open )
		ADD ( "\r\n  radio on, channel %u; received %lu frames (last %d dBm), %lu errors, %lu firmware reports,"
		      " %lu dropped (no memory); sent %lu, ring full %lu times, stuck %lu times, in flight %u/%u",
		      rtl->channel, rtl->rx_frames, rtl->signal, rtl->rx_errors, rtl->rx_reports,
		      rtl->rx_nomem, rtl->tx_frames, rtl->tx_full, rtl->tx_stuck, rtl->tx[RTL_Q_MGMT].used, rtl->tx[RTL_Q_BE].used );
	else
		ADD ( "\r\n  radio off (VMWIFI turns it on)" );
	if ( rtl->chip->antenna ) {
		int w = rtl->chip->antenna ( rtl, -1 );
		ADD ( "\r\n  antenna in use: %s%s", w ? "aux" : "main", rtl->ant_fixed ? " (antenna=)" : "" );
		if ( rtl->ant_judged && rtl->ant_n[0] )
			ADD ( "; tested: %s %d dBm", rtl->ant_first ? "aux" : "main", rtl->ant_sum[0] / rtl->ant_n[0] );
		if ( rtl->ant_judged && rtl->ant_n[1] )
			ADD ( ", %s %d dBm", rtl->ant_first ? "main" : "aux", rtl->ant_sum[1] / rtl->ant_n[1] );
		ADD ( "; frames without a signal reading %lu", rtl->rx_nosignal );
	}
	if ( rtl->linked )
		ADD ( "\r\n  joined (%s): the access point's rates %05x, its signal %d dBm; sent at the firmware's rate %lu,"
		      " at fixed rates %lu", rtl->link_ht ? ( rtl->link_sgi ? "802.11n, short GI" : "802.11n" ) : "802.11g",
		      rtl->link_rates, rtl->ap_signal, rtl->tx_fw_rate, rtl->tx_fixed_rate );
	if ( rtl->restarts )
		ADD ( "\r\n  radio restarted %lu times (last: %s, %lu s ago)", rtl->restarts, rtl->restart_why,
		      ( unsigned long ) ( ( *K->ticks - rtl->restart_time ) / 1000 ) );
	if ( rtl->linked ) {
		static const char *const names[13] = { "1", "2", "5.5", "11", "6", "9", "12", "18", "24", "36", "48", "54", "HT" };
		unsigned r;
		ADD ( "\r\n  its data frames %lu, sent again %lu; Mbps:", rtl->ap_data, rtl->ap_retry );
		for ( r = 0; r < 13; r++ )
			if ( rtl->ap_rate[r] )
				ADD ( " %s:%lu", names[r], rtl->ap_rate[r] );
	}
	if ( rtl->rx_reports ) {
		unsigned r;
		ADD ( "\r\n  firmware reports by ID:" );
		for ( r = 0; r < 8; r++ )
			if ( rtl->c2h_id[r] )
				ADD ( " %u%s:%lu", r, r == 7 ? "+" : "", rtl->c2h_id[r] );
	}
	return n;
#undef ADD
}

/* ---------------------------------------------------------------- PCI */

static const struct rtl_chip *const chips[] = {
	&rtl8723be_chip,
};

static int rtl_probe ( struct pci_device *pci ) {
	const struct rtl_chip *chip = chips[pci->id->driver_data];
	struct net80211_device *dev;
	struct rtl_dev *rtl;
	unsigned long bar;
	int rc;

	dev = net80211_alloc ( sizeof ( *rtl ) );
	if ( ! dev )
		return -ENOMEM;
	rtl = dev->priv;
	rtl->dev = dev;
	rtl->pci = pci;
	rtl->chip = chip;
	pci_set_drvdata ( pci, dev );
	if ( chip->priv_size && ! ( rtl->chip_priv = zalloc ( chip->priv_size ) ) ) {
		rc = -ENOMEM;
		goto err;
	}

	/* registers: memory BAR 2 on the PCIe chips (Linux: rtl_hal_cfg.bar_id;
	   BAR 0 is I/O ports) */
	bar = pci_bar_start ( pci, PCI_BASE_ADDRESS_2 );
	if ( ! bar ) {
		LOG ( "BAR 2 (registers) isn't assigned\n" );
		rc = -ENODEV;
		goto err;
	}
	rtl->regs = pci_ioremap ( pci, bar, 0x4000 );
	if ( ! rtl->regs ) {
		rc = -ENODEV;
		goto err;
	}

	/* After a warm boot the chip may still be receiving into memory the
	   last OS had: bus mastering off (no DMA at all), registers on, its
	   DMA paused; then mastering on */
	{
		uint16_t cmd;
		pci_read_config_word ( pci, PCI_COMMAND, &cmd );
		pci_write_config_word ( pci, PCI_COMMAND, ( cmd | PCI_COMMAND_MEM ) & ~PCI_COMMAND_MASTER );
		if ( chip->quiesce )
			chip->quiesce ( rtl );
	}
	adjust_pci_device ( pci );

	/* (rtl*_read_eeprom_info) */
	chip->read_version ( rtl );
	if ( ! ( rtl_rd8 ( rtl, 0x000a ) & BIT ( 5 ) ) )	/* REG_9346CR: autoload */
		LOG ( "autoload failed (REG_9346CR %02x): no MAC address or settings\n", rtl_rd8 ( rtl, 0x000a ) );
	else if ( rtl_rd8 ( rtl, 0x000a ) & BIT ( 4 ) )
		LOG ( "boots from an EEPROM, not efuse: not supported\n" );
	else
		read_hwinfo ( rtl );
	chip->read_info ( rtl );

	/* No valid address: a made-up, locally administered one (Linux uses a
	   random one), the same each time in the same slot */
	if ( ! rtl->mac_from_efuse ) {
		static const uint8_t made_up[ETH_ALEN] = { 0x02, 0xe0, 0x4c, 0x00, 0x00, 0x00 };
		memcpy ( rtl->mac, made_up, ETH_ALEN );
		rtl->mac[4] = pci->device & 0xff;
		rtl->mac[5] = pci->busdevfn & 0xff;
		LOG ( "no MAC address in the efuse: using %s\n", eth_ntoa ( rtl->mac ) );
	}
	LOG ( "%s, MAC %s%s\n", chip->name, eth_ntoa ( rtl->mac ), rtl->mac_from_efuse ? "" : " (made up)" );

	/* (for now: see the top) */
	if ( chip->power_on ( rtl ) == 0 ) {
		rtl->powered = 1;
		load_firmware ( rtl );
	}

	rtl->hwinfo = zalloc ( sizeof ( *rtl->hwinfo ) );
	if ( ! rtl->hwinfo ) {
		rc = -ENOMEM;
		goto err;
	}
	fill_hwinfo ( rtl, rtl->hwinfo );
	if ( ( rc = net80211_register ( dev, &rtl_ops, rtl->hwinfo ) ) != 0 )
		goto err_hw;
	return 0;

 err_hw:
	free ( rtl->hwinfo );
 err:
	if ( rtl->powered )
		chip->power_off ( rtl );
	free ( rtl->chip_priv );
	net80211_free ( dev );
	return rc;
}

static void rtl_remove ( struct pci_device *pci ) {
	struct net80211_device *dev = pci_get_drvdata ( pci );
	struct rtl_dev *rtl = dev->priv;

	if ( rtl->powered )
		rtl->chip->power_off ( rtl );
	net80211_unregister ( dev );
	free ( rtl->hwinfo );
	free ( rtl->chip_priv );
	net80211_free ( dev );
}

/* The chips by PCI ID (the last field: their place in chips[]). Linux
   lists more IDs per chip; they come with each chip. */
static struct pci_device_id rtl_ids[] = {
	PCI_ROM ( 0x10ec, 0xb723, "RTL8723BE", "Realtek RTL8723BE", 0 ),
};

struct pci_driver rtlwifi_driver __pci_driver = {
	.ids = rtl_ids,
	.id_count = ( sizeof ( rtl_ids ) / sizeof ( rtl_ids[0] ) ),
	.probe = rtl_probe,
	.remove = rtl_remove,
};
