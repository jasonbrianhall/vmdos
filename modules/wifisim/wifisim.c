/* WIFISIM.VMD: a test of ATH9K.VMD's 802.11 side without the hardware.

   A pretend wireless card on QEMU's PCnet (-device pcnet, 1022:2000) with
   two pretend access points behind it:
     "vmdos-sim"  open,       channel 6  (802.11g: no HT, no WMM)
     "vmdos-wpa"  WPA2-PSK (CCMP), channel 11, passphrase "vmdospass1",
                  802.11n and WMM: QoS data frames both ways, and a block
                  ack request after the handshake
   They send beacons, answer probes, authentication and association; the
   WPA one runs the 4-way handshake (its own PMK, PTK, MIC and key wrap,
   from iPXE's crypto, checked against the 802.11i test vectors at start)
   and then encrypts and decrypts with CCMP. Each echoes broadcast EtherType
   88B5h frames (PKTTEST.COM's) back from a peer (02:00:00:00:00:99) as
   unicast. On both channels a neighbour (02:..:ee), which nobody joins,
   sends deauthentications and unencrypted broadcast data (type 88B6h) to
   everyone: they aren't from the station's access point, and must neither
   disconnect it nor reach DOS. Everything above the card (iPXE's net80211 and WPA, vmd_ipxe.c,
   the kernel's module and network code, VMPKT) is what ATH9K.VMD runs.
   Built with `make build/modules/WIFISIM.VMD`; not on C:.

   With SIM_AP_ONLY it's only the access points, for a pretend chip to
   receive (chip_air) and send to (ap_tx): BRCMSIM.VMD (modules/brcmsim). */

FILE_LICENCE ( GPL2_OR_LATER );

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <byteswap.h>
#include <ipxe/pci.h>
#include <ipxe/iobuf.h>
#include <ipxe/net80211.h>
#include <ipxe/ieee80211.h>
#include <ipxe/sha1.h>
#include <ipxe/hmac.h>
#include <ipxe/aes.h>
#include <ipxe/wpa.h>
#include "../../src/vmd.h"

extern const struct vmd_kapi *K;
extern struct net80211_crypto ccmp_crypto;
extern int rbg_generate ( const void *additional, size_t additional_len,
			  int prediction_resist, void *data, size_t len );

#define LOG( ... ) K->log ( "wifisim: " __VA_ARGS__ )

static const u8 bcast[ETH_ALEN] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
static const u8 sim_peer[ETH_ALEN] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x99 };
static const u8 sim_sta[ETH_ALEN] = { 0x02, 0x56, 0x4d, 0x57, 0x49, 0x46 };
static const u16 sim_rates[] = { 10, 20, 55, 110, 60, 90, 120, 180, 240, 360, 480, 540 };
static const u8 snap_eapol[8] = { 0xaa, 0xaa, 0x03, 0, 0, 0, 0x88, 0x8e };

/* RSN: version 1, group CCMP, pairwise CCMP, AKM PSK, no capabilities */
static const u8 rsn_ie[22] = {
	48, 20, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4,
	1, 0, 0x00, 0x0f, 0xac, 2, 0, 0,
};

struct bss {
	const char *ssid;
	u8 bssid[ETH_ALEN];
	int channel;
	const char *passphrase;		/* 0: open */
	int ht;				/* 802.11n and WMM */
	int signal;			/* dBm */
	int deaf;			/* beacons, but never answers */
	int refuse;			/* authentication: this status code */
	int sta_qos;			/* the station asked for both: QoS data frames */
	unsigned qos_in, plain_in, reordered;
	/* the handshake with the (one) station */
	u8 pmk[32], anonce[32], gtk[16];
	struct wpa_ptk ptk;
	u64 replay;
	int state;			/* 0 none, 1 sent msg 1, 3 sent msg 3, 4 done */
	struct net80211_crypto *pairwise;	/* CCMP, after msg 4 */
	struct net80211_crypto *group;		/* CCMP with the GTK: broadcasts */
	unsigned echoed, decrypted;
};

static struct bss bsses[] = {
	{ "vmdos-sim", { 0x02, 0, 0, 0, 0, 0x01 }, 6, NULL, 0, -40 },
	{ "vmdos-wpa", { 0x02, 0, 0, 0, 0, 0x02 }, 11, "vmdospass1", 1, -40 },
	/* joining that goes wrong: nobody answers; full; two access points
	   with one name, the stronger deaf */
	{ "vmdos-deaf", { 0x02, 0, 0, 0, 0, 0x03 }, 1, NULL, 0, -85, 1 },
	{ "vmdos-full", { 0x02, 0, 0, 0, 0, 0x04 }, 1, NULL, 0, -50, 0, 17 },
	{ "vmdos-two", { 0x02, 0, 0, 0, 0, 0x05 }, 1, NULL, 0, -45, 1 },
	{ "vmdos-two", { 0x02, 0, 0, 0, 0, 0x06 }, 6, NULL, 0, -60 },
};
#define NBSS ( sizeof ( bsses ) / sizeof ( bsses[0] ) )

struct sim {
	struct net80211_hw_info hw;
	struct list_head rxq;			/* frames "on the air" for the station */
	uint32_t last_beacon;
	int channel;				/* the station's, by number */
};

static u16 sim_seq;

static struct bss * bss_of ( const u8 *addr ) {
	unsigned i;
	for ( i = 0; i < NBSS; i++ )
		if ( memcmp ( bsses[i].bssid, addr, ETH_ALEN ) == 0 )
			return &bsses[i];
	return NULL;
}

static struct io_buffer * frame ( u16 fc, const u8 *a1, const u8 *a2, const u8 *a3, size_t body ) {
	struct io_buffer *iob = alloc_iob ( IEEE80211_TYP_FRAME_HEADER_LEN + body + 128 );
	struct ieee80211_frame *hdr;
	if ( ! iob )
		return NULL;
	iob_reserve ( iob, 32 );			/* (room for CCMP's header) */
	hdr = iob_put ( iob, IEEE80211_TYP_FRAME_HEADER_LEN );
	memset ( hdr, 0, sizeof ( *hdr ) );
	hdr->fc = cpu_to_le16 ( fc );
	memcpy ( hdr->addr1, a1, ETH_ALEN );
	memcpy ( hdr->addr2, a2, ETH_ALEN );
	memcpy ( hdr->addr3, a3, ETH_ALEN );
	hdr->seq = cpu_to_le16 ( IEEE80211_MAKESEQ ( ++sim_seq, 0 ) );	/* (repeats are dropped as duplicates) */
	return iob;
}

/* a data frame from the access point: a QoS one (this TID) if the station
   does QoS */
static struct io_buffer * dframe ( struct bss *b, u16 flags, const u8 *a1, const u8 *a3, size_t body, int tid ) {
	struct io_buffer *iob = frame ( IEEE80211_TYPE_DATA | IEEE80211_STYPE_DATA | flags |
					( b->sta_qos ? IEEE80211_STYPE_QOS_DATA : 0 ), a1, b->bssid, a3, body + 2 );
	u8 *qc;
	if ( iob && b->sta_qos ) {
		qc = iob_put ( iob, 2 );
		qc[0] = tid; qc[1] = 0;
	}
	return iob;
}

static size_t data_hdrlen ( const struct ieee80211_frame *hdr ) {
	return IEEE80211_TYP_FRAME_HEADER_LEN + ( ( hdr->fc & IEEE80211_STYPE_QOS ) ? 2 : 0 );
}

static void put_ies ( struct bss *b, struct io_buffer *iob ) {
	u8 *p;
	unsigned i;
	p = iob_put ( iob, 2 + strlen ( b->ssid ) );		/* SSID */
	p[0] = IEEE80211_IE_SSID; p[1] = strlen ( b->ssid );
	memcpy ( p + 2, b->ssid, p[1] );
	p = iob_put ( iob, 2 + 8 );				/* rates (500 kb/s units, basic: 1, 2, 5.5, 11) */
	p[0] = IEEE80211_IE_RATES; p[1] = 8;
	for ( i = 0; i < 8; i++ )
		p[2 + i] = ( sim_rates[i] / 5 ) | ( i < 4 ? 0x80 : 0 );
	p = iob_put ( iob, 3 );					/* DS parameter set: the channel */
	p[0] = IEEE80211_IE_DS_PARAM; p[1] = 1; p[2] = b->channel;
	if ( b->passphrase )
		memcpy ( iob_put ( iob, sizeof ( rsn_ie ) ), rsn_ie, sizeof ( rsn_ie ) );
	if ( b->ht ) {
		p = iob_put ( iob, 2 + 26 );			/* HT capabilities: SGI 20, MCS 0-7 */
		memset ( p, 0, 2 + 26 );
		p[0] = IEEE80211_IE_HT_CAPAB; p[1] = 26;
		p[2] = 0x0c | IEEE80211_HT_CAP_SGI20;
		p[4] = 0x1b;
		p[5] = 0xff;
		p = iob_put ( iob, 2 + 22 );			/* HT operation: no protection */
		memset ( p, 0, 2 + 22 );
		p[0] = IEEE80211_IE_HT_OPER; p[1] = 22;
		p[2] = b->channel;
		p[5] = 0xff;
		p = iob_put ( iob, 2 + 24 );			/* WMM parameters (four ACs) */
		memset ( p, 0, 2 + 24 );
		p[0] = IEEE80211_IE_VENDOR; p[1] = 24;
		p[2] = 0x00; p[3] = 0x50; p[4] = 0xf2; p[5] = 2; p[6] = 1; p[7] = 1;
		for ( i = 0; i < 4; i++ ) {
			p[10 + 4 * i] = ( i << 5 ) | 3;		/* ACI, AIFSN 3 */
			p[11 + 4 * i] = 0xa4;			/* ECWmin 4, ECWmax 10 */
		}
	}
}

/* the station's association request: did it ask for HT and WMM? */
static int asks_qos ( const u8 *ie, const u8 *end ) {
	int ht = 0, wmm = 0;
	while ( ie + 2 <= end && ie + 2 + ie[1] <= end ) {
		if ( ie[0] == IEEE80211_IE_HT_CAPAB && ie[1] >= 26 && ( ie[2 + 3] & 0xff ) )
			ht = 1;
		if ( ie[0] == IEEE80211_IE_VENDOR && ie[1] >= 7 && ie[2] == 0x00 && ie[3] == 0x50 &&
		     ie[4] == 0xf2 && ie[5] == 2 && ie[6] == 0 )
			wmm = 1;
		ie += 2 + ie[1];
	}
	return ht && wmm;
}

static void air ( struct sim *s, struct io_buffer *iob ) {
	if ( iob )
		list_add_tail ( &iob->list, &s->rxq );
}

static u16 capab ( struct bss *b ) {
	return IEEE80211_CAPAB_MANAGED | ( b->passphrase ? IEEE80211_CAPAB_PRIVACY : 0 );
}

static void beacon_or_probe ( struct sim *s, struct bss *b, u16 stype, const u8 *to ) {
	struct io_buffer *iob = frame ( IEEE80211_TYPE_MGMT | stype, to, b->bssid, b->bssid, 160 );
	struct ieee80211_beacon_or_probe_resp *bp;
	if ( ! iob )
		return;
	bp = iob_put ( iob, sizeof ( *bp ) );
	bp->timestamp = cpu_to_le64 ( ( u64 ) *K->ticks * 1000 );
	bp->beacon_interval = cpu_to_le16 ( 100 );
	bp->capability = cpu_to_le16 ( capab ( b ) );
	put_ies ( b, iob );
	air ( s, iob );
}

/* ---- WPA2-PSK, the authenticator's side ---- */

static void hmac_sha1 ( const void *key, size_t keylen, const void *data, size_t len, u8 out[20] ) {
	u8 ctx[hmac_ctxsize ( &sha1_algorithm )];
	hmac_init ( &sha1_algorithm, ctx, key, keylen );
	hmac_update ( &sha1_algorithm, ctx, data, len );
	hmac_final ( &sha1_algorithm, ctx, out );
}

/* an EAPOL-Key frame from the access point to the station */
static void send_key ( struct sim *s, struct bss *b, const u8 *sta, u16 info, const void *kdata, size_t klen ) {
	struct io_buffer *r;
	u8 *e;
	struct eapol_key_pkt *k;
	size_t elen = 4 + sizeof ( *k ) + klen;
	u8 mic[20];

	r = dframe ( b, IEEE80211_FC_FROMDS, sta, b->bssid, 8 + elen, 7 );
	if ( ! r )
		return;
	memcpy ( iob_put ( r, 8 ), snap_eapol, 8 );
	e = iob_put ( r, elen );
	memset ( e, 0, elen );
	e[0] = 2;				/* 802.1X-2004 */
	e[1] = 3;				/* EAPOL-Key */
	e[2] = ( elen - 4 ) >> 8; e[3] = ( elen - 4 ) & 0xff;
	k = ( void * ) ( e + 4 );
	k->type = EAPOL_KEY_TYPE_RSN;
	k->info = htons ( info );
	k->keysize = htons ( 16 );
	k->replay = cpu_to_be64 ( ++b->replay );
	memcpy ( k->nonce, b->anonce, 32 );
	k->datalen = htons ( klen );
	if ( klen )
		memcpy ( k->data, kdata, klen );
	if ( info & EAPOL_KEY_INFO_KEY_MIC ) {
		hmac_sha1 ( b->ptk.kck, 16, e, elen, mic );
		memcpy ( k->mic, mic, 16 );
	}
	air ( s, r );
}

static void wpa_msg1 ( struct sim *s, struct bss *b, const u8 *sta ) {
	rbg_generate ( NULL, 0, 0, b->anonce, 32 );
	rbg_generate ( NULL, 0, 0, b->gtk, 16 );
	b->state = 1;
	b->pairwise = NULL;
	LOG ( "\"%s\": handshake 1/4 out\n", b->ssid );
	send_key ( s, b, sta, EAPOL_KEY_VERSION_WPA2 | EAPOL_KEY_TYPE_PTK | EAPOL_KEY_INFO_KEY_ACK, NULL, 0 );
}

/* an EAPOL-Key frame from the station (e: from its EAPOL header) */
static void wpa_rx ( struct sim *s, struct bss *b, const u8 *sta, u8 *e, size_t elen ) {
	struct eapol_key_pkt *k = ( void * ) ( e + 4 );
	u16 info;
	u8 mic[20], want[16];

	if ( elen < 4 + sizeof ( *k ) || e[1] != 3 ) {
		LOG ( "\"%s\": EAPOL type %d from the station (not a key)\n", b->ssid, e[1] );
		return;
	}
	info = ntohs ( k->info );

	if ( b->state == 1 ) {
		/* message 2: the station's nonce, so the PTK; then its MIC */
		struct { u8 mac1[6], mac2[6], n1[32], n2[32]; } __attribute__ (( packed )) d;
		u8 ptk[64];
		if ( memcmp ( b->bssid, sta, 6 ) < 0 ) {
			memcpy ( d.mac1, b->bssid, 6 ); memcpy ( d.mac2, sta, 6 );
		} else {
			memcpy ( d.mac1, sta, 6 ); memcpy ( d.mac2, b->bssid, 6 );
		}
		if ( memcmp ( b->anonce, k->nonce, 32 ) < 0 ) {
			memcpy ( d.n1, b->anonce, 32 ); memcpy ( d.n2, k->nonce, 32 );
		} else {
			memcpy ( d.n1, k->nonce, 32 ); memcpy ( d.n2, b->anonce, 32 );
		}
		prf_sha1 ( b->pmk, 32, "Pairwise key expansion", &d, sizeof ( d ), ptk, 48 );
		memcpy ( &b->ptk, ptk, 48 );
	}

	memcpy ( want, k->mic, 16 );
	memset ( k->mic, 0, 16 );
	hmac_sha1 ( b->ptk.kck, 16, e, elen, mic );
	if ( ! ( info & EAPOL_KEY_INFO_KEY_MIC ) || memcmp ( mic, want, 16 ) != 0 ) {
		LOG ( "\"%s\": handshake %d/4 from the station: BAD MIC (wrong passphrase?): deauthenticating\n",
		      b->ssid, b->state == 1 ? 2 : 4 );
		/* as routers do: away with it, reason 15 (4-way handshake timeout) */
		{
			struct io_buffer *r = frame ( IEEE80211_TYPE_MGMT | IEEE80211_STYPE_DEAUTH, sta, b->bssid, b->bssid, 2 );
			if ( r ) {
				u16 *reason = iob_put ( r, 2 );
				*reason = cpu_to_le16 ( 15 );
				air ( s, r );
			}
		}
		b->state = 0;
		return;
	}

	if ( b->state == 1 ) {
		/* message 3: our RSN IE and the group key, wrapped with the KEK */
		u8 kd[48], wrapped[56];
		LOG ( "\"%s\": handshake 2/4 in, MIC good\n", b->ssid );
		memcpy ( kd, rsn_ie, 22 );
		kd[22] = 0xdd; kd[23] = 22;			/* GTK KDE */
		kd[24] = 0x00; kd[25] = 0x0f; kd[26] = 0xac; kd[27] = 1;
		kd[28] = 1; kd[29] = 0;				/* key id 1 */
		memcpy ( kd + 30, b->gtk, 16 );
		kd[46] = 0xdd; kd[47] = 0;			/* padding */
		aes_wrap ( b->ptk.kek, kd, wrapped, 6 );
		b->state = 3;
		LOG ( "\"%s\": handshake 3/4 out\n", b->ssid );
		send_key ( s, b, sta, EAPOL_KEY_VERSION_WPA2 | EAPOL_KEY_TYPE_PTK | EAPOL_KEY_INFO_INSTALL |
			   EAPOL_KEY_INFO_KEY_ACK | EAPOL_KEY_INFO_KEY_MIC | EAPOL_KEY_INFO_SECURE |
			   EAPOL_KEY_INFO_KEY_ENC, wrapped, sizeof ( wrapped ) );
	} else if ( b->state == 3 ) {
		/* message 4: done; encrypt from now on */
		u8 rsc[8] = { 0 };
		LOG ( "\"%s\": handshake 4/4 in, MIC good: keys installed\n", b->ssid );
		b->pairwise = zalloc ( sizeof ( *b->pairwise ) + ccmp_crypto.priv_len );
		if ( b->pairwise ) {
			memcpy ( b->pairwise, &ccmp_crypto, sizeof ( ccmp_crypto ) );
			b->pairwise->priv = b->pairwise + 1;
			b->pairwise->init ( b->pairwise, &b->ptk.tk, 16, rsc );
		}
		b->group = zalloc ( sizeof ( *b->group ) + ccmp_crypto.priv_len );
		if ( b->group ) {
			memcpy ( b->group, &ccmp_crypto, sizeof ( ccmp_crypto ) );
			b->group->priv = b->group + 1;
			b->group->init ( b->group, b->gtk, 16, rsc );
		}
		b->state = 4;
		if ( b->sta_qos ) {
			/* as 802.11n access points do: offer aggregation on TID 0 */
			struct io_buffer *r = frame ( IEEE80211_TYPE_MGMT | IEEE80211_STYPE_ACTION, sta, b->bssid, b->bssid, 16 );
			if ( r ) {
				u8 *a = iob_put ( r, 9 );
				a[0] = IEEE80211_ACTION_CAT_BA; a[1] = IEEE80211_ACTION_ADDBA_REQ; a[2] = 0x2a;
				a[3] = 0x02; a[4] = 0x10;	/* immediate, TID 0, 64 frames */
				a[5] = a[6] = 0;		/* no timeout */
				a[7] = 0x10; a[8] = 0;		/* starting sequence number */
				LOG ( "\"%s\": block ack request out (TID 0, 64 frames)\n", b->ssid );
				air ( s, r );
			}
		}
	}
}

/* ---- the card ---- */

static int sim_open ( struct net80211_device *dev __unused ) { return 0; }
static void sim_close ( struct net80211_device *dev __unused ) {}
static void sim_irq ( struct net80211_device *dev __unused, int enable __unused ) {}

static int sim_config ( struct net80211_device *dev, int changed ) {
	struct sim *s = dev->priv;
	if ( changed & NET80211_CFG_CHANNEL )
		s->channel = dev->channels[dev->channel].channel_nr;
	return 0;
}

static int sim_transmit ( struct net80211_device *dev, struct io_buffer *iob ) {
	struct sim *s = dev->priv;
	struct ieee80211_frame *hdr = iob->data;
	u16 fc = le16_to_cpu ( hdr->fc );
	struct io_buffer *r, *plain = NULL;
	struct bss *b;
	unsigned i;
	static unsigned ndata;

#ifndef SIM_AP_ONLY
	/* a real card's buffers run out under load: refuse every third data
	   frame as one would (the iob stays the caller's) */
	if ( ( fc & IEEE80211_FC_TYPE ) == IEEE80211_TYPE_DATA && ( fc & IEEE80211_FC_PROTECTED ) &&
	     ++ndata % 3 == 0 )		/* (not the handshake: this AP doesn't resend) */
#ifdef SIM_OLD_ATH9K
		free_iob ( iob );	/* (what ath9k_tx did: the caller frees it too) */
#endif
		return -ENOBUFS;
#endif

	switch ( fc & ( IEEE80211_FC_TYPE | IEEE80211_FC_SUBTYPE ) ) {
	case IEEE80211_TYPE_MGMT | IEEE80211_STYPE_PROBE_REQ:
		for ( i = 0; i < NBSS; i++ )
			if ( bsses[i].channel == s->channel )
				beacon_or_probe ( s, &bsses[i], IEEE80211_STYPE_PROBE_RESP, hdr->addr2 );
		break;
	case IEEE80211_TYPE_MGMT | IEEE80211_STYPE_ACTION: {
		const u8 *a = hdr->data;
		if ( iob_len ( iob ) >= IEEE80211_TYP_FRAME_HEADER_LEN + 9 && a[0] == IEEE80211_ACTION_CAT_BA &&
		     a[1] == IEEE80211_ACTION_ADDBA_RESP )
			LOG ( "block ack answer: token %02x, status %d, TID %d, %d frames%s\n", a[2], a[3] | ( a[4] << 8 ),
			      ( a[5] >> 2 ) & 15, ( a[5] | ( a[6] << 8 ) ) >> 6, ( a[5] & 1 ) ? ", A-MSDU (unasked)" : "" );
		break; }
	case IEEE80211_TYPE_MGMT | IEEE80211_STYPE_AUTH: {
		struct ieee80211_auth *a;
		if ( ! ( b = bss_of ( hdr->addr1 ) ) || b->channel != s->channel )
			break;
		LOG ( "\"%s\": authentication request%s\n", b->ssid, b->deaf ? " (not answered)" : b->refuse ? " (refused)" : "" );
		if ( b->deaf )
			break;
		if ( ( r = frame ( IEEE80211_TYPE_MGMT | IEEE80211_STYPE_AUTH, hdr->addr2, b->bssid, b->bssid, 8 ) ) ) {
			a = iob_put ( r, sizeof ( *a ) );
			a->algorithm = 0; a->tx_seq = cpu_to_le16 ( 2 ); a->status = cpu_to_le16 ( b->refuse );
			air ( s, r );
		}
		break; }
	case IEEE80211_TYPE_MGMT | IEEE80211_STYPE_ASSOC_REQ: {
		u16 *f;
		if ( ! ( b = bss_of ( hdr->addr1 ) ) || b->channel != s->channel )
			break;
		{
			const u8 *ies = ( const u8 * ) hdr->data + 4;	/* (capability, listen interval) */
			b->sta_qos = b->ht && asks_qos ( ies, iob->tail );
		}
		LOG ( "\"%s\": association request%s\n", b->ssid,
		      b->sta_qos ? " (802.11n and WMM: QoS data frames from now on)" :
		      b->ht ? " (no 802.11n: plain data frames)" : "" );
		if ( ( r = frame ( IEEE80211_TYPE_MGMT | IEEE80211_STYPE_ASSOC_RESP, hdr->addr2, b->bssid, b->bssid, 64 ) ) ) {
			f = iob_put ( r, 6 );
			f[0] = cpu_to_le16 ( capab ( b ) );
			f[1] = 0;			/* success */
			f[2] = cpu_to_le16 ( 0xc001 );	/* AID 1 */
			put_ies ( b, r );
			air ( s, r );
		}
		if ( b->passphrase )
			wpa_msg1 ( s, b, hdr->addr2 );
		break; }
	case IEEE80211_TYPE_DATA | IEEE80211_STYPE_QOS_DATA:
	case IEEE80211_TYPE_DATA | IEEE80211_STYPE_DATA: {
		/* ToDS: addr1 the access point, addr3 where it's going; the
		   body is LLC/SNAP then the payload */
		u8 *body;
		size_t len;
		u16 proto;
		if ( ! ( b = bss_of ( hdr->addr1 ) ) || b->channel != s->channel )
			break;
		if ( fc & IEEE80211_STYPE_QOS ) {
			b->qos_in++;
			if ( ! b->sta_qos )
				LOG ( "\"%s\": a QoS data frame, never agreed to\n", b->ssid );
		} else {
			b->plain_in++;
			if ( b->sta_qos && b->plain_in == 1 )
				LOG ( "\"%s\": a plain data frame from a QoS station\n", b->ssid );
		}
		if ( fc & IEEE80211_FC_PROTECTED ) {
			if ( ! b->pairwise ) {
				LOG ( "\"%s\": encrypted frame before the keys\n", b->ssid );
				break;
			}
			plain = b->pairwise->decrypt ( b->pairwise, iob );
			if ( ! plain ) {
				LOG ( "\"%s\": frame didn't decrypt\n", b->ssid );
				break;
			}
			b->decrypted++;
			hdr = plain->data;
		}
		body = ( u8 * ) hdr + data_hdrlen ( hdr );
		len = ( plain ? iob_len ( plain ) : iob_len ( iob ) ) - data_hdrlen ( hdr );
		if ( len < 8 )
			break;
		memcpy ( &proto, body + 6, 2 );
		if ( proto == htons ( 0x888e ) ) {
			if ( b->passphrase )
				wpa_rx ( s, b, hdr->addr2, body + 8, len - 8 );
			break;
		}
		LOG ( "\"%s\": data to %02x:..:%02x, type %04x, %u bytes%s%s\n", b->ssid, hdr->addr3[0], hdr->addr3[5],
		      ntohs ( proto ), ( unsigned ) len - 8, plain ? " (was encrypted)" : "",
		      ( fc & IEEE80211_STYPE_QOS ) ? " (QoS)" : "" );
		if ( proto != htons ( 0x88B5 ) || memcmp ( hdr->addr3, bcast, ETH_ALEN ) != 0 )
			break;
		/* echo it back from the peer, as unicast (FromDS), encrypted if we're secure */
		if ( ( r = dframe ( b, IEEE80211_FC_FROMDS, hdr->addr2, sim_peer, len + 16, 0 ) ) ) {
			u8 *p = iob_put ( r, len );
			memcpy ( p, body, len );
			if ( len >= 12 )
				memcpy ( p + 8, "pong", 4 );
			if ( b->pairwise && b->sta_qos ) {
				/* two copies, the second (higher packet number, on
				   TID 5) on the air first, as aggregation and
				   priorities reorder them: both must arrive. Then the
				   first again under a new sequence number (its MIC
				   still good): a replay, which must not. */
				struct io_buffer *r2 = dframe ( b, IEEE80211_FC_FROMDS, hdr->addr2, sim_peer, len + 16, 5 );
				struct io_buffer *e1 = b->pairwise->encrypt ( b->pairwise, r ), *e2 = NULL, *e3;
				if ( r2 ) {
					memcpy ( iob_put ( r2, len ), p, len );
					e2 = b->pairwise->encrypt ( b->pairwise, r2 );
					free_iob ( r2 );
				}
				free_iob ( r );
				r = NULL;
				if ( e2 )
					air ( s, e2 );
				if ( e1 && ( e3 = alloc_iob ( iob_len ( e1 ) + 32 ) ) ) {
					struct ieee80211_frame *h3;
					iob_reserve ( e3, 16 );
					memcpy ( iob_put ( e3, iob_len ( e1 ) ), e1->data, iob_len ( e1 ) );
					h3 = e3->data;
					h3->seq = cpu_to_le16 ( IEEE80211_MAKESEQ ( ++sim_seq, 0 ) );
					air ( s, e1 );
					air ( s, e3 );
				} else if ( e1 ) {
					air ( s, e1 );
				}
				b->reordered++;
			} else if ( b->pairwise ) {
				struct io_buffer *e = b->pairwise->encrypt ( b->pairwise, r );
				free_iob ( r );
				r = e;
			}
			if ( r )
				air ( s, r );
			b->echoed++;
		}
		/* and as two packets in one frame (A-MSDU), as newer access points
		   send them: both must arrive; and a third, not for us, must not */
		if ( b->pairwise && b->sta_qos && ( r = dframe ( b, IEEE80211_FC_FROMDS, sim_sta, sim_peer, 3 * ( len + 20 ), 0 ) ) ) {
			struct io_buffer *e;
			int m;
			( ( u8 * ) r->data )[24] |= 0x80;
			for ( m = 0; m < 3; m++ ) {
				size_t whole = 14 + len;
				u8 *p = iob_put ( r, m < 2 ? ( whole + 3 ) & ~3 : whole );
				memset ( p, 0, whole );
				memcpy ( p, m == 1 ? bcast : hdr->addr2, ETH_ALEN );
				if ( m == 2 )
					p[5] ^= 0x55;
				memcpy ( p + 6, sim_peer, ETH_ALEN );
				p[12] = len >> 8; p[13] = len;
				memcpy ( p + 14, body, len );
			}
			memcpy ( ( ( struct ieee80211_frame * ) r->data )->addr1, hdr->addr2, ETH_ALEN );
			e = b->pairwise->encrypt ( b->pairwise, r );
			free_iob ( r );
			if ( e )
				air ( s, e );
		}
		/* and as a broadcast from the peer too (group key, as IPv6
		   router advertisements, ARP requests and the like come) */
		if ( ( r = dframe ( b, IEEE80211_FC_FROMDS, bcast, sim_peer, len + 16, 0 ) ) ) {
			u8 *p = iob_put ( r, len );
			memcpy ( p, body, len );
			if ( len >= 12 )
				memcpy ( p + 8, "bcst", 4 );
			if ( b->group ) {
				struct io_buffer *e = b->group->encrypt ( b->group, r );
				free_iob ( r );
				r = e;
			}
			air ( s, r );
		}
		break; }
	}
	if ( plain )
		free_iob ( plain );
#ifndef SIM_AP_ONLY
	net80211_tx_complete ( dev, iob, 0, 0 );
#endif
	return 0;
}

/* the neighbour: another access point on the same channel, sending its own
   stations away and broadcasting in the clear */
static void neighbour ( struct sim *s ) {
	static const u8 other[ETH_ALEN] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0xee };
	struct io_buffer *iob = frame ( IEEE80211_TYPE_MGMT | IEEE80211_STYPE_DEAUTH, bcast, other, other, 2 );
	u8 *p;

	if ( iob ) {
		p = iob_put ( iob, 2 );
		p[0] = 3; p[1] = 0;			/* reason: it's leaving */
		air ( s, iob );
	}
	iob = frame ( IEEE80211_TYPE_DATA | IEEE80211_STYPE_DATA | IEEE80211_FC_FROMDS, bcast, other, other, 8 + 46 );
	if ( iob ) {
		p = iob_put ( iob, 8 + 46 );
		memcpy ( p, snap_eapol, 6 );
		p[6] = 0x88; p[7] = 0xb6;
		memset ( p + 8, 0xee, 46 );
		air ( s, iob );
	}
}

#ifdef SIM_AP_ONLY
extern void chip_air ( const u8 *f, unsigned len, int dbm );
extern int sim_channel ( void );
#endif

static void sim_poll ( struct net80211_device *dev ) {
	struct sim *s = dev->priv;
	struct io_buffer *iob, *tmp;
	unsigned i;

	if ( *K->ticks - s->last_beacon >= 100 ) {
		s->last_beacon = *K->ticks;
		for ( i = 0; i < NBSS; i++ )
			if ( bsses[i].channel == s->channel )
				beacon_or_probe ( s, &bsses[i], IEEE80211_STYPE_BEACON, bcast );
		if ( s->channel == 6 || s->channel == 11 )
			neighbour ( s );
	}
	list_for_each_entry_safe ( iob, tmp, &s->rxq, list ) {
		list_del ( &iob->list );
		{
			struct bss *b = bss_of ( ( ( struct ieee80211_frame * ) iob->data )->addr2 );
#ifdef SIM_AP_ONLY
			chip_air ( iob->data, iob_len ( iob ), b ? b->signal : -40 );
			free_iob ( iob );
#else
			net80211_rx ( dev, iob, b ? b->signal : -40, 540 );
#endif
		}
	}
}

#ifndef SIM_AP_ONLY
void vmd_driver_join_failed ( struct net80211_device *dev __unused, unsigned n, int no_answer ) {
	LOG ( "join failed, time %u: %s\n", n, no_answer ? "no answer" : "otherwise" );
}

static struct net80211_device_operations sim_ops = {
	.open = sim_open, .close = sim_close, .transmit = sim_transmit,
	.poll = sim_poll, .irq = sim_irq, .config = sim_config,
};

/* CCMP vectors made by Python's cryptography (AES-CCM) with the AAD and
   nonce built from IEEE 802.11-2016 12.5.3, apart from iPXE: a plain data
   frame (PN 1) and a QoS one on TID 5 (PN 2), both with Retry set and the
   QoS one with EOSP set, which the AAD masks */
static const u8 ccmpv_key[16] = {0x40,0x41,0x42,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x4b,0x4c,0x4d,0x4e,0x4f};
static const u8 ccmpv_plain[25] = {0xaa,0xaa,0x03,0x00,0x00,0x00,0x88,0xb5,0x76,0x6d,0x64,0x6f,0x73,0x20,0x43,0x43,0x4d,0x50,0x20,0x76,0x65,0x63,0x74,0x6f,0x72};
static const u8 ccmpv_hdr1[24] = {0x08,0x49,0x00,0x00,0x02,0x00,0x00,0x00,0x00,0x02,0x02,0x56,0x4d,0x57,0x49,0x46,0xff,0xff,0xff,0xff,0xff,0xff,0x30,0x12};
static const u8 ccmpv_enc1[65] = {0x08,0x49,0x00,0x00,0x02,0x00,0x00,0x00,0x00,0x02,0x02,0x56,0x4d,0x57,0x49,0x46,0xff,0xff,0xff,0xff,0xff,0xff,0x30,0x12,0x01,0x00,0x00,0x20,0x00,0x00,0x00,0x00,0x37,0x35,0x0c,0xec,0x25,0xdc,0xa7,0xbe,0x81,0x08,0x0f,0xc3,0xb8,0xb1,0x63,0x1f,0xae,0x8f,0x16,0x77,0x62,0x9e,0x2f,0xd4,0x97,0x02,0xfc,0x77,0x36,0x2c,0x8a,0x57,0x9a};
static const u8 ccmpv_hdr2[26] = {0x88,0x49,0x00,0x00,0x02,0x00,0x00,0x00,0x00,0x02,0x02,0x56,0x4d,0x57,0x49,0x46,0xff,0xff,0xff,0xff,0xff,0xff,0x40,0x12,0x15,0x00};
static const u8 ccmpv_enc2[67] = {0x88,0x49,0x00,0x00,0x02,0x00,0x00,0x00,0x00,0x02,0x02,0x56,0x4d,0x57,0x49,0x46,0xff,0xff,0xff,0xff,0xff,0xff,0x40,0x12,0x15,0x00,0x02,0x00,0x00,0x20,0x00,0x00,0x00,0x00,0x54,0xc5,0xe3,0x53,0x16,0xdf,0x79,0x16,0xb4,0x83,0x67,0x39,0x45,0xda,0xea,0x9e,0x43,0xeb,0x63,0xb8,0xc1,0xd0,0xcb,0xbf,0xe8,0x47,0xa7,0xad,0x11,0x9b,0x90,0x5d,0xa1};

static int ccmp_check ( struct net80211_crypto *c, const u8 *hdr, size_t hl, const u8 *want, size_t wl ) {
	struct io_buffer *iob = alloc_iob ( 128 ), *e;
	int ok;
	if ( ! iob )
		return 0;
	memcpy ( iob_put ( iob, hl ), hdr, hl );
	memcpy ( iob_put ( iob, sizeof ( ccmpv_plain ) ), ccmpv_plain, sizeof ( ccmpv_plain ) );
	e = c->encrypt ( c, iob );
	ok = e && iob_len ( e ) == wl && memcmp ( e->data, want, wl ) == 0;
	free_iob ( iob );
	free_iob ( e );
	return ok;
}

static int ccmp_open ( struct net80211_crypto *c, const u8 *enc, size_t el, size_t hl ) {
	struct io_buffer *iob = alloc_iob ( 128 ), *d;
	int ok;
	if ( ! iob )
		return 0;
	memcpy ( iob_put ( iob, el ), enc, el );
	d = c->decrypt ( c, iob );
	ok = d && iob_len ( d ) == hl + sizeof ( ccmpv_plain ) &&
	     memcmp ( ( u8 * ) d->data + hl, ccmpv_plain, sizeof ( ccmpv_plain ) ) == 0;
	free_iob ( iob );
	free_iob ( d );
	return ok;
}

/* the 802.11i test vectors (IEEE 802.11-2016 J.3, J.4) for iPXE's PRF and PBKDF2 */
static void self_test ( void ) {
	static const u8 psk_want[32] = {
		0xf4, 0x2c, 0x6f, 0xc5, 0x2d, 0xf0, 0xeb, 0xef, 0x9e, 0xbb, 0x4b, 0x90, 0xb3, 0x8a, 0x5f, 0x90,
		0x2e, 0x83, 0xfe, 0x1b, 0x13, 0x5a, 0x70, 0xe2, 0x3a, 0xed, 0x76, 0x2e, 0x97, 0x10, 0xa1, 0x2e,
	};
	static const u8 prf_want[16] = {		/* PRF-512 test 1: the first 16 bytes */
		0xbc, 0xd4, 0xc6, 0x50, 0xb3, 0x0b, 0x96, 0x84, 0x95, 0x18, 0x29, 0xe0, 0xd7, 0x5f, 0x9d, 0x54,
	};
	u8 key[20], out[64];

	pbkdf2_sha1 ( "password", 8, "IEEE", 4, 4096, out, 32 );
	LOG ( "PBKDF2 (802.11i vector): %s\n", memcmp ( out, psk_want, 32 ) ? "WRONG" : "ok" );
	memset ( key, 0x0b, 20 );
	prf_sha1 ( key, 20, "prefix", "Hi There", 8, out, 64 );
	LOG ( "PRF-512 (802.11i vector): %s\n", memcmp ( out, prf_want, 16 ) ? "WRONG" : "ok" );
	{
		struct net80211_crypto *tx = zalloc ( 2 * ( sizeof ( *tx ) + ccmp_crypto.priv_len ) ), *rx;
		if ( tx ) {
			rx = ( void * ) ( ( u8 * ) ( tx + 1 ) + ccmp_crypto.priv_len );
			memcpy ( tx, &ccmp_crypto, sizeof ( *tx ) );
			memcpy ( rx, &ccmp_crypto, sizeof ( *rx ) );
			tx->priv = tx + 1;
			rx->priv = rx + 1;
			tx->init ( tx, ccmpv_key, 16, NULL );
			rx->init ( rx, ccmpv_key, 16, NULL );
			LOG ( "CCMP plain frame (vector): %s\n",
			      ccmp_check ( tx, ccmpv_hdr1, sizeof ( ccmpv_hdr1 ), ccmpv_enc1, sizeof ( ccmpv_enc1 ) ) ? "ok" : "WRONG" );
			LOG ( "CCMP QoS frame, TID 5 (vector): %s\n",
			      ccmp_check ( tx, ccmpv_hdr2, sizeof ( ccmpv_hdr2 ), ccmpv_enc2, sizeof ( ccmpv_enc2 ) ) ? "ok" : "WRONG" );
			/* PN 2 then 1 (reordered: both), then 1 again (a replay: refused) */
			{
				int d2 = ccmp_open ( rx, ccmpv_enc2, sizeof ( ccmpv_enc2 ), 26 );
				int d1 = ccmp_open ( rx, ccmpv_enc1, sizeof ( ccmpv_enc1 ), 24 );
				int d1again = ccmp_open ( rx, ccmpv_enc1, sizeof ( ccmpv_enc1 ), 24 );
				LOG ( "CCMP decrypt PN 2, PN 1, PN 1 again: %s, %s, %s\n", d2 ? "ok" : "WRONG",
				      d1 ? "ok" : "WRONG", d1again ? "WRONG (taken)" : "refused, ok" );
			}
			free ( tx );
		}
	}
}

static int sim_probe ( struct pci_device *pci ) {
	struct net80211_device *dev;
	struct sim *s;
	unsigned i;

	self_test();
	for ( i = 0; i < NBSS; i++ )
		if ( bsses[i].passphrase )
			pbkdf2_sha1 ( bsses[i].passphrase, strlen ( bsses[i].passphrase ),
				      bsses[i].ssid, strlen ( bsses[i].ssid ), 4096, bsses[i].pmk, 32 );

	dev = net80211_alloc ( sizeof ( *s ) );
	if ( ! dev )
		return -ENOMEM;
	s = dev->priv;
	INIT_LIST_HEAD ( &s->rxq );
	pci->priv = dev;
	memcpy ( s->hw.hwaddr, sim_sta, ETH_ALEN );
	s->hw.modes = NET80211_MODE_B | NET80211_MODE_G;
	s->hw.flags = NET80211_HW_HT;
	s->hw.bands = NET80211_BAND_BIT_2GHZ;
	s->hw.signal_type = NET80211_SIGNAL_DBM;
	s->hw.signal_max = 0;
	for ( i = 0; i < 11; i++ ) {
		s->hw.channels[i].band = NET80211_BAND_2GHZ;
		s->hw.channels[i].channel_nr = i + 1;
		s->hw.channels[i].center_freq = 2412 + 5 * i;
		s->hw.channels[i].hw_value = i;
		s->hw.channels[i].maxpower = 20;
	}
	s->hw.nr_channels = 11;
	memcpy ( s->hw.rates[NET80211_BAND_2GHZ], sim_rates, sizeof ( sim_rates ) );
	s->hw.nr_rates[NET80211_BAND_2GHZ] = 12;
	s->hw.channel_change_time = 1000;
	LOG ( "pretend card up: \"vmdos-sim\" (open, ch 6), \"vmdos-wpa\" (WPA2, ch 11, vmdospass1)\n" );
	return net80211_register ( dev, &sim_ops, &s->hw );
}

static void sim_remove ( struct pci_device *pci ) {
	net80211_unregister ( pci->priv );
}

static struct pci_device_id sim_ids[] = {
	PCI_ROM ( 0x1022, 0x2000, "wifisim", "Simulated WiFi (on a PCnet)", 0 ),
};

struct pci_driver sim_pci_driver __pci_driver = {
	.ids = sim_ids,
	.id_count = ( sizeof ( sim_ids ) / sizeof ( sim_ids[0] ) ),
	.probe = sim_probe,
	.remove = sim_remove,
};

#else /* SIM_AP_ONLY */

static struct sim the_sim;
static struct net80211_device sim_dev = { .priv = &the_sim };
static int sim_up;

static void sim_start ( void ) {
	unsigned i;

	if ( sim_up )
		return;
	sim_up = 1;
	INIT_LIST_HEAD ( &the_sim.rxq );
	for ( i = 0; i < NBSS; i++ )
		if ( bsses[i].passphrase )
			pbkdf2_sha1 ( bsses[i].passphrase, strlen ( bsses[i].passphrase ),
				      bsses[i].ssid, strlen ( bsses[i].ssid ), 4096, bsses[i].pmk, 32 );
}
void ap_poll ( void ) {
	sim_start();
	the_sim.channel = sim_channel();
	sim_poll ( &sim_dev );
}
int ap_tx ( const u8 *f, unsigned len, int channel ) {
	struct io_buffer *iob = alloc_iob ( len );
	struct bss *b;

	sim_start();
	if ( ! iob )
		return 0;
	memcpy ( iob_put ( iob, len ), f, len );
	the_sim.channel = channel;
	sim_transmit ( &sim_dev, iob );
	free_iob ( iob );
	b = bss_of ( f + 4 );
	return b && b->channel == channel;
}
#endif
