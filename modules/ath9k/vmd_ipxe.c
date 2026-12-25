/* ATH9K.VMD: Atheros 802.11n PCIe wireless (ath9k: AR5416 .. AR9485, and the
   AR9565) as a vmdos network card, with WPA/WPA2-PSK.

   The driver, the 802.11 stack and the WPA supplicant are iPXE's, compiled
   unchanged apart from the AR9565 support taken from Linux (third_party/ipxe,
   marked "vmdos:"). This file is what iPXE's core would have been around
   them: memory, timers, processes, PCI, settings, and a network device
   that hands Ethernet frames to and from vmdos (struct vmd_kapi).

   From DOS, VMWIFI.EXE does the wireless part (scans, joins: through the
   kernel's generic wifi calls, struct vmd_wifi_ops): after
     VMMOD LOAD ATH9K
   the card is in VMNIC's list with its radio off, until VMWIFI scans or
   joins. VMMOD ath9k shows the driver's own diagnostics (the chip's
   counters and registers); VMMOD ath9k active=1 scans actively (hidden
   networks). Then the packet driver (VMPKT) works on it like on a wired card.

   RTLWIFI.VMD (modules/rtlwifi) is built from this file too, around
   its own driver: VMD_NAME, VMD_DESC and the vmd_driver_* hooks below. */

FILE_LICENCE ( GPL2_OR_LATER );

#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <byteswap.h>
#include <ipxe/io.h>
#include <ipxe/malloc.h>
#include <ipxe/pci.h>
#include <ipxe/timer.h>
#include <ipxe/process.h>
#include <ipxe/retry.h>
#include <ipxe/settings.h>
#include <ipxe/netdevice.h>
#include <ipxe/iobuf.h>
#include <ipxe/if_ether.h>
#include <ipxe/ethernet.h>
#include <ipxe/net80211.h>
#include <ipxe/sha1.h>
#include <ipxe/crypto.h>
#include <ipxe/eap.h>
#include <ipxe/vlan.h>
#include <ipxe/rbg.h>
#include "../../src/vmd.h"

/* vmdlib (modules/vmdlib.c) */
extern const struct vmd_kapi *K;
extern int vmdlib_init ( const struct vmd_kapi *k, uint32_t heap_bytes );
extern void vmdlib_exit ( void );
extern void vmdlib_heap ( uint32_t *used, uint32_t *nused, uint32_t *free_, uint32_t *largest );
extern int vsnprintf ( char *buf, size_t n, const char *fmt, va_list ap );

/* The same bridge serves every iPXE-style 802.11 driver: the Makefile
   builds it once per module with its name and description (RTLWIFI.VMD:
   -DVMD_NAME='"rtlwifi"'). Without them it's ATH9K.VMD's (and WIFISIM's). */
#ifndef VMD_NAME
#define VMD_NAME "ath9k"
#endif
#ifndef VMD_DESC
#define VMD_DESC "Atheros WiFi"
#endif

#define LOG( ... ) K->log ( VMD_NAME ": " __VA_ARGS__ )

/* What a driver may add (each optional: weak, 0 when the driver has none):
   firmware it wants from C:\LIB\FIRMWARE (0-terminated list), lines for
   VMMOD's status, and taking a new MAC address. ath9k has its own names
   for the last two (vmd_ath9k_status, vmd_ath9k_set_mac). */
extern const char *const vmd_driver_firmware[] __attribute__ (( weak ));
extern int vmd_driver_status ( struct net80211_device *dev, char *buf, unsigned len ) __attribute__ (( weak ));
extern void vmd_driver_set_mac ( struct net80211_device *dev, const uint8_t *mac ) __attribute__ (( weak ));
/* VMMOD name args the bridge doesn't know: buf has them, and gets the
   answer. 0 done, 1 failed, -1 not the driver's either. */
/* joining failed for the nth time; no_answer: the access point was heard,
   but answered nothing we sent */
extern void vmd_driver_join_failed ( struct net80211_device *dev, unsigned n, int no_answer ) __attribute__ (( weak ));
extern int vmd_driver_control ( struct net80211_device *dev, char *buf, unsigned len ) __attribute__ (( weak ));

/* ---------------------------------------------------------------- the C library bits iPXE names its own way */

/* (iPXE's string.h makes memcpy() these, so they can't call memcpy()) */
void * __memcpy ( void *d, const void *s, size_t n ) {
	void *r = d;
	__asm__ __volatile__ ( "cld; rep movsb" : "+D" ( d ), "+S" ( s ), "+c" ( n ) : : "memory" );
	return r;
}
/* (a constant-length memmove forward, as QoS header handling does) */
void * __memcpy_reverse ( void *d, const void *s, size_t n ) {
	uint8_t *a = d;
	const uint8_t *b = s;
	while ( n-- )
		a[n] = b[n];
	return d;
}
void * __memmove ( void *d, const void *s, size_t n ) {
	uint8_t *a = d;
	const uint8_t *b = s;
	if ( a <= b || a >= b + n )
		return __memcpy ( d, s, n );
	while ( n-- )
		a[n] = b[n];
	return d;
}

/* iPXE's DBG() (built with ATH9K_DEBUG=1) */
void dbg_printf ( const char *fmt, ... ) {
	va_list ap;
	va_start ( ap, fmt );
	K->logv ( fmt, ap );
	va_end ( ap );
}
unsigned int assertion_failures;		/* assert() in debug builds */
char * strerror ( int errno ) {
	static char buf[24];
	snprintf ( buf, sizeof ( buf ), "error %#08x", errno );
	return buf;
}
void dbg_autocolourise ( unsigned long id __unused ) {}
void dbg_decolourise ( void ) {}
void dbg_hex_dump_da ( unsigned long dispaddr, const void *data, unsigned long len ) {
	const uint8_t *b = data;
	unsigned long i;
	for ( i = 0; i < len; i++ )
		K->log ( "%s%02x%s", ( i % 16 ) ? "" : "  ", b[i], ( i % 16 == 15 || i + 1 == len ) ? "\n" : " " );
	( void ) dispaddr;
}
void dbg_md5_da ( unsigned long dispaddr __unused, const void *data __unused, unsigned long len __unused ) {}

/* identity-mapped: virtual = physical = bus */
const unsigned long virt_offset = 0;

/* REQUIRE_OBJECT() targets */
char obj_config_net80211, obj_config_ethernet;

/* DMA-able memory: from the module's heap, which is one physically
   contiguous block from the kernel. The block's start is kept before it. */
void * malloc_phys_offset ( size_t size, size_t phys_align, size_t offset ) {
	size_t align = phys_align ? phys_align : 1;
	uint8_t *raw, *p;

	if ( align < sizeof ( void * ) )
		align = sizeof ( void * );
	raw = malloc ( size + align + offset + sizeof ( void * ) );
	if ( ! raw )
		return NULL;
	p = raw + sizeof ( void * ) + offset;
	p = ( uint8_t * ) ( ( ( ( unsigned long ) p + align - 1 ) & ~( unsigned long ) ( align - 1 ) ) - offset );
	( ( void ** ) p )[-1] = raw;
	return p;
}
void * malloc_phys ( size_t size, size_t phys_align ) {
	return malloc_phys_offset ( size, phys_align, 0 );
}
void free_phys ( void *ptr, size_t size __unused ) {
	if ( ptr )
		free ( ( ( void ** ) ptr )[-1] );
}
void zfree ( void *ptr ) { free ( ptr ); }

/* ---------------------------------------------------------------- time */

void udelay ( unsigned long usecs ) { K->udelay ( usecs ); }
void mdelay ( unsigned long msecs ) { while ( msecs-- ) K->udelay ( 1000 ); }
unsigned long currticks ( void ) {
	return ( unsigned long ) ( ( ( uint64_t ) *K->ticks * TICKS_PER_SEC ) / 1000 );
}

/* ---------------------------------------------------------------- randomness
   (WPA's nonces): SHA-1 over a counter, the TSC and what came before. Not a
   certified DRBG, but unpredictable enough for an SNonce. */

static uint8_t rng_pool[SHA1_DIGEST_SIZE];
static uint32_t rng_count;

static inline uint64_t rdtsc ( void ) {
	uint32_t lo, hi;
	__asm__ __volatile__ ( "rdtsc" : "=a" ( lo ), "=d" ( hi ) );
	return ( ( uint64_t ) hi << 32 ) | lo;
}

static void rng_stir ( const void *extra, size_t len ) {
	uint8_t ctx[SHA1_CTX_SIZE];
	uint64_t t = rdtsc();
	uint32_t ms = *K->ticks;

	digest_init ( &sha1_algorithm, ctx );
	digest_update ( &sha1_algorithm, ctx, rng_pool, sizeof ( rng_pool ) );
	digest_update ( &sha1_algorithm, ctx, &t, sizeof ( t ) );
	digest_update ( &sha1_algorithm, ctx, &ms, sizeof ( ms ) );
	digest_update ( &sha1_algorithm, ctx, &rng_count, sizeof ( rng_count ) );
	if ( extra )
		digest_update ( &sha1_algorithm, ctx, extra, len );
	digest_final ( &sha1_algorithm, ctx, rng_pool );
	rng_count++;
}

int rbg_generate ( const void *additional, size_t additional_len,
		   int prediction_resist __unused, void *data, size_t len ) {
	uint8_t *out = data;

	rng_stir ( additional, additional_len );
	while ( len ) {
		size_t n = len < sizeof ( rng_pool ) ? len : sizeof ( rng_pool );
		rng_stir ( NULL, 0 );
		memcpy ( out, rng_pool, n );
		out += n;
		len -= n;
	}
	return 0;
}

long int random ( void ) {
	uint32_t r;
	rbg_generate ( NULL, 0, 0, &r, sizeof ( r ) );
	return r & 0x7fffffff;
}

/* ---------------------------------------------------------------- processes and timers (run from the tick) */

static LIST_HEAD ( run_queue );
static LIST_HEAD ( timers );

void process_add ( struct process *process ) {
	if ( list_empty ( &process->list ) || ! process->list.next ) {
		list_add_tail ( &process->list, &run_queue );
	}
}

void process_del ( struct process *process ) {
	if ( process->list.next && ! list_empty ( &process->list ) ) {
		list_del ( &process->list );
		INIT_LIST_HEAD ( &process->list );
	}
}

/* one step of the first process (iPXE's step()) */
static int step_one ( void ) {
	struct process *process;
	struct process_descriptor *desc;
	void *object;

	if ( list_empty ( &run_queue ) )
		return 0;
	process = list_first_entry ( &run_queue, struct process, list );
	desc = process->desc;
	object = ( ( ( void * ) process ) - desc->offset );
	if ( desc->reschedule ) {
		list_del ( &process->list );
		list_add_tail ( &process->list, &run_queue );
	} else {
		process_del ( process );
	}
	desc->step ( object );
	return 1;
}

void start_timer_fixed ( struct retry_timer *timer, unsigned long timeout ) {
	if ( timer->running )
		list_del ( &timer->list );
	timer->start = currticks();
	timer->timeout = timeout;
	timer->running = 1;
	list_add ( &timer->list, &timers );
}

void stop_timer ( struct retry_timer *timer ) {
	if ( ! timer->running )
		return;
	list_del ( &timer->list );
	timer->running = 0;
}

static void timers_poll ( void ) {
	struct retry_timer *timer, *tmp;
	unsigned long now = currticks();

	list_for_each_entry_safe ( timer, tmp, &timers, list ) {
		if ( ( now - timer->start ) >= timer->timeout ) {
			unsigned long max = timer->max ? timer->max : ( 10 * TICKS_PER_SEC );
			stop_timer ( timer );
			timer->expired ( timer, timer->timeout > max );
			return;		/* the list may have changed under us */
		}
	}
}

/* ---------------------------------------------------------------- settings: what VMMOD set */

static char cfg_ssid[33], cfg_key[64];
static int cfg_active;
static int joining;			/* a network was asked for (VMWIFI's connect) */

const struct setting_type setting_type_string = { .name = "string" };
const struct setting_type setting_type_int8 = { .name = "int8" };

int fetch_string_setting ( struct settings *settings __unused,
			   const struct setting *setting, char *data, size_t len ) {
	const char *v = NULL;

	if ( strcmp ( setting->name, "ssid" ) == 0 )
		v = cfg_ssid;
	else if ( strcmp ( setting->name, "key" ) == 0 )
		v = cfg_key;
	if ( ! v || ! *v ) {
		if ( len )
			data[0] = 0;
		return -ENOENT;
	}
	if ( len ) {
		strncpy ( data, v, len - 1 );
		data[len - 1] = 0;
	}
	return strlen ( v );
}

long fetch_intz_setting ( struct settings *settings __unused, const struct setting *setting ) {
	if ( strcmp ( setting->name, "active-scan" ) == 0 )
		return cfg_active;
	return 0;
}

/* ---------------------------------------------------------------- PCI */

static void vpci_of ( struct pci_device *pci, struct vmd_pci *p ) {
	p->bus = PCI_BUS ( pci->busdevfn );
	p->dev = PCI_SLOT ( pci->busdevfn );
	p->fn = PCI_FUNC ( pci->busdevfn );
}

int pci_read_config_dword ( struct pci_device *pci, unsigned int where, uint32_t *value ) {
	struct vmd_pci p;
	vpci_of ( pci, &p );
	*value = K->pci_read ( &p, where & ~3 );
	return 0;
}
int pci_read_config_word ( struct pci_device *pci, unsigned int where, uint16_t *value ) {
	uint32_t v;
	pci_read_config_dword ( pci, where, &v );
	*value = v >> ( 8 * ( where & 2 ) );
	return 0;
}
int pci_read_config_byte ( struct pci_device *pci, unsigned int where, uint8_t *value ) {
	uint32_t v;
	pci_read_config_dword ( pci, where, &v );
	*value = v >> ( 8 * ( where & 3 ) );
	return 0;
}
int pci_write_config_dword ( struct pci_device *pci, unsigned int where, uint32_t value ) {
	struct vmd_pci p;
	vpci_of ( pci, &p );
	K->pci_write ( &p, where & ~3, value );
	return 0;
}
int pci_write_config_word ( struct pci_device *pci, unsigned int where, uint16_t value ) {
	uint32_t v;
	int sh = 8 * ( where & 2 );
	pci_read_config_dword ( pci, where, &v );
	v = ( v & ~( 0xffffu << sh ) ) | ( ( uint32_t ) value << sh );
	return pci_write_config_dword ( pci, where, v );
}
int pci_write_config_byte ( struct pci_device *pci, unsigned int where, uint8_t value ) {
	uint32_t v;
	int sh = 8 * ( where & 3 );
	pci_read_config_dword ( pci, where, &v );
	v = ( v & ~( 0xffu << sh ) ) | ( ( uint32_t ) value << sh );
	return pci_write_config_dword ( pci, where, v );
}

void adjust_pci_device ( struct pci_device *pci ) {
	uint16_t cmd;
	pci_read_config_word ( pci, PCI_COMMAND, &cmd );
	cmd |= PCI_COMMAND_MASTER | PCI_COMMAND_MEM;
	pci_write_config_word ( pci, PCI_COMMAND, cmd );
}

/* The size of a memory BAR (reg: PCI_BASE_ADDRESS_n), by the usual sizing
   (all ones written, the mask read back), with decoding off meanwhile. */
static uint32_t bar_size ( struct vmd_pci *p, unsigned int reg ) {
	uint32_t cmd = K->pci_read ( p, PCI_COMMAND );
	uint32_t bar = K->pci_read ( p, reg );
	uint32_t mask;

	K->pci_write ( p, PCI_COMMAND, cmd & ~( uint32_t ) ( PCI_COMMAND_MEM | PCI_COMMAND_IO ) );
	K->pci_write ( p, reg, 0xffffffff );
	mask = K->pci_read ( p, reg ) & ~0xfu;
	K->pci_write ( p, reg, bar );
	K->pci_write ( p, PCI_COMMAND, cmd );
	return mask ? ( ~mask + 1 ) : 0;
}

/* A BAR's bus address (memory below 4 GiB, or I/O ports) */
unsigned long pci_bar_start ( struct pci_device *pci, unsigned int reg ) {
	struct vmd_pci p;
	uint32_t bar;

	vpci_of ( pci, &p );
	bar = K->pci_read ( &p, reg );
	if ( bar & PCI_BASE_ADDRESS_SPACE_IO )
		return bar & ~PCI_BASE_ADDRESS_IO_MASK;
	if ( ( bar & PCI_BASE_ADDRESS_MEM_TYPE_MASK ) == PCI_BASE_ADDRESS_MEM_TYPE_64 &&
	     K->pci_read ( &p, reg + 4 ) )
		return 0;			/* (above 4 GiB: out of reach) */
	return bar & ~PCI_BASE_ADDRESS_MEM_MASK;
}
unsigned long pci_bar_size ( struct pci_device *pci, unsigned int reg ) {
	struct vmd_pci p;
	vpci_of ( pci, &p );
	return bar_size ( &p, reg );
}

/* Which BAR starts at bus_addr (BAR 0 when none does, as before) */
static int bar_of ( struct vmd_pci *p, unsigned long bus_addr ) {
	int i;
	for ( i = 0; i < 6; i++ ) {
		uint32_t bar = K->pci_read ( p, PCI_BASE_ADDRESS ( i ) );
		if ( ! ( bar & PCI_BASE_ADDRESS_SPACE_IO ) && bus_addr &&
		     ( bar & ~PCI_BASE_ADDRESS_MEM_MASK ) == bus_addr )
			return i;
		if ( ( bar & ( PCI_BASE_ADDRESS_SPACE_IO | PCI_BASE_ADDRESS_MEM_TYPE_MASK ) ) ==
		     PCI_BASE_ADDRESS_MEM_TYPE_64 )
			i++;			/* (its upper half) */
	}
	return 0;
}

/* iPXE's ath9k asks for 64 KiB, but the AR9003 family's registers go past
   that (0x16000.., 0x18000..): iPXE gets away with it as all memory is
   mapped under the BIOS. Here only what's mapped is there, so all of it.
   (ath9k passes BAR 0's address; the Realtek chips' registers are in BAR 2.) */
void * pci_ioremap ( struct pci_device *pci, unsigned long bus_addr, size_t len ) {
	struct vmd_pci p;
	uint32_t size;
	int bar;

	vpci_of ( pci, &p );
	bar = bar_of ( &p, bus_addr );
	size = bar_size ( &p, PCI_BASE_ADDRESS ( bar ) );
	if ( size > len && size <= ( 16u << 20 ) )
		len = size;
	LOG ( "registers: BAR %d, %u KB mapped\n", bar, ( unsigned ) ( len >> 10 ) );
	return ( void * ) K->map_bar ( &p, bar, len );
}

/* ---------------------------------------------------------------- what we don't have */

int eap_rx ( struct eap_supplicant *supplicant __unused, const void *data __unused, size_t len __unused ) {
	return -ENOTSUP;			/* 802.1X (WPA-Enterprise): not here */
}
unsigned int vlan_tci ( struct net_device *netdev __unused ) { return 0; }

/* ---------------------------------------------------------------- network devices */

static int null_open ( struct net_device *netdev __unused ) { return -ENODEV; }
static void null_close ( struct net_device *netdev __unused ) {}
static int null_transmit ( struct net_device *netdev __unused, struct io_buffer *iobuf __unused ) { return -ENODEV; }
static void null_poll ( struct net_device *netdev __unused ) {}
static void null_irq ( struct net_device *netdev __unused, int enable __unused ) {}
struct net_device_operations null_netdev_operations = {
	.open = null_open, .close = null_close, .transmit = null_transmit,
	.poll = null_poll, .irq = null_irq,
};

/* the net drivers (EAPOL) each get a private area after the device's */
static size_t drivers_priv_len ( void ) {
	struct net_driver *driver;
	size_t len = 0;
	for_each_table_entry ( driver, NET_DRIVERS )
		len += ( driver->priv_len + 15 ) & ~15u;
	return len;
}

/* (Compared as plain addresses, hidden from the optimiser: the table's
   entries are reached through its zero-length start marker, and GCC takes
   pointers from different objects never to be equal. Inlined into
   register_netdev, d == driver folded to false: EAPOL got no private
   area, and WPA's handshake was refused.) */
void * netdev_priv ( struct net_device *netdev, struct net_driver *driver ) {
	struct net_driver *d;
	uint8_t *p = ( uint8_t * ) netdev->configs;	/* (configs[0]: the end of the struct) */
	unsigned long want = ( unsigned long ) driver;

	__asm__ ( "" : "+r" ( want ) );
	for_each_table_entry ( d, NET_DRIVERS ) {
		unsigned long here = ( unsigned long ) d;
		__asm__ ( "" : "+r" ( here ) );
		if ( here == want )
			return p;
		p += ( d->priv_len + 15 ) & ~15u;
	}
	return NULL;
}

struct net_device * alloc_netdev ( size_t priv_len ) {
	struct net_device *netdev;
	size_t drv = drivers_priv_len();

	netdev = zalloc ( sizeof ( *netdev ) + drv + priv_len + 16 );
	if ( ! netdev )
		return NULL;
	ref_init ( &netdev->refcnt, NULL );
	INIT_LIST_HEAD ( &netdev->list );
	INIT_LIST_HEAD ( &netdev->open_list );
	INIT_LIST_HEAD ( &netdev->tx_queue );
	INIT_LIST_HEAD ( &netdev->tx_deferred );
	INIT_LIST_HEAD ( &netdev->rx_queue );
	netdev->link_rc = -EINPROGRESS;
	netdev->op = &null_netdev_operations;
	netdev->priv = ( ( uint8_t * ) netdev->configs ) + drv;
	return netdev;
}

static struct net_device *the_netdev;		/* the last one registered (one card per probe) */

int register_netdev ( struct net_device *netdev ) {
	struct ll_protocol *ll = netdev->ll_protocol;
	struct net_driver *driver;

	snprintf ( netdev->name, sizeof ( netdev->name ), "wlan0" );
	if ( ll->init_addr )
		ll->init_addr ( netdev->hw_addr, netdev->ll_addr );
	else
		memcpy ( netdev->ll_addr, netdev->hw_addr, ll->ll_addr_len );
	for_each_table_entry ( driver, NET_DRIVERS ) {
		void *priv = netdev_priv ( netdev, driver );
		if ( driver->probe && priv )
			driver->probe ( netdev, priv );
		else if ( driver->probe )
			LOG ( "no private area for %s\n", driver->name );
	}
	the_netdev = netdev;
	return 0;
}

void unregister_netdev ( struct net_device *netdev ) {
	if ( the_netdev == netdev )
		the_netdev = NULL;
}

static void note_failure ( struct net_device *netdev, int rc );

void netdev_link_err ( struct net_device *netdev, int rc ) {
	note_failure ( netdev, rc );
	if ( netdev->link_rc != rc && ( rc == 0 || netdev->link_rc == 0 ) )
		LOG ( "link %s (%d)\n", rc == 0 ? "up" : "down", rc );
	netdev->link_rc = rc;
}
void netdev_link_down ( struct net_device *netdev ) {
	netdev_link_err ( netdev, -ENOTCONN );
}

int netdev_tx ( struct net_device *netdev, struct io_buffer *iobuf ) {
	int rc;
	list_add_tail ( &iobuf->list, &netdev->tx_queue );
	if ( ! ( netdev->state & NETDEV_OPEN ) ) {
		rc = -ENETUNREACH;
		goto err;
	}
	if ( ( rc = netdev->op->transmit ( netdev, iobuf ) ) != 0 )
		goto err;
	return 0;
 err:
	netdev_tx_complete_err ( netdev, iobuf, rc );
	return rc;
}

void netdev_tx_complete_err ( struct net_device *netdev __unused, struct io_buffer *iobuf, int rc __unused ) {
	list_del ( &iobuf->list );
	free_iob ( iobuf );
}

void netdev_rx_err ( struct net_device *netdev __unused, struct io_buffer *iobuf, int rc __unused ) {
	free_iob ( iobuf );
}

int net_tx ( struct io_buffer *iobuf, struct net_device *netdev,
	     struct net_protocol *net_protocol, const void *ll_dest, const void *ll_source ) {
	int rc;
	if ( ( rc = netdev->ll_protocol->push ( netdev, iobuf, ll_dest, ll_source,
						 net_protocol->net_proto ) ) != 0 ) {
		free_iob ( iobuf );
		return rc;
	}
	return netdev_tx ( netdev, iobuf );
}

static void progress_eapol ( void );

/* the vmdos card the netdev is (set at start) */
static struct vmd_card *the_card;
static uint8_t rxframe[ETH_HLEN + 2304];

/* a frame in from net80211 (an 802.11 data frame): EAPOL to the
   supplicant, the rest to DOS as Ethernet II */
unsigned long rx_full;			/* frames lost: DOS's receive queue was full */

void netdev_rx ( struct net_device *netdev, struct io_buffer *iobuf ) {
	const void *dest, *src;
	uint16_t proto;
	unsigned int flags = 0;
	struct net_protocol *np;
	size_t len;

	if ( netdev->ll_protocol->pull ( netdev, iobuf, &dest, &src, &proto, &flags ) != 0 ) {
		free_iob ( iobuf );
		return;
	}
	if ( proto == htons ( ETH_P_EAPOL ) ) {
		progress_eapol();		/* (a handshake message: we were associated) */
		for_each_table_entry ( np, NET_PROTOCOLS ) {
			if ( np->net_proto == proto ) {
				np->rx ( iobuf, netdev, dest, src, flags );
				return;
			}
		}
		free_iob ( iobuf );
		return;
	}
	len = iob_len ( iobuf );
	if ( the_card && len + ETH_HLEN <= sizeof ( rxframe ) && ! K->rx_room ( the_card ) )
		rx_full++;			/* (DOS's queue full: the frame is lost) */
	else if ( the_card && len + ETH_HLEN <= sizeof ( rxframe ) ) {
		memcpy ( rxframe, dest, ETH_ALEN );
		memcpy ( rxframe + ETH_ALEN, src, ETH_ALEN );
		memcpy ( rxframe + 2 * ETH_ALEN, &proto, 2 );
		memcpy ( rxframe + ETH_HLEN, iobuf->data, len );
		K->rx ( the_card, rxframe, len + ETH_HLEN );
	}
	free_iob ( iobuf );
}

/* ---------------------------------------------------------------- the vmdos card */

static void scan_step ( struct net80211_device *dev );
static void note_progress ( struct net80211_device *dev );

/* net80211 keeps management frames (beacons, every network's, ten a second
   each) for a probe to read while dev->keep_mgmt is on: should it be left on,
   they'd fill the heap. A probe reads only the latest: cap them, and with no
   probe running, turn keeping off. */
#ifndef MAX_MGMT_QUEUED
#define MAX_MGMT_QUEUED 64
#endif
static unsigned mgmt_trimmed, mgmt_unstuck;
unsigned long vmd_left;			/* (net80211: deauthentications and disassociations) */
unsigned vmd_left_reason, vmd_left_deauth;
unsigned long vmd_foreign;		/* (net80211: frames from other access points, ignored) */
static unsigned long link_ups, link_downs;
static int link_was;
static struct net80211_probe_ctx *scan_ctx;

static int probing ( struct net80211_device *dev ) {
	return scan_ctx ||
	       ( ( dev->state & NET80211_WORKING ) && ! ( dev->state & NET80211_PROBED ) &&
		 dev->ctx.probe );
}

static void trim_mgmt ( struct net80211_device *dev ) {
	struct io_buffer *iob;
	unsigned n = 0;

	if ( ! dev )
		return;
	if ( dev->keep_mgmt && ! probing ( dev ) ) {
		if ( mgmt_unstuck++ == 0 )
			LOG ( "keeping management frames with no scan running: stopped\n" );
		net80211_keep_mgmt ( dev, 0 );
	}
	list_for_each_entry ( iob, &dev->mgmt_queue, list )
		n++;
	if ( ! dev->keep_mgmt )
		n += MAX_MGMT_QUEUED;		/* (all of them) */
	while ( n-- > MAX_MGMT_QUEUED && ( iob = net80211_mgmt_dequeue ( dev, NULL ) ) ) {
		free_iob ( iob );		/* (and its signal record) */
		mgmt_trimmed++;
	}
}
static void run ( struct net_device *netdev ) {
	struct net80211_device *dev = net80211_get ( netdev );
	int i;
	if ( netdev->state & NETDEV_OPEN )
		netdev->op->poll ( netdev );
	note_progress ( dev );			/* (after each step: a try can pass and fail within a tick) */
	trim_mgmt ( dev );
	if ( !! netdev_link_ok ( netdev ) != link_was ) {
		link_was = !! netdev_link_ok ( netdev );
		if ( link_was )
			link_ups++;
		else
			link_downs++;
	}
	scan_step ( dev );
	timers_poll();
	for ( i = 0; i < 8 && step_one(); i++ )
		note_progress ( dev );
}

static int a_match ( uint32_t id, uint32_t sub __unused ) {
	struct pci_driver *driver;
	unsigned int i;

	for_each_table_entry ( driver, PCI_DRIVERS )
		for ( i = 0; i < driver->id_count; i++ )
			if ( driver->ids[i].vendor == ( id & 0xffff ) &&
			     driver->ids[i].device == ( id >> 16 ) )
				return 1;
	return 0;
}

static int a_start ( struct vmd_card *c ) {
	struct pci_driver *driver;
	struct pci_device *pci;
	struct net_device *netdev;
	unsigned int i;
	int rc;

	if ( the_card ) {
		LOG ( "one card at a time\n" );
		return 0;
	}
	pci = zalloc ( sizeof ( *pci ) );
	if ( ! pci )
		return 0;
	pci->busdevfn = ( c->pci.bus << 8 ) | ( c->pci.dev << 3 ) | c->pci.fn;
	pci->vendor = c->vendor;
	pci->device = c->device;
	pci->membase = K->pci_read ( &c->pci, PCI_BASE_ADDRESS_0 ) & ~0xfUL;
	pci->class = K->pci_read ( &c->pci, 0x08 ) >> 8;
	pci->irq = K->pci_read ( &c->pci, 0x3c ) & 0xff;
	K->pci_d0 ( &c->pci );

	for_each_table_entry ( driver, PCI_DRIVERS ) {
		for ( i = 0; i < driver->id_count; i++ ) {
			if ( driver->ids[i].vendor != c->vendor || driver->ids[i].device != c->device )
				continue;
			pci->driver = driver;
			pci->id = &driver->ids[i];
			LOG ( "%s (%04x:%04x) at %02x:%02x.%d, registers at %08lx\n", pci->id->name,
			      c->vendor, c->device, c->pci.bus, c->pci.dev, c->pci.fn, pci->membase );
			the_netdev = NULL;
			if ( ( rc = driver->probe ( pci ) ) != 0 ) {
				LOG ( "the chip didn't start (%d)\n", rc );
				return 0;
			}
			goto probed;
		}
	}
	return 0;
 probed:
	netdev = the_netdev;
	if ( ! netdev ) {
		LOG ( "no network device\n" );
		return 0;
	}
	the_card = c;
	c->priv = netdev;
	memcpy ( c->mac, netdev->ll_addr, ETH_ALEN );
	snprintf ( c->name, sizeof ( c->name ), "WiFi %s", pci->id->name );

	/* the radio stays off until VMWIFI scans or joins */
	LOG ( "ready: VMWIFI joins a network\n" );
	return 1;
}

static int a_link ( struct vmd_card *c ) {
	struct net_device *netdev = c->priv;
	return netdev && netdev_link_ok ( netdev );
}

/* The address DOS uses: when it already had another card's (VMNIC switched),
   the card takes that one and joins again with it, so frames to DOS's
   address (ARP replies, ping, DNS) reach it. */
extern void vmd_ath9k_set_mac ( struct net80211_device *dev, const uint8_t *mac ) __attribute__ (( weak ));

static void a_set_mac ( struct vmd_card *c, const uint8_t *a ) {
	struct net_device *netdev = c->priv;
	struct net80211_device *dev;

	if ( ! netdev || memcmp ( netdev->ll_addr, a, ETH_ALEN ) == 0 )
		return;
	dev = net80211_get ( netdev );
	LOG ( "taking address %s (DOS's) and joining again\n", eth_ntoa ( a ) );
	memcpy ( netdev->ll_addr, a, ETH_ALEN );
	memcpy ( c->mac, a, ETH_ALEN );
	if ( vmd_ath9k_set_mac )
		vmd_ath9k_set_mac ( dev, a );
	if ( vmd_driver_set_mac )
		vmd_driver_set_mac ( dev, a );
	if ( dev && joining )
		net80211_autoassociate ( dev );
}

static void a_poll ( struct vmd_card *c ) {
	if ( c->priv )
		run ( c->priv );
}

static void a_tick ( struct vmd_card *c ) {
	if ( c->priv )
		run ( c->priv );
}

static int a_send ( struct vmd_card *c, const uint8_t *f, unsigned len ) {
	struct net_device *netdev = c->priv;
	struct io_buffer *iobuf;
	uint16_t proto;

	if ( ! netdev || len < ETH_HLEN || ! netdev_link_ok ( netdev ) )
		return 0;
	iobuf = alloc_iob ( MAX_LL_HEADER_LEN + len );
	if ( ! iobuf )
		return 0;
	iob_reserve ( iobuf, MAX_LL_HEADER_LEN );
	memcpy ( iob_put ( iobuf, len - ETH_HLEN ), f + ETH_HLEN, len - ETH_HLEN );
	memcpy ( &proto, f + 2 * ETH_ALEN, 2 );
	/* the source is always ours: an access point takes only its stations' frames */
	if ( netdev->ll_protocol->push ( netdev, iobuf, f, netdev->ll_addr, proto ) != 0 ) {
		free_iob ( iobuf );
		return 0;
	}
	return netdev_tx ( netdev, iobuf ) == 0;
}

/* ---------------------------------------------------------------- wireless: vmd_wifi_ops (VMWIFI)

   The card joins only the network it's asked for (connect): until then,
   and after disconnect, the association process stays stopped. Scans run
   from the tick (a DOS call can't wait: time doesn't pass inside it), with
   association paused meanwhile and restarted after if it was joining. */

static int scan_ctx_requested;	/* VMMOD's scan: started by it */			/* a network was asked for */
static unsigned progress;		/* how far this try got (NET80211_PROBED ... CRYPTO_SYNCED) */
static unsigned fail_stage;		/* ... and the last failed one */
static int fail_rc;
static unsigned fails;			/* tries that failed since the join began */
static unsigned fail_refused;		/* the last one: the access point's status code (0: it didn't refuse) */
static int fail_signal;
/* (the first few tries that get no further than authentication aren't
   reported as failures: another access point or antenna may do) */
#define QUIET_FAILS 3
extern unsigned vmd_refused;		/* (net80211.c) */
extern int vmd_tried_signal;
extern u8 vmd_tried[ETH_ALEN], vmd_avoid[ETH_ALEN];

#define STAGES ( NET80211_PROBED | NET80211_AUTHENTICATED | NET80211_ASSOCIATED | NET80211_CRYPTO_SYNCED )
#define STAGE_JOINED 0x10000		/* (it was joined: a failure after is a dropped connection) */

static void note_progress ( struct net80211_device *dev ) {
	if ( dev && joining ) {
		progress |= dev->state & STAGES;
		if ( netdev_link_ok ( dev->netdev ) ) {
			progress |= STAGE_JOINED;
			fail_rc = 0;
		}
	}
}

static void progress_eapol ( void ) {
	if ( joining )
		progress |= NET80211_PROBED | NET80211_AUTHENTICATED | NET80211_ASSOCIATED;
}

/* (net80211 reports each failed try here) */
static void note_failure ( struct net_device *netdev, int rc ) {
	struct net80211_device *dev;
	if ( ! rc || ! joining || ! netdev->ll_protocol || ! ( dev = net80211_get ( netdev ) ) )
		return;
	note_progress ( dev );
	if ( rc == -ENOTCONN )
		return;			/* (link down: the reason follows, if it's a failure) */
	/* the furthest any try got since this join began: what went wrong */
	if ( ( dev->state & NET80211_WORKING ) && ! ( progress & NET80211_ASSOCIATED ) )
		return;			/* (a refusal just came in: the try ends next, and is counted then.
					   Sent away during the handshake, a wrong passphrase: net80211 goes
					   straight on to the next try, so it's counted here) */
	if ( ! ( ( progress | fail_stage ) & STAGE_JOINED ) ) {
		int no_answer = ( progress & NET80211_PROBED ) &&
				! ( progress & ( NET80211_AUTHENTICATED | NET80211_ASSOCIATED ) ) && ! vmd_refused;
		if ( progress & NET80211_PROBED ) {
			fail_refused = vmd_refused;
			fail_signal = vmd_tried_signal;
			if ( ! ( progress & NET80211_ASSOCIATED ) )
				memcpy ( vmd_avoid, vmd_tried, ETH_ALEN );
			LOG ( "try %u: access point %s, signal %d: %s%s %u\n", fails + 1, eth_ntoa ( vmd_tried ), vmd_tried_signal,
			      ( progress & NET80211_ASSOCIATED ) ? "joined it, then failed" :
			      ( progress & NET80211_AUTHENTICATED ) ? "authenticated, not associated" : "not authenticated",
			      vmd_refused ? ", refused with status" : ", no refusal: status", vmd_refused );
		}
		fails++;
		if ( vmd_driver_join_failed )
			vmd_driver_join_failed ( dev, fails, no_answer );
	}
	fail_stage |= progress;
	fail_rc = rc;
	progress = 0;
}

static int sec_of ( enum net80211_security_proto h, enum net80211_crypto_alg c ) {
	if ( h == NET80211_SECPROT_EAP )
		return VMD_WIFI_ENTERPRISE;
	if ( c == NET80211_CRYPT_CCMP )
		return VMD_WIFI_WPA2;
	if ( c == NET80211_CRYPT_TKIP )
		return VMD_WIFI_WPA;
	if ( c == NET80211_CRYPT_WEP )
		return VMD_WIFI_WEP;
	return VMD_WIFI_OPEN;
}
static const char *const sec_names[] = { "open", "WEP", "WPA", "WPA2", "Enterprise" };

/* stop the association process (iPXE's WORKING flag says it runs: left
   set, net80211_autoassociate wouldn't start it again) */
static void stop_assoc ( struct net80211_device *dev ) {
	process_del ( &dev->proc_assoc );
	/* (a probe it was in the middle of: ended, or it'd keep management
	   frames forever) */
	if ( ( dev->state & NET80211_WORKING ) && ! ( dev->state & NET80211_PROBED ) &&
	     dev->ctx.probe ) {
		net80211_free_wlan ( net80211_probe_finish_best ( dev->ctx.probe ) );
		dev->ctx.probe = NULL;
	}
	dev->state &= ~NET80211_WORKING;
}

static void radio_on ( struct net_device *netdev ) {
	struct net80211_device *dev = net80211_get ( netdev );
	if ( netdev->state & NETDEV_OPEN )
		return;
	if ( netdev->op->open ( netdev ) != 0 ) {
		LOG ( "the radio didn't start\n" );
		return;
	}
	netdev->state |= NETDEV_OPEN;
	if ( ! joining )
		stop_assoc ( dev );			/* (open starts it: nothing to join yet) */
}

/* 802.11n (VMMOD ath9k ht=0|1) and block ack (ba=0|1): on unless turned off */
static int cfg_ht = 1, cfg_ba = 1;

static void apply_ht ( struct net80211_device *dev ) {
	dev->ht_allow = cfg_ht && ( dev->hw->flags & NET80211_HW_HT );
	dev->ba_allow = cfg_ba;
}

static void start_joining ( struct net80211_device *dev ) {
	progress = fail_stage = 0;
	fail_rc = 0;
	fails = fail_refused = 0;
	memset ( vmd_avoid, 0, ETH_ALEN );
	joining = 1;
	apply_ht ( dev );
	radio_on ( dev->netdev );
	net80211_autoassociate ( dev );
	/* (leaving the network before isn't this join's failure) */
	progress = fail_stage = fails = 0;
	fail_rc = 0;
}

#define MAX_NETS 40
static struct vmd_wifi_net scan_nets[MAX_NETS];
static int scan_count = -1;		/* -1: none yet */

static void scan_finish ( struct net80211_device *dev ) {
	struct list_head *list = net80211_probe_finish_all ( scan_ctx );
	struct net80211_wlan *wlan;
	int n = 0;

	scan_ctx = NULL;
	if ( list ) {
		list_for_each_entry ( wlan, list, list ) {
			struct vmd_wifi_net *w = &scan_nets[n];
			if ( n == MAX_NETS )
				break;
			memset ( w, 0, sizeof ( *w ) );
			strncpy ( w->ssid, wlan->essid, sizeof ( w->ssid ) - 1 );
			memcpy ( w->bssid, wlan->bssid, ETH_ALEN );
			w->channel = wlan->channel;
			w->signal = wlan->signal;
			w->sigtype = dev->hw->signal_type == NET80211_SIGNAL_DBM ? VMD_WIFI_SIG_DBM :
				     dev->hw->signal_type == NET80211_SIGNAL_DB ? VMD_WIFI_SIG_DB :
				     dev->hw->signal_type == NET80211_SIGNAL_ARBITRARY ? VMD_WIFI_SIG_REL : VMD_WIFI_SIG_NONE;
			w->sigmax = dev->hw->signal_max;
			w->security = sec_of ( wlan->handshaking, wlan->crypto );
			n++;
		}
		net80211_free_wlanlist ( list );
	}
	scan_count = n;
	if ( joining )
		net80211_autoassociate ( dev );		/* back to the network it was joining */
}

static void scan_step ( struct net80211_device *dev ) {
	note_progress ( dev );
	if ( scan_ctx && net80211_probe_step ( scan_ctx ) != 0 )
		scan_finish ( dev );
}

static int w_scan_start ( struct vmd_card *c ) {
	struct net_device *netdev = c->priv;
	struct net80211_device *dev;
	if ( ! netdev )
		return 2;
	if ( scan_ctx )
		return 0;			/* (one's running: its results will do) */
	dev = net80211_get ( netdev );
	radio_on ( netdev );
	stop_assoc ( dev );			/* (it would hop channels too) */
	scan_count = -1;
	/* (the channel list: the association process makes it, but this may
	   run before any: iPXE's own iwlist does the same) */
	if ( net80211_prepare_probe ( dev, dev->hw->bands, cfg_active ) != 0 ) {
		if ( joining )
			net80211_autoassociate ( dev );
		return 2;
	}
	scan_ctx = net80211_probe_start ( dev, "", cfg_active );
	if ( ! scan_ctx ) {
		if ( joining )
			net80211_autoassociate ( dev );
		return 2;
	}
	return 0;
}

static int w_scan_results ( struct vmd_card *c, struct vmd_wifi_net *n, int max ) {
	int i;
	if ( scan_ctx )
		return -VMD_CTL_PENDING;
	if ( scan_count < 0 )
		return 0;
	for ( i = 0; i < scan_count && i < max; i++ )
		n[i] = scan_nets[i];
	return i;
}

static int w_connect ( struct vmd_card *c, const char *ssid, const char *key ) {
	struct net_device *netdev = c->priv;
	size_t l = strlen ( key );
	if ( ! netdev || ! ssid[0] )
		return 3;
	if ( l && ( l < 8 || l > 63 ) )
		return 3;			/* (WPA passphrases: 8..63) */
	strncpy ( cfg_ssid, ssid, sizeof ( cfg_ssid ) - 1 );
	cfg_ssid[sizeof ( cfg_ssid ) - 1] = 0;
	strncpy ( cfg_key, key, sizeof ( cfg_key ) - 1 );
	cfg_key[sizeof ( cfg_key ) - 1] = 0;
	LOG ( "joining \"%s\"%s\n", cfg_ssid, l ? " (passphrase set)" : "" );
	start_joining ( net80211_get ( netdev ) );
	return 0;
}

static int w_disconnect ( struct vmd_card *c ) {
	struct net_device *netdev = c->priv;
	if ( ! netdev )
		return 2;
	joining = 0;
	cfg_ssid[0] = cfg_key[0] = 0;
	stop_assoc ( net80211_get ( netdev ) );	/* (and a probe it was in) */
	if ( netdev->state & NETDEV_OPEN ) {
		netdev->op->close ( netdev );	/* (leaves the network: radio off) */
		netdev->state &= ~NETDEV_OPEN;
	}
	netdev_link_err ( netdev, -ENOTCONN );
	LOG ( "disconnected\n" );
	return 0;
}

static int w_status ( struct vmd_card *c, struct vmd_wifi_status *s ) {
	struct net_device *netdev = c->priv;
	struct net80211_device *dev = netdev ? net80211_get ( netdev ) : NULL;
	if ( ! dev )
		return 2;
	strncpy ( s->ssid, cfg_ssid, sizeof ( s->ssid ) - 1 );
	s->sigtype = dev->hw->signal_type == NET80211_SIGNAL_DBM ? VMD_WIFI_SIG_DBM :
		     dev->hw->signal_type == NET80211_SIGNAL_DB ? VMD_WIFI_SIG_DB : VMD_WIFI_SIG_REL;
	s->sigmax = dev->hw->signal_max;
	if ( ! joining || ! ( netdev->state & NETDEV_OPEN ) ) {
		s->state = VMD_WIFI_OFF;
	} else if ( netdev_link_ok ( netdev ) ) {
		s->state = VMD_WIFI_JOINED;
		strncpy ( s->ssid, dev->essid, sizeof ( s->ssid ) - 1 );
		memcpy ( s->bssid, dev->bssid, ETH_ALEN );
		s->channel = dev->channels[dev->channel].channel_nr;
		s->signal = dev->last_signal;
		s->security = dev->crypto ? ( dev->crypto->algorithm == NET80211_CRYPT_CCMP ? VMD_WIFI_WPA2 :
					      dev->crypto->algorithm == NET80211_CRYPT_TKIP ? VMD_WIFI_WPA : VMD_WIFI_WEP )
					  : VMD_WIFI_OPEN;
	} else if ( fail_rc && ( fails >= QUIET_FAILS || ! ( fail_stage & NET80211_PROBED ) ||
				 ( fail_stage & NET80211_ASSOCIATED ) ) ) {
		s->state = VMD_WIFI_FAILED;
		s->error = ( int16_t ) ( fail_rc >> 16 ) ^ ( int16_t ) fail_rc;
		if ( ! ( fail_stage & ( STAGE_JOINED | NET80211_ASSOCIATED ) ) && ( fail_stage & NET80211_PROBED ) ) {
			/* (47 characters) */
			if ( fail_refused == IEEE80211_STATUS_ASSOC_NO_ROOM )
				snprintf ( s->error_text, sizeof ( s->error_text ), "the access point is full (status 17)" );
			else if ( fail_refused )
				snprintf ( s->error_text, sizeof ( s->error_text ), "the access point refused us (status %u)", fail_refused );
			else
				snprintf ( s->error_text, sizeof ( s->error_text ), "no answer from the access point (signal %d)", fail_signal );
		} else snprintf ( s->error_text, sizeof ( s->error_text ), "%s",
			   ( fail_stage & STAGE_JOINED ) ? "the connection dropped: joining again" :
			   ! ( fail_stage & NET80211_PROBED ) ? "network not found" :
			   cfg_key[0] ? "security handshake failed: wrong passphrase?" :
			   "the network needs a passphrase" );
	} else {
		s->state = ( progress & NET80211_PROBED ) ? VMD_WIFI_JOINING : VMD_WIFI_SEARCHING;
	}
	return 0;
}

static const struct vmd_wifi_ops wifi_ops = {
	.scan_start = w_scan_start, .scan_results = w_scan_results,
	.connect = w_connect, .status = w_status, .disconnect = w_disconnect,
};

/* ---------------------------------------------------------------- VMMOD ath9k: the driver's own diagnostics
   (joining networks is VMWIFI's: these are kept for testing) */

/* the chip's own counters (ath9k_main.c: absent in WIFISIM) */
extern int vmd_ath9k_status ( struct net80211_device *dev, char *buf, unsigned len ) __attribute__ (( weak ));

static int a_control ( struct vmd_card *c, int op, void *vbuf, unsigned len ) {
	struct net_device *netdev = c->priv;
	struct net80211_device *dev = netdev ? net80211_get ( netdev ) : NULL;
	char *buf = vbuf;
	struct vmd_wifi_status st;
	static const char *const states[] = { "off", "searching", "joining", "joined", "failed" };
	int n = 0;

	if ( ! dev )
		return snprintf ( buf, len, VMD_NAME ": no card" ), 1;
	if ( op == VMD_CTL_SCAN ) {
		int i, k = w_scan_results ( c, scan_nets, 0 );
		if ( k == -VMD_CTL_PENDING ) {
			buf[0] = 0;
			return VMD_CTL_PENDING;
		}
		if ( scan_count < 0 || ! scan_ctx_requested ) {
			scan_ctx_requested = 1;
			w_scan_start ( c );
			snprintf ( buf, len, "Scanning" );
			return VMD_CTL_PENDING;
		}
		scan_ctx_requested = 0;
		if ( ! scan_count )
			return snprintf ( buf, len, "No networks found." ), 0;
		n += snprintf ( buf + n, len - n, "%-32s %-17s %3s %4s %s\r\n", "Network", "Access point", "Ch", "Sig", "Security" );
		for ( i = 0; i < scan_count && n + 90 < ( int ) len; i++ )
			n += snprintf ( buf + n, len - n, "%-32s %s %3d %4d %s\r\n",
					scan_nets[i].ssid[0] ? scan_nets[i].ssid : "(hidden)", eth_ntoa ( scan_nets[i].bssid ),
					scan_nets[i].channel, scan_nets[i].signal, sec_names[scan_nets[i].security] );
		return 0;
	}
	if ( op == VMD_CTL_STATUS ) {
		memset ( &st, 0, sizeof ( st ) );
		w_status ( c, &st );
		n += snprintf ( buf + n, len - n, "%s: %s", c->name, states[st.state] );
		if ( st.state == VMD_WIFI_JOINED )
			n += snprintf ( buf + n, len - n, " \"%s\" (%s), channel %d, signal %d, %s",
					st.ssid, eth_ntoa ( st.bssid ), st.channel, st.signal, sec_names[st.security] );
		else if ( st.ssid[0] )
			n += snprintf ( buf + n, len - n, " \"%s\"%s%s", st.ssid,
					st.state == VMD_WIFI_FAILED ? ": " : "", st.state == VMD_WIFI_FAILED ? st.error_text : "" );
		n += snprintf ( buf + n, len - n, " (VMWIFI joins networks)" );
		{
			uint32_t used, nused, fr, big;
			unsigned q = 0;
			struct io_buffer *iob;
			vmdlib_heap ( &used, &nused, &fr, &big );
			list_for_each_entry ( iob, &dev->mgmt_queue, list )
				q++;
			n += snprintf ( buf + n, len - n, "\r\n  heap: %u KB used in %u blocks, %u KB free (largest %u KB);"
					" management frames queued %u (keeping them: %d, dropped %u, stuck %u)",
					( unsigned ) ( used >> 10 ), ( unsigned ) nused, ( unsigned ) ( fr >> 10 ),
					( unsigned ) ( big >> 10 ), q, dev->keep_mgmt, mgmt_trimmed, mgmt_unstuck );
			n += snprintf ( buf + n, len - n, "\r\n  link %s: up %lu times, down %lu; the AP sent us away %lu times",
					netdev_link_ok ( netdev ) ? "up" : "down", link_ups, link_downs, vmd_left );
			if ( vmd_left )
				n += snprintf ( buf + n, len - n, " (last: %s, reason %u)",
						vmd_left_deauth ? "deauthenticated" : "disassociated", vmd_left_reason );
			n += snprintf ( buf + n, len - n, "; ignored from other access points %lu", vmd_foreign );
			n += snprintf ( buf + n, len - n, "; up %lu min; lost for want of room in DOS's queue %lu",
					( unsigned long ) ( *K->ticks / 60000 ), rx_full );
		}
		n += snprintf ( buf + n, len - n, "\r\n  802.11n: %s; access point: HT %s (MCS mask %02x, short GI %s,"
				" protection %d), WMM %s; in use: QoS %s, HT %s; QoS frames in %lu, A-MSDUs %lu;"
				" block ack %lu accepted, %lu refused%s; reordered %lu, old %lu, never came %lu",
				dev->ht_allow ? "asked for" : ( dev->hw->flags & NET80211_HW_HT ) ? "off (ht=0)" : "not in this chip",
				dev->ap_ht ? "yes" : "no", dev->ap_mcs,
				( dev->ap_ht_info & IEEE80211_HT_CAP_SGI20 ) ? "yes" : "no", dev->ap_ht_protect,
				dev->ap_qos ? "yes" : "no", dev->qos ? "yes" : "no", dev->ht ? "yes" : "no",
				dev->rx_qos, dev->rx_amsdu, dev->ba_accepted, dev->ba_refused, cfg_ba ? "" : " (ba=0)",
				dev->rx_reordered, dev->rx_old, dev->rx_skipped );
		if ( vmd_ath9k_status )
			n += vmd_ath9k_status ( dev, buf + n, len - n );
		if ( vmd_driver_status )
			n += vmd_driver_status ( dev, buf + n, len - n );
		return 0;
	}
	if ( strncmp ( buf, "ht=", 3 ) == 0 || strncmp ( buf, "ba=", 3 ) == 0 ) {
		int on = buf[3] == '1';
		if ( buf[0] == 'h' )
			cfg_ht = on;
		else
			cfg_ba = on;
		apply_ht ( dev );
		snprintf ( buf, len, "%s %s%s.", buf[0] == 'h' ? "802.11n (HT20, QoS):" : "Block ack (aggregation):",
			   on ? "on" : "off", joining ? "; joining again" : ", from the next join" );
		if ( joining )
			net80211_autoassociate ( dev );
		return 0;
	}
	if ( strncmp ( buf, "active=", 7 ) == 0 ) {
		cfg_active = buf[7] == '1';
		snprintf ( buf, len, cfg_active ? "Active scanning: scans send probe requests too (finds hidden networks)."
					      : "Passive scanning: scans only listen for beacons." );
		return 0;
	}
	if ( vmd_driver_control ) {
		int rc = vmd_driver_control ( dev, buf, len );
		if ( rc >= 0 )
			return rc;
	}
	return snprintf ( buf, len, VMD_NAME ": scan, active=0|1, ht=0|1, ba=0|1 (VMWIFI joins networks)" ), 1;
}

static const struct vmd_netdev_ops ops = {
	.match = a_match, .start = a_start, .link = a_link, .poll = a_poll, .set_mac = a_set_mac,
	.send = a_send, .tick = a_tick, .control = a_control, .wifi = &wifi_ops,
};

static int a_init ( const struct vmd_kapi *k ) {
	int rc;
	if ( ( rc = vmdlib_init ( k, 4u << 20 ) ) != 0 )
		return 10;
	rng_stir ( NULL, 0 );
	if ( ! k->register_netdev ( &ops ) ) {
		LOG ( "no supported card found (" VMD_DESC ")\n" );
		vmdlib_exit();
		return VMD_ERR_NODEV;
	}
	return 0;
}

const struct vmd_module vmd_module = {
	VMD_MAGIC, VMD_ABI, VMD_NAME,
	VMD_DESC ", built " __DATE__ " " __TIME__ ", gcc " __VERSION__,	/* (VMMOD shows which build runs) */
	vmd_driver_firmware, a_init,	/* (0 when the driver needs none) */
};
