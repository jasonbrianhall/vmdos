/* BRCMSMAC.VMD: Broadcom's 802.11n PCIe cards without firmware of their own
   for the 802.11 part ("SoftMAC"): BCM43225, BCM43224 and BCM4313, the ones
   Linux's brcmsmac drives. The driver is Linux's, unchanged
   (third_party/brcmsmac), on linux.c; this file makes it an iPXE net80211
   driver, so that the bridge ATH9K.VMD uses (modules/ath9k/vmd_ipxe.c, built
   again with this module's name) and iPXE's 802.11 stack and WPA do the
   rest. Wants brcm/bcm43xx-0.fw and brcm/bcm43xx_hdr-0.fw (linux-firmware)
   in C:\LIB\FIRMWARE.

   So far: 802.11b/g rates (up to 54 Mbps) on 2.4 GHz. Not yet: 802.11n's
   rates, the BCM43224's 5 GHz, power saving. */

FILE_LICENCE ( GPL2_ONLY );

#define ERRFILE_brcmsmac	( ERRFILE_DRIVER | 0x00f90000 )

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <ipxe/pci.h>
#include <ipxe/net80211.h>
#include <ipxe/iobuf.h>
#include <ipxe/ethernet.h>
#include "../../src/vmd.h"
#include "smac.h"

extern const struct vmd_kapi *K;
#define LOG( ... ) K->log ( "brcmsmac: " __VA_ARGS__ )

const char *const vmd_driver_firmware[] = {
	"brcm/bcm43xx-0.fw", "brcm/bcm43xx_hdr-0.fw", NULL,
};

static struct net80211_device *the_dev;
static struct net80211_hw_info hwinfo;
static unsigned long rx_nomem;

static int rate_index ( unsigned r ) {
	int i;
	for ( i = 0; i < SMAC_RATES; i++ )
		if ( smac_rates[i] == r )
			return i;
	return 0;
}

/* what the 802.11 stack has settled on */
static void wanted ( struct net80211_device *dev, struct smac_bss *b ) {
	unsigned i;

	memset ( b, 0, sizeof ( *b ) );
	b->channel = dev->channels[dev->channel].channel_nr;
	b->assoc = !! ( dev->state & NET80211_ASSOCIATED );
	memcpy ( b->bssid, dev->bssid, ETH_ALEN );
	strncpy ( b->ssid, dev->essid, sizeof ( b->ssid ) - 1 );
	b->aid = dev->aid;
	b->beacon_int = dev->tx_beacon_interval / 1024;
	b->short_slot = !! ( dev->phy_flags & NET80211_PHY_USE_SHORT_SLOT );
	for ( i = 0; i < dev->nr_rates; i++ )
		if ( dev->basic_rates & ( 1u << i ) )
			b->basic |= 1u << rate_index ( dev->rates[i] );
}

static int smac_net_open ( struct net80211_device *dev ) {
	struct smac_bss b;
	int rc;

	wanted ( dev, &b );
	rc = smac_open ( dev->netdev->ll_addr, &b );
	if ( rc == SMAC_RF_SWITCH ) {
		LOG ( "the wireless switch is off: turn it on (the laptop's switch, or its Fn key)\n" );
		return 0;			/* (smac_poll starts the radio when it's on) */
	}
	if ( rc != 0 ) {
		LOG ( "the radio didn't start (%d)\n", rc );
		return rc == -2 ? -ENOENT : -EIO;
	}
	LOG ( "radio on, channel %u\n", b.channel );
	return 0;
}

static void smac_net_close ( struct net80211_device *dev __unused ) {
	smac_close();
	LOG ( "radio off\n" );
}

/* the lowest basic rate: what everyone on the network hears */
static int lowest ( struct net80211_device *dev ) {
	unsigned i;
	int r, low = -1;

	for ( i = 0; i < dev->nr_rates; i++ ) {
		if ( ! ( dev->basic_rates & ( 1u << i ) ) )
			continue;
		r = rate_index ( dev->rates[i] );
		if ( low < 0 || smac_rates[r] < smac_rates[low] )
			low = r;
	}
	return low < 0 ? 0 : low;
}

static int is_eapol ( const uint8_t *frame, size_t len ) {
	size_t hdr = ( frame[0] & 0x80 ) ? 26 : 24;
	static const uint8_t snap[8] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x88, 0x8e };

	return len >= hdr + 8 && memcmp ( frame + hdr, snap, 8 ) == 0;
}

/* management, group and handshake frames at the lowest basic rate; the
   rest at the rate net80211's rate control picks, the lowest to fall back to */
static int smac_net_transmit ( struct net80211_device *dev, struct io_buffer *iob ) {
	const uint8_t *f = iob->data;
	int low = lowest ( dev ), rate = low, flags = 0;

	if ( ( f[0] & 0x0c ) == 0x08 && ! ( f[4] & 1 ) && ! is_eapol ( f, iob_len ( iob ) ) )
		rate = rate_index ( dev->rates[dev->rate] );
	if ( dev->phy_flags & NET80211_PHY_USE_PROTECTION )
		flags |= SMAC_TX_CTS;
	if ( dev->phy_flags & NET80211_PHY_USE_SHORT_PREAMBLE )
		flags |= SMAC_TX_SHORT;
	return smac_tx ( f, iob_len ( iob ), rate, low, flags, iob ) ? -ENOBUFS : 0;
}

void smac_tx_done ( void *cookie, int acked, int tries ) {
	net80211_tx_complete ( the_dev, cookie, tries > 1 ? tries - 1 : 0, acked ? 0 : -ETIMEDOUT );
}

void smac_rx ( const uint8_t *frame, unsigned len, int dbm, int rate ) {
	struct io_buffer *iob = alloc_iob ( len );

	if ( ! iob ) {
		rx_nomem++;
		return;
	}
	memcpy ( iob_put ( iob, len ), frame, len );
	net80211_rx ( the_dev, iob, dbm, rate );
}

#ifdef BRCMSMAC_SIM
extern void ap_poll ( void );
#else
static void ap_poll ( void ) {}
#endif

static void smac_net_poll ( struct net80211_device *dev __unused ) {
	ap_poll();
	smac_poll();
}

static void smac_net_irq ( struct net80211_device *dev __unused, int enable __unused ) {}

static int smac_net_config ( struct net80211_device *dev, int changed __unused ) {
	struct smac_bss b;

	wanted ( dev, &b );
	smac_config ( &b );
	return 0;
}

static struct net80211_device_operations smac_ops = {
	.open = smac_net_open,
	.close = smac_net_close,
	.transmit = smac_net_transmit,
	.poll = smac_net_poll,
	.irq = smac_net_irq,
	.config = smac_net_config,
};

/* DOS's address: the radio off and on with it */
void vmd_driver_set_mac ( struct net80211_device *dev, const uint8_t *mac ) {
	struct smac_bss b;

	if ( ! ( dev->netdev->state & NETDEV_OPEN ) )
		return;
	smac_close();
	wanted ( dev, &b );
	smac_open ( mac, &b );
}

int vmd_driver_status ( struct net80211_device *dev __unused, char *buf, unsigned len ) {
	int n = smac_status ( buf, len );

	if ( rx_nomem && ( unsigned ) n + 60 < len )
		n += snprintf ( buf + n, len - n, "; frames dropped for want of memory %lu", rx_nomem );
	return n;
}

static int smac_probe ( struct pci_device *pci ) {
	struct smac_pci p;
	struct net80211_device *dev;
	uint32_t v;
	int i, n, rc, dbm;

	p.bus = PCI_BUS ( pci->busdevfn );
	p.dev = PCI_SLOT ( pci->busdevfn );
	p.fn = PCI_FUNC ( pci->busdevfn );
	p.vendor = pci->vendor;
	p.device = pci->device;
	pci_read_config_dword ( pci, 0x08, &v );
	p.rev = v;
	pci_read_config_dword ( pci, 0x2c, &v );
	p.sub_vendor = v;
	p.sub_device = v >> 16;
#ifdef BRCMSMAC_SIM
	p.vendor = p.sub_vendor = 0x14e4;	/* (the pretend card, on QEMU's PCnet) */
	p.device = 0x4357;
	p.sub_device = 0x04da;
#endif

	rc = smac_attach ( &p );
	if ( rc != 0 ) {
		LOG ( "the card didn't start (%d)\n", rc );
		return -ENODEV;
	}
	for ( i = 0; vmd_driver_firmware[i]; i++ ) {
		uint32_t len;
		if ( ! K->firmware ( vmd_driver_firmware[i], &len ) )
			LOG ( "C:\\LIB\\FIRMWARE\\%s is missing: the radio won't start without it\n", vmd_driver_firmware[i] );
	}

	dev = net80211_alloc ( 0 );
	if ( ! dev ) {
		smac_detach();
		return -ENOMEM;
	}
	the_dev = dev;
	dev->netdev->dev = &pci->dev;
	pci_set_drvdata ( pci, dev );
	memcpy ( hwinfo.hwaddr, smac_mac(), ETH_ALEN );
	hwinfo.modes = NET80211_MODE_B | NET80211_MODE_G;
	hwinfo.bands = NET80211_BAND_BIT_2GHZ;
	hwinfo.signal_type = NET80211_SIGNAL_DBM;
	for ( i = 1, n = 0; i <= 13; i++ ) {
		if ( smac_channel ( i, &dbm ) != 0 )
			continue;
		hwinfo.channels[n].band = NET80211_BAND_2GHZ;
		hwinfo.channels[n].channel_nr = i;
		hwinfo.channels[n].center_freq = 2407 + 5 * i;
		hwinfo.channels[n].hw_value = i;
		hwinfo.channels[n].maxpower = dbm;
		n++;
	}
	hwinfo.nr_channels = n;
	for ( i = 0; i < SMAC_RATES; i++ )
		hwinfo.rates[NET80211_BAND_2GHZ][i] = smac_rates[i];
	hwinfo.nr_rates[NET80211_BAND_2GHZ] = SMAC_RATES;
	hwinfo.channel_change_time = 5000;
	LOG ( "MAC %s, %d channels\n", eth_ntoa ( hwinfo.hwaddr ), n );
	if ( ( rc = net80211_register ( dev, &smac_ops, &hwinfo ) ) != 0 ) {
		smac_detach();
		net80211_free ( dev );
	}
	return rc;
}

static void smac_remove ( struct pci_device *pci ) {
	struct net80211_device *dev = pci_get_drvdata ( pci );

	smac_detach();
	net80211_unregister ( dev );
	net80211_free ( dev );
}

/* (what brcms_c_chipmatch_pci takes, of the PCIe cards) */
static struct pci_device_id smac_ids[] = {
#ifdef BRCMSMAC_SIM
	PCI_ROM ( 0x1022, 0x2000, "brcmsim", "Pretend BCM43225 (on a PCnet)", 0 ),
#endif
	PCI_ROM ( 0x14e4, 0x4357, "bcm43225", "Broadcom BCM43225", 0 ),
	PCI_ROM ( 0x14e4, 0x4353, "bcm43224", "Broadcom BCM43224", 0 ),
	PCI_ROM ( 0x14e4, 0x0576, "bcm43224v", "Broadcom BCM43224", 0 ),
	PCI_ROM ( 0x14e4, 0xa8d8, "bcm43224c", "Broadcom BCM43224", 0 ),
	PCI_ROM ( 0x14e4, 0x4727, "bcm4313", "Broadcom BCM4313", 0 ),
	PCI_ROM ( 0x14e4, 0x4313, "bcm4313c", "Broadcom BCM4313", 0 ),
};

struct pci_driver brcmsmac_driver __pci_driver = {
	.ids = smac_ids,
	.id_count = ( sizeof ( smac_ids ) / sizeof ( smac_ids[0] ) ),
	.probe = smac_probe,
	.remove = smac_remove,
};
