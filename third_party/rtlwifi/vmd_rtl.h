/* vmdos: what the Linux rtlwifi files copied here need from wifi.h and the
   kernel (types, BIT(), the descriptor bit helpers), so they compile as
   they are. */
#ifndef VMD_RTL_H
#define VMD_RTL_H

#include <stdint.h>
#include <string.h>
#include <byteswap.h>		/* (iPXE's: le32_to_cpu, cpu_to_le32) */

#ifndef BIT
#define BIT(x)	( 1UL << ( x ) )
#endif
#ifndef GENMASK
#define GENMASK(h, l)	( ( ~0U << ( l ) ) & ( ~0U >> ( 31 - ( h ) ) ) )
#endif
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a)	( sizeof ( a ) / sizeof ( ( a )[0] ) )
#endif
#ifndef __packed
#define __packed	__attribute__ (( packed ))
#endif

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int8_t s8;
typedef uint32_t __le32;
typedef uint16_t __le16;
/* (bool is a keyword from C23 on, GCC 15's default; GCC 13 calls c2x 202000L) */
#if ! defined ( __cplusplus ) && ( ! defined ( __STDC_VERSION__ ) || __STDC_VERSION__ < 202000L )
typedef _Bool bool;
#endif

/* linux/bitfield.h: a field of a little-endian word, by its mask */
static inline uint32_t vmd_field_shift ( uint32_t mask ) {
	return __builtin_ctz ( mask );
}
static inline void le32p_replace_bits ( __le32 *p, uint32_t val, uint32_t mask ) {
	uint32_t v = le32_to_cpu ( *p );
	v = ( v & ~mask ) | ( ( val << vmd_field_shift ( mask ) ) & mask );
	*p = cpu_to_le32 ( v );
}
static inline uint32_t le32_get_bits ( __le32 v, uint32_t mask ) {
	return ( le32_to_cpu ( v ) & mask ) >> vmd_field_shift ( mask );
}

/* (named in prototypes of the headers copied here; never used) */
struct rtl_priv;
struct ieee80211_hw;
struct ieee80211_hdr;
struct ieee80211_tx_info;
struct ieee80211_sta;
struct ieee80211_rx_status;
struct sk_buff;
struct rtl_tcb_desc;
struct rtl_stats;

#endif
