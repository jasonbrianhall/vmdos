/* ATH9K.VMD: Atheros 802.11n PCIe wireless (ath9k: AR5416 .. AR9485, and the
   AR9565) as a vmdos network card, with WPA/WPA2-PSK.

   The driver, the 802.11 stack and the WPA supplicant are iPXE's, compiled
   unchanged apart from the AR9565 support taken from Linux (third_party/ipxe,
   marked "vmdos:"). This file is what iPXE's core would have been around
   them: memory, timers, processes, PCI, settings, and a network device
   that hands Ethernet frames to and from vmdos (struct vmd_kapi).

   From DOS:
     VMMOD LOAD ATH9K                 load it; the card joins VMNIC's list
     VMMOD ath9k ssid=MyNetwork       the network to join (blank: the strongest open one)
     VMMOD ath9k key=passphrase       its WPA/WPA2 passphrase (blank: none)
     VMMOD ath9k active=1             active scanning (for hidden networks)
     VMMOD ath9k scan                 the networks in range
     VMMOD ath9k                      what it's doing
   Then the packet driver (VMPKT) works on it like on a wired card. */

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
extern int vsnprintf ( char *buf, size_t n, const char *fmt, va_list ap );

#define LOG( ... ) K->log ( "ath9k: " __VA_ARGS__ )

/* ---------------------------------------------------------------- the C library bits iPXE names its own way */

/* (iPXE's string.h makes memcpy() these, so they can't call memcpy()) */
void * __memcpy ( void *d, const void *s, size_t n ) {
	void *r = d;
	__asm__ __volatile__ ( "cld; rep movsb" : "+D" ( d ), "+S" ( s ), "+c" ( n ) : : "memory" );
	return r;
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

/* The size of memory BAR 0, by the usual sizing (all ones written, the
   mask read back), with decoding off meanwhile. */
static uint32_t bar0_size ( struct vmd_pci *p ) {
	uint32_t cmd = K->pci_read ( p, PCI_COMMAND );
	uint32_t bar = K->pci_read ( p, PCI_BASE_ADDRESS_0 );
	uint32_t mask;

	K->pci_write ( p, PCI_COMMAND, cmd & ~( uint32_t ) ( PCI_COMMAND_MEM | PCI_COMMAND_IO ) );
	K->pci_write ( p, PCI_BASE_ADDRESS_0, 0xffffffff );
	mask = K->pci_read ( p, PCI_BASE_ADDRESS_0 ) & ~0xfu;
	K->pci_write ( p, PCI_BASE_ADDRESS_0, bar );
	K->pci_write ( p, PCI_COMMAND, cmd );
	return mask ? ( ~mask + 1 ) : 0;
}

/* iPXE's ath9k asks for 64 KiB, but the AR9003 family's registers go past
   that (0x16000.., 0x18000..): iPXE gets away with it as all memory is
   mapped under the BIOS. Here only what's mapped is there, so all of it. */
void * pci_ioremap ( struct pci_device *pci, unsigned long bus_addr __unused, size_t len ) {
	struct vmd_pci p;
	uint32_t size;

	vpci_of ( pci, &p );
	size = bar0_size ( &p );
	if ( size > len && size <= ( 16u << 20 ) )
		len = size;
	K->log ( "ath9k: registers: %u KB mapped\n", ( unsigned ) ( len >> 10 ) );
	return ( void * ) K->map_bar ( &p, 0, len );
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

void netdev_link_err ( struct net_device *netdev, int rc ) {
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

/* the vmdos card the netdev is (set at start) */
static struct vmd_card *the_card;
static uint8_t rxframe[ETH_HLEN + 2304];

/* a frame in from net80211 (an 802.11 data frame): EAPOL to the
   supplicant, the rest to DOS as Ethernet II */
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
	if ( the_card && len + ETH_HLEN <= sizeof ( rxframe ) && K->rx_room ( the_card ) ) {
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

static void run ( struct net_device *netdev ) {
	int i;
	if ( netdev->state & NETDEV_OPEN )
		netdev->op->poll ( netdev );
	scan_step ( net80211_get ( netdev ) );
	timers_poll();
	for ( i = 0; i < 8 && step_one(); i++ )
		;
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

	if ( ( rc = netdev->op->open ( netdev ) ) != 0 ) {
		LOG ( "open failed (%d)\n", rc );
		return 1;			/* (it's there: VMNIC shows it, without a link) */
	}
	netdev->state |= NETDEV_OPEN;
	if ( ! cfg_ssid[0] )
		LOG ( "no network set: joining the strongest open one (VMMOD ath9k ssid=... key=...)\n" );
	return 1;
}

static int a_link ( struct vmd_card *c ) {
	struct net_device *netdev = c->priv;
	return netdev && netdev_link_ok ( netdev );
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

static void apply_settings ( void ) {
	struct settings_applicator *applicator;
	for_each_table_entry ( applicator, SETTINGS_APPLICATORS )
		applicator->apply();
}


static const char *secname ( enum net80211_security_proto h, enum net80211_crypto_alg c ) {
	if ( h == NET80211_SECPROT_EAP )
		return "WPA-Enterprise (not supported)";
	if ( c == NET80211_CRYPT_CCMP )
		return "WPA2";
	if ( c == NET80211_CRYPT_TKIP )
		return "WPA";
	if ( c == NET80211_CRYPT_WEP )
		return "WEP";
	if ( h == NET80211_SECPROT_NONE && c == NET80211_CRYPT_NONE )
		return "open";
	return "?";
}

/* Scanning runs from the tick (the DOS call that asks can't wait: time
   doesn't pass inside it): VMMOD ath9k scan starts it, and asked again
   shows the result. Association is paused meanwhile and restarted after. */
static struct net80211_probe_ctx *scan_ctx;
static char scan_text[1536];
static int scan_ready;

static void scan_finish ( struct net80211_device *dev ) {
	struct list_head *list = net80211_probe_finish_all ( scan_ctx );
	struct net80211_wlan *wlan;
	unsigned n = 0, len = sizeof ( scan_text );

	scan_ctx = NULL;
	if ( ! list || list_empty ( list ) ) {
		snprintf ( scan_text, len, "No networks found." );
	} else {
		n += snprintf ( scan_text + n, len - n, "%-32s %-17s %3s %4s %s\r\n",
				"Network", "Access point", "Ch", "Sig", "Security" );
		list_for_each_entry ( wlan, list, list ) {
			if ( n + 90 >= len )
				break;
			n += snprintf ( scan_text + n, len - n, "%-32s %s %3d %4d %s\r\n",
					wlan->essid[0] ? wlan->essid : "(hidden)", eth_ntoa ( wlan->bssid ),
					wlan->channel, wlan->signal, secname ( wlan->handshaking, wlan->crypto ) );
		}
	}
	if ( list )
		net80211_free_wlanlist ( list );
	scan_ready = 1;
	net80211_autoassociate ( dev );		/* back to the network (or looking for one) */
}

static void scan_step ( struct net80211_device *dev ) {
	if ( scan_ctx && net80211_probe_step ( scan_ctx ) != 0 )
		scan_finish ( dev );
}

static int a_scan ( struct net80211_device *dev, char *buf, unsigned len ) {
	if ( scan_ready ) {
		snprintf ( buf, len, "%s", scan_text );
		scan_ready = 0;
		return 0;
	}
	if ( scan_ctx ) {
		buf[0] = 0;
		return VMD_CTL_PENDING;		/* (VMMOD waits and asks again) */
	}
	process_del ( &dev->proc_assoc );	/* (it would hop channels too) */
	scan_ctx = net80211_probe_start ( dev, "", cfg_active );
	if ( ! scan_ctx ) {
		net80211_autoassociate ( dev );
		return snprintf ( buf, len, "Couldn't start a scan." ), 1;
	}
	snprintf ( buf, len, "Scanning" );
	return VMD_CTL_PENDING;
}

/* the chip's own counters (ath9k_main.c: absent in WIFISIM) */
extern int vmd_ath9k_status ( struct net80211_device *dev, char *buf, unsigned len ) __attribute__ (( weak ));

static int a_control ( struct vmd_card *c, int op, void *vbuf, unsigned len ) {
	struct net_device *netdev = c->priv;
	struct net80211_device *dev = netdev ? net80211_get ( netdev ) : NULL;
	char *buf = vbuf;

	if ( ! dev )
		return snprintf ( buf, len, "ath9k: no card" ), 1;

	if ( op == VMD_CTL_STATUS ) {
		int n = 0;
		if ( netdev_link_ok ( netdev ) ) {
			n += snprintf ( buf + n, len - n, "%s: joined \"%s\" (%s), channel %d, signal %d, %s",
					c->name, dev->essid, eth_ntoa ( dev->bssid ), dev->channels[dev->channel].channel_nr,
					dev->last_signal, dev->crypto ? "encrypted" : "open" );
		} else {
			n += snprintf ( buf + n, len - n, "%s: not joined (%s%s%s)%s",
					c->name, cfg_ssid[0] ? "looking for \"" : "looking for any open network",
					cfg_ssid, cfg_ssid[0] ? "\"" : "",
					"" );
		if ( dev->assoc_rc )
			n += snprintf ( buf + n, len - n, " (last try: error %d)", dev->assoc_rc );
		}
		if ( vmd_ath9k_status )
			n += vmd_ath9k_status ( dev, buf + n, len - n );
		return 0;
	}
	if ( op == VMD_CTL_SCAN )
		return a_scan ( dev, buf, len );

	/* key=value */
	if ( strncmp ( buf, "ssid=", 5 ) == 0 ) {
		strncpy ( cfg_ssid, buf + 5, sizeof ( cfg_ssid ) - 1 );
		cfg_ssid[sizeof ( cfg_ssid ) - 1] = 0;
		LOG ( "network: \"%s\"\n", cfg_ssid );
		if ( cfg_ssid[0] )
			snprintf ( buf, len, "Joining \"%s\" (VMMOD ath9k shows how it's going).", cfg_ssid );
		else
			snprintf ( buf, len, "Joining the strongest open network." );
	} else if ( strncmp ( buf, "key=", 4 ) == 0 ) {
		size_t l = strlen ( buf + 4 );
		if ( l && ( l < 8 || l > 63 ) )
			return snprintf ( buf, len, "A WPA passphrase has 8 to 63 characters." ), 1;
		strcpy ( cfg_key, buf + 4 );
		LOG ( "passphrase %s\n", l ? "set" : "cleared" );
		snprintf ( buf, len, l ? "Passphrase set." : "Passphrase cleared: open networks only." );
	} else if ( strncmp ( buf, "active=", 7 ) == 0 ) {
		cfg_active = buf[7] == '1';
		snprintf ( buf, len, cfg_active ? "Active scanning: scans send probe requests too (finds hidden networks)."
					      : "Passive scanning: scans only listen for beacons." );
	} else {
		return snprintf ( buf, len, "ath9k: ssid=name, key=passphrase, active=0|1 or scan" ), 1;
	}
	apply_settings();
	return 0;
}

static const struct vmd_netdev_ops ops = {
	.match = a_match, .start = a_start, .link = a_link, .poll = a_poll,
	.send = a_send, .tick = a_tick, .control = a_control,
};

static int a_init ( const struct vmd_kapi *k ) {
	int rc;
	if ( ( rc = vmdlib_init ( k, 4u << 20 ) ) != 0 )
		return 10;
	rng_stir ( NULL, 0 );
	if ( ! k->register_netdev ( &ops ) ) {
		K->log ( "ath9k: no supported Atheros wireless card found\n" );
		vmdlib_exit();
		return VMD_ERR_NODEV;
	}
	return 0;
}

const struct vmd_module vmd_module = {
	VMD_MAGIC, VMD_ABI, "ath9k", "Atheros 802.11n wireless (iPXE ath9k + AR9565)", NULL, a_init,
};
