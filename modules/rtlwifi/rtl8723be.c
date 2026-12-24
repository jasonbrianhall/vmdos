/* RTLWIFI.VMD: the RTL8723BE (PCI 10ec:b723), an 802.11n PCIe chip (one
   stream, with Bluetooth on the same chip), from Linux rtlwifi/rtl8723be
   and rtl8723com. The core is rtl_core.c (see rtl.h). Each function names
   the Linux one it comes from; the Linux headers and power sequences are
   in third_party/rtlwifi (UPSTREAM there).

   Firmware: rtlwifi/rtl8723befw_36.bin, or the older rtl8723befw.bin. */

FILE_LICENCE ( GPL2_ONLY );

#define ERRFILE_rtl8723be	( ERRFILE_DRIVER | 0x00f90000 )

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include "rtl.h"
#include "rtl8723be/reg.h"
#include "rtl8723be/def.h"
#include "rtl8723be/pwrseq.h"
#include "rtl8723be/table.h"
#include "rtl8723be/trx.h"

/* rtlwifi/rtl8723be/fw.h, rtl8723com/fw_common.h */
#define FW_PAGE_SIZE			4096
#define FW_MAX_PAGE			8
#define FW_MAX_SIZE			0x8000		/* (sw.c: max_fw_size) */
#define FW_HEADER_SIZE			32		/* struct rtlwifi_firmware_header */
#define FW_POLLING_DELAY_MS		5
/* Linux waits 6000 * 5 ms for the firmware to start; it takes a few ms
   when it works, and DOS is stuck meanwhile: 5 s here. */
#define FW_POLLING_COUNT		1000

/* rtlwifi/wifi.h */
#define ANT_X2				0
#define ANT_X1				1
#define ANT_MAIN			0
#define ANT_AUX				1

/* rtlwifi/wifi.h, pci.h */
enum package_type { PACKAGE_DEFAULT, PACKAGE_QFN68, PACKAGE_TFBGA90, PACKAGE_TFBGA80, PACKAGE_TFBGA79 };
#define LINUX_BE_QUEUE			1	/* (Linux's queue numbers: REG_PCIE_CTRL_REG bits) */
#define LINUX_MGNT_QUEUE		6
#define RX_HAL_IS_CCK_RATE( r )		( ( r ) <= DESC92C_RATE11M )
#define MAX_POWER_INDEX			0x3f	/* (phy.h) */

/* what this chip keeps beyond the core's */
struct rtl8723be {
	uint32_t version;		/* CHIP_8723B, NORMAL_CHIP, cut, vendor */
	int mac_was_on;			/* REG_CR said it was running (warm boot) */
	uint8_t crystal, bt_setting, package;
	/* TX power (_rtl8723be_read_txpower_info_from_hwpg), path A */
	uint8_t pwr_cck[14], pwr_ht40[14];
	int8_t pwr_ht20_diff, pwr_ofdm_diff;
	uint32_t rf_chnlval;		/* RF_CHNLBW as last written (rfreg_chnlval[0]) */
	uint8_t h2c_box;		/* the next H2C mailbox (last_hmeboxnum) */
	uint8_t bcn_ctrl;		/* REG_BCN_CTRL as last written (reg_bcn_ctrl_val) */
	void *spare_rings;		/* the queues not used: a ring each, empty */
	uint8_t ratr_index;		/* the data frames' rate set (RATR_INX_WIRELESS_*) */
	uint32_t ra_mask;		/* the rates given the firmware */
	unsigned rssi_pct;		/* the signal last told it */
	unsigned bt_cal_waits;		/* for Bluetooth's calibration (50 ms each) */
	/* the sensitivity (dig_t), adapted to the noise */
	int dig_off;			/* dig=0: as the tables leave it */
	int igi, igi_min, igi_max, igi_bad, fa_hits, fa_recover, dig_linked;
	uint8_t cck_thresh;
	unsigned fa_all;		/* false alarms in the last 2 s */
	unsigned h2c_lost;		/* commands the firmware didn't take */
	int btcoexist;			/* Bluetooth on the card: REG_MULTI_FUNC_CTRL bit 18 */
	int ant_num;			/* ANT_X2 / ANT_X1 */
	int ant_path;			/* ANT_MAIN / ANT_AUX (one antenna: which) */
};

static const char *const firmware[] = {
	"rtlwifi/rtl8723befw_36.bin",	/* (sw.c: fw_name, alt_fw_name) */
	"rtlwifi/rtl8723befw.bin",
	NULL,
};

/* rtl_get_hwinfo's params (hw.c: _rtl8723be_read_adapter_info) and sw.c's maps */
static const struct rtl_efuse_layout efuse = {
	.id = RTL8723BE_EEPROM_ID,
	.vid = EEPROM_VID, .did = EEPROM_DID, .svid = EEPROM_SVID, .smid = EEPROM_SMID,
	.mac = EEPROM_MAC_ADDR, .channel_plan = EEPROM_CHANNELPLAN,
	.version = EEPROM_VERSION, .customer_id = EEPROM_CUSTOMER_ID,
	.map_size = HWSET_MAX_SIZE, .sections = EFUSE_MAX_SECTION, .real_len = EFUSE_REAL_CONTENT_LEN,
};

/* ---------------------------------------------------------------- version and efuse */

/* _rtl8723be_read_chip_version */
static void read_version ( struct rtl_dev *rtl ) {
	struct rtl8723be *c = rtl->chip_priv;
	uint32_t v = 0, sys_cfg;

	if ( ( rtl_rd32 ( rtl, REG_SYS_CFG1 ) & CHIP_8723B ) == CHIP_8723B )
		v = CHIP_8723B;
	else
		LOG ( "unknown chip version (REG_SYS_CFG1 %08x)\n", rtl_rd32 ( rtl, REG_SYS_CFG1 ) );
	v |= NORMAL_CHIP;
	sys_cfg = rtl_rd32 ( rtl, REG_SYS_CFG );
	v |= sys_cfg & CHIP_VER_RTL_MASK;
	if ( ( ( sys_cfg & EXT_VENDOR_ID ) >> 18 ) == 0x01 )
		v |= CHIP_VENDOR_SMIC;
	c->version = v;
}

/* efuse_power_switch ( write = false ) as it goes on this chip */
static void efuse_power ( struct rtl_dev *rtl, int on ) {
	uint16_t v;

	if ( ! on ) {
		rtl_wr8 ( rtl, REG_EFUSE_ACCESS, 0 );
		return;
	}
	rtl_wr8 ( rtl, REG_EFUSE_ACCESS, 0x69 );
	v = rtl_rd16 ( rtl, REG_SYS_FUNC_EN );
	if ( ! ( v & FEN_ELDR ) )
		rtl_wr16 ( rtl, REG_SYS_FUNC_EN, v | FEN_ELDR );
	v = rtl_rd16 ( rtl, REG_SYS_CLKR );
	if ( ! ( v & LOADER_CLK_EN ) || ! ( v & ANA8M ) )
		rtl_wr16 ( rtl, REG_SYS_CLKR, v | LOADER_CLK_EN | ANA8M );
}

/* a 4-bit signed number */
static int8_t nibble ( uint8_t v ) {
	v &= 0x0f;
	return ( v & 0x08 ) ? ( int8_t ) ( v - 16 ) : ( int8_t ) v;
}

/* _rtl8723be_read_adapter_info's own fields, _rtl8723be_read_package_type,
   rtl8723be_read_bt_coexist_info_from_hwpg. (Not yet: the TX power tables,
   _rtl8723be_read_txpower_info_from_hwpg: with the RF set-up.) */
static void read_info ( struct rtl_dev *rtl ) {
	struct rtl8723be *c = rtl->chip_priv;
	uint8_t pkg;

	if ( rtl->efuse_ok ) {
		c->crystal = rtl->efuse[EEPROM_XTAL_8723BE];
		if ( c->crystal == 0xff )
			c->crystal = 0x20;
		c->bt_setting = rtl->efuse[EEPROM_RF_BT_SETTING_8723B];
		c->btcoexist = !! ( rtl_rd32 ( rtl, REG_MULTI_FUNC_CTRL ) & BIT ( 18 ) );
		c->ant_num = c->bt_setting & 0x1;
		c->ant_path = ( c->bt_setting & 0x40 ) ? ANT_AUX : ANT_MAIN;
	} else {
		c->crystal = 0x20;
		c->btcoexist = 0;
		c->ant_num = ANT_X2;
		c->ant_path = ANT_MAIN;
	}
	efuse_power ( rtl, 1 );
	if ( ! rtl_efuse_one_byte ( rtl, 0x1fb, &pkg ) )
		pkg = 0;
	efuse_power ( rtl, 0 );
	c->package = pkg & 0x7;

	/* TX power, path A (_rtl8723be_read_power_value_fromprom): 6 CCK and
	   5 HT40 bases per channel group, then the HT20 and OFDM differences
	   (4-bit signed). Channels 1-2, 3-8, 9-14: groups 0, 1, 2
	   (_rtl8723be_get_chnl_group). */
	{
		const uint8_t *p = &rtl->efuse[EEPROM_TX_PWR_INX];
		uint8_t cck[6], ht40[5], d;
		int i, g;

		if ( ! rtl->efuse_ok || p[1] == 0xff ) {
			memset ( cck, 0x2d, sizeof ( cck ) );
			memset ( ht40, 0x2d, sizeof ( ht40 ) );
			c->pwr_ht20_diff = 2;
			c->pwr_ofdm_diff = 4;
		} else {
			for ( i = 0; i < 6; i++ )
				cck[i] = ( p[i] == 0xff ) ? 0x2d : p[i];
			for ( i = 0; i < 5; i++ )
				ht40[i] = ( p[6 + i] == 0xff ) ? 0x2d : p[6 + i];
			d = p[11];
			c->pwr_ht20_diff = ( d == 0xff ) ? 2 : nibble ( d >> 4 );
			c->pwr_ofdm_diff = ( d == 0xff ) ? 4 : nibble ( d );
		}
		for ( i = 0; i < 14; i++ ) {
			g = ( i + 1 < 3 ) ? 0 : ( i + 1 < 9 ) ? 1 : 2;
			c->pwr_cck[i] = cck[g];
			c->pwr_ht40[i] = ht40[g];
		}
	}

	LOG ( "RTL8723B cut %c, %s antenna%s, Bluetooth %s\n",
	      'A' + ( int ) ( ( c->version & CHIP_VER_RTL_MASK ) >> 12 ),
	      c->ant_num == ANT_X1 ? "one" : "two",
	      c->ant_num == ANT_X1 ? ( c->ant_path == ANT_AUX ? " (aux)" : " (main)" ) : "s",
	      c->btcoexist ? "on the card" : "absent" );
}

/* ---------------------------------------------------------------- power
   (hw.c: _rtl8723be_poweroff_adapter, _rtl8723be_llt_table_init,
   _rtl8723be_init_mac up to the DMA rings) */

static void fw_selfreset ( struct rtl_dev *rtl );

static void power_off ( struct rtl_dev *rtl ) {
	uint8_t b;

	rtl_pwrseq ( rtl, RTL8723_NIC_LPS_ENTER_FLOW );
	if ( rtl_rd8 ( rtl, REG_MCUFWDL ) & BIT ( 7 ) )
		fw_selfreset ( rtl );
	b = rtl_rd8 ( rtl, REG_SYS_FUNC_EN + 1 );
	rtl_wr8 ( rtl, REG_SYS_FUNC_EN + 1, b & ~BIT ( 2 ) );	/* reset the MCU */
	rtl_wr8 ( rtl, REG_MCUFWDL, 0x00 );
	rtl_pwrseq ( rtl, RTL8723_NIC_DISABLE_FLOW );
	b = rtl_rd8 ( rtl, REG_RSV_CTRL + 1 );
	rtl_wr8 ( rtl, REG_RSV_CTRL + 1, b & ~BIT ( 0 ) );	/* reset the MCU's I/O wrapper */
	b = rtl_rd8 ( rtl, REG_RSV_CTRL + 1 );
	rtl_wr8 ( rtl, REG_RSV_CTRL + 1, b | BIT ( 0 ) );
	rtl_wr8 ( rtl, REG_RSV_CTRL, 0x0e );			/* lock ISO/CLK/power control */
}

static int llt_write ( struct rtl_dev *rtl, unsigned addr, unsigned data ) {
	unsigned count = 0;

	rtl_wr32 ( rtl, REG_LLT_INIT, _LLT_INIT_ADDR ( addr ) | _LLT_INIT_DATA ( data ) |
		   _LLT_OP ( _LLT_WRITE_ACCESS ) );
	while ( _LLT_OP_VALUE ( rtl_rd32 ( rtl, REG_LLT_INIT ) ) != _LLT_NO_ACTIVE ) {
		if ( count++ > POLLING_LLT_THRESHOLD ) {
			LOG ( "TX buffer list: entry %u not written\n", addr );
			return -ETIMEDOUT;
		}
	}
	return 0;
}

static int llt_table_init ( struct rtl_dev *rtl ) {
	const unsigned maxpage = 255, bndy = 245;
	unsigned i;
	int rc;

	rtl_wr32 ( rtl, REG_TRXFF_BNDY, 0x27ff0000 | bndy );
	rtl_wr8 ( rtl, REG_TDECTRL + 1, bndy );
	rtl_wr8 ( rtl, REG_TXPKTBUF_BCNQ_BDNY, bndy );
	rtl_wr8 ( rtl, REG_TXPKTBUF_MGQ_BDNY, bndy );
	rtl_wr8 ( rtl, 0x45d, bndy );
	rtl_wr8 ( rtl, REG_PBP, 0x31 );
	rtl_wr8 ( rtl, REG_RX_DRVINFO_SZ, 0x4 );
	for ( i = 0; i < bndy - 1; i++ )
		if ( ( rc = llt_write ( rtl, i, i + 1 ) ) != 0 )
			return rc;
	if ( ( rc = llt_write ( rtl, bndy - 1, 0xff ) ) != 0 )
		return rc;
	for ( i = bndy; i < maxpage; i++ )
		if ( ( rc = llt_write ( rtl, i, i + 1 ) ) != 0 )
			return rc;
	if ( ( rc = llt_write ( rtl, maxpage, bndy ) ) != 0 )
		return rc;
	rtl_wr32 ( rtl, REG_RQPN, 0x80e40808 );
	rtl_wr8 ( rtl, REG_RQPN_NPQ, 0x00 );
	return 0;
}

/* stop the chip's DMA where it is (_rtl8723be_reset_pcie_interface_dma's
   step 2): RX DMA paused, every PCIe DMA queue paused */
static void quiesce ( struct rtl_dev *rtl ) {
	uint8_t cr = rtl_rd8 ( rtl, REG_CR );

	if ( cr == 0 || cr == 0xea || cr == 0xff )		/* (off, or nothing there) */
		return;
	rtl_wr8 ( rtl, REG_RXDMA_CONTROL, rtl_rd8 ( rtl, REG_RXDMA_CONTROL ) | BIT ( 2 ) );
	rtl_wr8 ( rtl, REG_PCIE_CTRL_REG + 1, 0xff );
	LOG ( "the chip was running (REG_CR %02x): its DMA paused\n", cr );
}

/* _rtl8723be_check_pcie_dma_hang: 0x350 bit 26 turns the debug port on;
   then bit 25 says RX DMA hung, bit 24 TX. (Returns bit 1 RX, bit 0 TX.) */
static unsigned dma_hung ( struct rtl_dev *rtl ) {
	uint8_t b = rtl_rd8 ( rtl, REG_DBI_CTRL + 3 );

	if ( ! ( b & BIT ( 2 ) ) ) {
		rtl_wr8 ( rtl, REG_DBI_CTRL + 3, b | BIT ( 2 ) );
		mdelay ( 100 );
		b = rtl_rd8 ( rtl, REG_DBI_CTRL + 3 );
	}
	return b & ( BIT ( 0 ) | BIT ( 1 ) );
}

/* _rtl8723be_reset_pcie_interface_dma ("PCIe RX DMA Hang Reset Flow") */
static void reset_pcie_dma ( struct rtl_dev *rtl, int mac_on ) {
	int release_rx = 0;
	uint8_t b, pause;

	rtl_wr8 ( rtl, REG_RSV_CTRL, rtl_rd8 ( rtl, REG_RSV_CTRL ) & ~( BIT ( 1 ) | BIT ( 0 ) ) );
	rtl_wr8 ( rtl, REG_PMC_DBG_CTRL2, rtl_rd8 ( rtl, REG_PMC_DBG_CTRL2 ) | BIT ( 2 ) );
	b = rtl_rd8 ( rtl, REG_RXDMA_CONTROL );
	if ( ! ( b & BIT ( 2 ) ) ) {
		rtl_wr8 ( rtl, REG_RXDMA_CONTROL, b | BIT ( 2 ) );
		release_rx = 1;
	}
	pause = rtl_rd8 ( rtl, REG_PCIE_CTRL_REG + 1 );
	if ( pause != 0xff )
		rtl_wr8 ( rtl, REG_PCIE_CTRL_REG + 1, 0xff );
	if ( mac_on )
		rtl_wr8 ( rtl, REG_CR, 0 );
	rtl_wr8 ( rtl, REG_SYS_FUNC_EN + 1, rtl_rd8 ( rtl, REG_SYS_FUNC_EN + 1 ) & ~BIT ( 0 ) );
	rtl_wr8 ( rtl, REG_SYS_FUNC_EN + 1, rtl_rd8 ( rtl, REG_SYS_FUNC_EN + 1 ) | BIT ( 0 ) );
	if ( mac_on )
		rtl_wr8 ( rtl, REG_CR, 0xff );
	rtl_wr8 ( rtl, REG_MAC_PHY_CTRL_NORMAL + 2, rtl_rd8 ( rtl, REG_MAC_PHY_CTRL_NORMAL + 2 ) | BIT ( 1 ) );
	if ( ! mac_on ) {
		if ( release_rx )
			rtl_wr8 ( rtl, REG_RXDMA_CONTROL, rtl_rd8 ( rtl, REG_RXDMA_CONTROL ) & ~BIT ( 2 ) );
		rtl_wr8 ( rtl, REG_PCIE_CTRL_REG + 1, pause );
	}
	rtl_wr8 ( rtl, REG_PMC_DBG_CTRL2, rtl_rd8 ( rtl, REG_PMC_DBG_CTRL2 ) & ~BIT ( 2 ) );
}

/* what's worth seeing when the radio had to be restarted */
static int snapshot ( struct rtl_dev *rtl, char *buf, unsigned len ) {
	return snprintf ( buf, len, "HISR %08x HISRE %08x, RXDMA 0x284 %08x, PCIe 0x300 %08x, CR %04x,"
			  " 0x350 %08x, TXPAUSE %02x", rtl_rd32 ( rtl, REG_HISR ), rtl_rd32 ( rtl, REG_HISRE ),
			  rtl_rd32 ( rtl, 0x284 ), rtl_rd32 ( rtl, REG_PCIE_CTRL_REG ), rtl_rd16 ( rtl, REG_CR ),
			  rtl_rd32 ( rtl, REG_DBI_CTRL ), rtl_rd8 ( rtl, REG_TXPAUSE ) );
}

static int power_on ( struct rtl_dev *rtl ) {
	struct rtl8723be *c = rtl->chip_priv;
	int mac_on;
	uint8_t b;
	uint16_t w;
	int rc;

	/* (rtl8723be_hw_init) already running, as after a warm boot or a
	   restart: a hung PCIe DMA reset first, then off */
	b = rtl_rd8 ( rtl, REG_CR );
	mac_on = ( b != 0 && b != 0xea );
	c->mac_was_on |= mac_on;
	if ( dma_hung ( rtl ) ) {		/* (_rtl8723be_check_pcie_dma_hang) */
		LOG ( "the chip's PCIe DMA was hung: resetting it\n" );
		reset_pcie_dma ( rtl, mac_on );
		mac_on = 0;
	}
	if ( mac_on ) {
		LOG ( "the chip was running (REG_CR %02x): powering it off first\n", b );
		power_off ( rtl );
	}

	/* _rtl8723be_init_mac */
	rtl_wr8 ( rtl, REG_RSV_CTRL, 0x00 );
	b = rtl_rd8 ( rtl, REG_APS_FSMCO + 1 );
	rtl_wr8 ( rtl, REG_APS_FSMCO + 1, b & ~BIT ( 7 ) );	/* auto power down to chip-off */
	if ( ( rc = rtl_pwrseq ( rtl, RTL8723_NIC_ENABLE_FLOW ) ) != 0 ) {
		LOG ( "power on failed\n" );
		return rc;
	}
	/* (Linux: btc_power_on_setting, the coexistence code's: not here) */
	b = rtl_rd8 ( rtl, REG_MULTI_FUNC_CTRL );
	rtl_wr8 ( rtl, REG_MULTI_FUNC_CTRL, b | BIT ( 3 ) );
	b = rtl_rd8 ( rtl, REG_APS_FSMCO );
	rtl_wr8 ( rtl, REG_APS_FSMCO, b | BIT ( 4 ) );
	rtl_wr8 ( rtl, REG_CR, 0xff );
	mdelay ( 2 );
	b = rtl_rd8 ( rtl, REG_HWSEQ_CTRL );
	rtl_wr8 ( rtl, REG_HWSEQ_CTRL, b | 0x7f );
	mdelay ( 2 );
	if ( rtl_rd8 ( rtl, REG_SYS_CFG + 3 ) & BIT ( 0 ) ) {
		b = rtl_rd8 ( rtl, 0x7c );
		rtl_wr8 ( rtl, 0x7c, b | BIT ( 6 ) );
	}
	b = rtl_rd8 ( rtl, REG_SYS_CLKR );
	rtl_wr8 ( rtl, REG_SYS_CLKR, b | BIT ( 3 ) );
	b = rtl_rd8 ( rtl, REG_GPIO_MUXCFG + 1 );
	rtl_wr8 ( rtl, REG_GPIO_MUXCFG + 1, b & ~BIT ( 4 ) );
	rtl_wr16 ( rtl, REG_CR, 0x2ff );
	if ( ( rc = llt_table_init ( rtl ) ) != 0 )
		return rc;
	rtl_wr32 ( rtl, REG_HISR, 0xffffffff );
	rtl_wr32 ( rtl, REG_HISRE, 0xffffffff );
	b = rtl_rd8 ( rtl, REG_FWIMR + 3 );
	rtl_wr8 ( rtl, REG_FWIMR + 3, b | BIT ( 6 ) );
	w = rtl_rd16 ( rtl, REG_TRXDMA_CTRL );
	rtl_wr16 ( rtl, REG_TRXDMA_CTRL, ( w & 0xf ) | 0xf5b1 );
	rtl_wr8 ( rtl, REG_FWHW_TXQ_CTRL + 1, 0x1f );

	/* Next steps: REG_RCR, REG_RXFLTMAP2, REG_TCR, the TX and RX ring
	   addresses (REG_*Q_DESA, REG_RX_DESA), REG_PCIE_CTRL_REG, REG_INT_MIG,
	   REG_MCUTST_1, REG_SECONDARY_CCA_CTRL: with the DMA rings. */

	/* "only for DPDT and fixed board type" (the antenna switch's pins) */
	rtl_set_bbreg ( rtl, 0x64, BIT ( 20 ), 0x0 );
	rtl_set_bbreg ( rtl, 0x64, BIT ( 24 ), 0x0 );
	rtl_set_bbreg ( rtl, 0x40, BIT ( 4 ), 0x0 );
	rtl_set_bbreg ( rtl, 0x40, BIT ( 3 ), 0x1 );
	rtl_set_bbreg ( rtl, 0x4c, BIT ( 24 ) | BIT ( 23 ), 0x2 );
	rtl_set_bbreg ( rtl, 0x944, BIT ( 1 ) | BIT ( 0 ), 0x3 );
	rtl_set_bbreg ( rtl, 0x930, 0xff, 0x77 );
	rtl_set_bbreg ( rtl, 0x38, BIT ( 11 ), 0x1 );
	b = rtl_rd8 ( rtl, REG_RXDMA_CONTROL );
	rtl_wr8 ( rtl, REG_RXDMA_CONTROL, b & ~BIT ( 2 ) );

	/* (rtl8723be_hw_init, before the firmware) */
	b = rtl_rd8 ( rtl, REG_SYS_CFG );
	rtl_wr8 ( rtl, REG_SYS_CFG, b & 0x7f );
	return 0;
}

/* ---------------------------------------------------------------- firmware
   (rtl8723com/fw_common.c: rtl8723_download_fw and what it calls) */

/* rtl8723be_firmware_selfreset: restart the 8051 */
static void fw_selfreset ( struct rtl_dev *rtl ) {
	uint8_t b;

	b = rtl_rd8 ( rtl, REG_RSV_CTRL + 1 );
	rtl_wr8 ( rtl, REG_RSV_CTRL + 1, b & ~BIT ( 0 ) );
	b = rtl_rd8 ( rtl, REG_SYS_FUNC_EN + 1 );
	rtl_wr8 ( rtl, REG_SYS_FUNC_EN + 1, b & ~BIT ( 2 ) );
	udelay ( 50 );
	b = rtl_rd8 ( rtl, REG_RSV_CTRL + 1 );
	rtl_wr8 ( rtl, REG_RSV_CTRL + 1, b | BIT ( 0 ) );
	b = rtl_rd8 ( rtl, REG_SYS_FUNC_EN + 1 );
	rtl_wr8 ( rtl, REG_SYS_FUNC_EN + 1, b | BIT ( 2 ) );
}

/* rtl8723_enable_fw_download */
static void fw_download_mode ( struct rtl_dev *rtl, int on ) {
	uint8_t b;

	if ( on ) {
		b = rtl_rd8 ( rtl, REG_SYS_FUNC_EN + 1 );
		rtl_wr8 ( rtl, REG_SYS_FUNC_EN + 1, b | 0x04 );
		b = rtl_rd8 ( rtl, REG_MCUFWDL );
		rtl_wr8 ( rtl, REG_MCUFWDL, b | 0x01 );
		b = rtl_rd8 ( rtl, REG_MCUFWDL + 2 );
		rtl_wr8 ( rtl, REG_MCUFWDL + 2, b & 0xf7 );
	} else {
		b = rtl_rd8 ( rtl, REG_MCUFWDL );
		rtl_wr8 ( rtl, REG_MCUFWDL, b & 0xfe );
		rtl_wr8 ( rtl, REG_MCUFWDL + 1, 0x00 );
	}
}

/* rtl8723_fw_free_to_go */
static int fw_free_to_go ( struct rtl_dev *rtl ) {
	unsigned count = 0;
	uint32_t v;

	do {
		v = rtl_rd32 ( rtl, REG_MCUFWDL );
	} while ( count++ < FW_POLLING_COUNT && ! ( v & FWDL_CHKSUM_RPT ) );
	rtl->fw_reg = v;
	if ( ! ( v & FWDL_CHKSUM_RPT ) ) {
		LOG ( "firmware checksum not reported (REG_MCUFWDL %08x)\n", v );
		return -EIO;
	}
	v = ( rtl_rd32 ( rtl, REG_MCUFWDL ) | MCUFWDL_RDY ) & ~WINTINI_RDY;
	rtl_wr32 ( rtl, REG_MCUFWDL, v );
	fw_selfreset ( rtl );
	for ( count = 0; count < FW_POLLING_COUNT; count++ ) {
		v = rtl_rd32 ( rtl, REG_MCUFWDL );
		if ( v & WINTINI_RDY ) {
			rtl->fw_reg = v;
			return 0;
		}
		mdelay ( FW_POLLING_DELAY_MS );
	}
	rtl->fw_reg = v;
	LOG ( "firmware didn't start (REG_MCUFWDL %08x)\n", v );
	return -ETIMEDOUT;
}

/* rtl8723_download_fw, rtl8723_write_fw */
static int load_fw ( struct rtl_dev *rtl, const uint8_t *fw, uint32_t len ) {
	uint32_t padded, off, n;
	unsigned page;

	if ( len <= FW_HEADER_SIZE || len > FW_MAX_SIZE ) {
		LOG ( "%s: %u bytes, not firmware\n", rtl->fw_file, ( unsigned ) len );
		return -EINVAL;
	}
	/* (is_fw_header: the 32-byte header, signature 0x530x) */
	if ( ( ( fw[0] | ( fw[1] << 8 ) ) & 0xfff0 ) == 0x5300 ) {
		rtl->fw_version = fw[4] | ( fw[5] << 8 );
		rtl->fw_subversion = fw[6];
		fw += FW_HEADER_SIZE;
		len -= FW_HEADER_SIZE;
	} else {
		LOG ( "%s: no 8723B header (signature %02x%02x): loading it as it is\n",
		      rtl->fw_file, fw[1], fw[0] );
	}
	padded = ( len + 3 ) & ~3u;			/* (rtl_fill_dummy) */
	if ( ( padded + FW_PAGE_SIZE - 1 ) / FW_PAGE_SIZE > FW_MAX_PAGE ) {
		LOG ( "%s: too big (%u bytes)\n", rtl->fw_file, ( unsigned ) len );
		return -EINVAL;
	}

	if ( rtl_rd8 ( rtl, REG_MCUFWDL ) & BIT ( 7 ) ) {	/* (running from RAM already) */
		fw_selfreset ( rtl );
		rtl_wr8 ( rtl, REG_MCUFWDL, 0x00 );
	}
	fw_download_mode ( rtl, 1 );
	for ( page = 0, off = 0; off < padded; page++, off += FW_PAGE_SIZE ) {
		n = padded - off;
		if ( n > FW_PAGE_SIZE )
			n = FW_PAGE_SIZE;
		rtl_fw_page_write ( rtl, REG_MCUFWDL, page, fw + off,
				    off < len ? ( len - off < n ? len - off : n ) : 0, n );
	}
	fw_download_mode ( rtl, 0 );
	return fw_free_to_go ( rtl );
}

/* ---------------------------------------------------------------- baseband and RF registers
   (rtl8723com/phy_common.c, rtl8723be/phy.c: path A only, the chip's one) */

static uint32_t get_bbreg ( struct rtl_dev *rtl, unsigned r, uint32_t mask ) {
	return ( rtl_rd32 ( rtl, r ) & mask ) >> __builtin_ctz ( mask );
}

/* rtl8723_phy_rf_serial_read */
static uint32_t rf_serial_read ( struct rtl_dev *rtl, unsigned offset ) {
	uint32_t tmplong, tmplong2;

	offset &= 0xff;
	tmplong = rtl_rd32 ( rtl, RFPGA0_XA_HSSIPARAMETER2 );
	tmplong2 = ( tmplong & ~BLSSIREADADDRESS ) | ( offset << 23 ) | BLSSIREADEDGE;
	rtl_set_bbreg ( rtl, RFPGA0_XA_HSSIPARAMETER2, MASKDWORD, tmplong & ~BLSSIREADEDGE );
	rtl_set_bbreg ( rtl, RFPGA0_XA_HSSIPARAMETER2, MASKDWORD, tmplong2 );
	rtl_set_bbreg ( rtl, RFPGA0_XA_HSSIPARAMETER2, MASKDWORD, tmplong | BLSSIREADEDGE );
	udelay ( 120 );
	if ( get_bbreg ( rtl, RFPGA0_XA_HSSIPARAMETER1, BIT ( 8 ) ) )
		return get_bbreg ( rtl, TRANSCEIVEA_HSPI_READBACK, BLSSIREADBACKDATA );
	return get_bbreg ( rtl, RFPGA0_XA_LSSIREADBACK, BLSSIREADBACKDATA );
}

/* rtl8723_phy_rf_serial_write */
static void rf_serial_write ( struct rtl_dev *rtl, unsigned offset, uint32_t data ) {
	rtl_set_bbreg ( rtl, RFPGA0_XA_LSSIPARAMETER, MASKDWORD,
			( ( ( offset & 0xff ) << 20 ) | ( data & 0x000fffff ) ) & 0x0fffffff );
}

/* rtl8723be_phy_query_rf_reg, rtl8723be_phy_set_rf_reg */
static uint32_t get_rfreg ( struct rtl_dev *rtl, unsigned r, uint32_t mask ) {
	return ( rf_serial_read ( rtl, r ) & mask ) >> __builtin_ctz ( mask );
}
static void set_rfreg ( struct rtl_dev *rtl, unsigned r, uint32_t mask, uint32_t data ) {
	if ( mask != RFREG_OFFSET_MASK )
		data = ( rf_serial_read ( rtl, r ) & ~mask ) | ( data << __builtin_ctz ( mask ) );
	rf_serial_write ( rtl, r, data );
}

/* halbtc_write_1byte_bitmask */
static void wr8_mask ( struct rtl_dev *rtl, unsigned r, uint8_t mask, uint8_t v ) {
	if ( mask != 0xff )
		v = ( rtl_rd8 ( rtl, r ) & ~mask ) | ( ( v << __builtin_ctz ( mask ) ) & mask );
	rtl_wr8 ( rtl, r, v );
}

/* ---------------------------------------------------------------- the tables
   (phy.c: rtl8723be_phy_config_with_headerfile, _rtl8723be_check_positive:
   entries guarded by conditions on the cut, package and board) */

static int check_positive ( struct rtl_dev *rtl, uint32_t cond1, uint32_t cond2 ) {
	struct rtl8723be *c = rtl->chip_priv;
	static const uint8_t pkg_of[8] = {
		PACKAGE_DEFAULT, PACKAGE_DEFAULT, PACKAGE_DEFAULT, PACKAGE_DEFAULT,
		PACKAGE_TFBGA79, PACKAGE_TFBGA90, PACKAGE_QFN68, PACKAGE_TFBGA80,
	};
	uint32_t cut = ( c->version & CHIP_VER_RTL_MASK ) >> CHIP_VER_RTL_SHIFT;
	uint32_t board_type = c->btcoexist ? BIT ( 2 ) : 0;	/* (rtlhal->board_type: ODM_BOARD_BT) */
	uint8_t board = ( ( board_type & BIT ( 2 ) ) >> 2 ) << 4;	/* (_BT; no external LNA/PA) */
	uint32_t driver1 = cut << 24 | 0x04 << 16 | ( uint32_t ) pkg_of[c->package] << 12 |
			   BIT ( 0 ) << 8 | board;		/* (PCIe) */
	uint32_t driver2 = 0;					/* (type_glna, ...: 0) */
	uint32_t mask = 0;

	if ( ( cond1 & 0x0000f000 ) && ( cond1 & 0x0000f000 ) != ( driver1 & 0x0000f000 ) )
		return 0;
	if ( ( cond1 & 0x0f000000 ) && ( cond1 & 0x0f000000 ) != ( driver1 & 0x0f000000 ) )
		return 0;
	cond1 &= 0x00ff0fff;
	driver1 &= 0x00ff0fff;
	if ( ( cond1 & driver1 ) != cond1 )
		return 0;
	if ( ( cond1 & 0x0f ) == 0 )
		return 1;
	if ( cond1 & BIT ( 0 ) )
		mask |= 0x000000ff;
	if ( cond1 & BIT ( 1 ) )
		mask |= 0x0000ff00;
	if ( cond1 & BIT ( 2 ) )
		mask |= 0x00ff0000;
	if ( cond1 & BIT ( 3 ) )
		mask |= 0xff000000;
	return ( cond2 & mask ) == ( driver2 & mask );
}

enum table_kind { T_MAC, T_BB, T_AGC, T_RF };

static void table_write ( struct rtl_dev *rtl, enum table_kind kind, uint32_t addr, uint32_t data ) {
	switch ( kind ) {
	case T_MAC:		/* rtl_write_byte_with_val32 */
		rtl_wr8 ( rtl, addr, data );
		break;
	case T_BB:		/* _rtl8723be_config_bb_reg */
		if ( addr == 0xfe )
			mdelay ( 50 );
		else if ( addr == 0xfd )
			mdelay ( 5 );
		else if ( addr == 0xfc )
			mdelay ( 1 );
		else if ( addr == 0xfb )
			udelay ( 50 );
		else if ( addr == 0xfa )
			udelay ( 5 );
		else if ( addr == 0xf9 )
			udelay ( 1 );
		else {
			rtl_set_bbreg ( rtl, addr, MASKDWORD, data );
			udelay ( 1 );
		}
		break;
	case T_AGC:		/* rtl_set_bbreg_with_dwmask */
		rtl_set_bbreg ( rtl, addr, MASKDWORD, data );
		break;
	case T_RF:		/* _rtl8723be_config_rf_radio_a, _rtl8723be_config_rf_reg */
		if ( addr == 0xfe || addr == 0xffe ) {
			mdelay ( 50 );
		} else {
			set_rfreg ( rtl, addr, RFREG_OFFSET_MASK, data );
			udelay ( 1 );
		}
		break;
	}
}

static void config_table ( struct rtl_dev *rtl, const uint32_t *t, unsigned len, enum table_kind kind ) {
	int matched = 1, skipped = 0;
	unsigned i;

	for ( i = 0; i + 1 < len; i += 2 ) {
		uint32_t v1 = t[i], v2 = t[i + 1];

		if ( v1 & ( BIT ( 31 ) | BIT ( 30 ) ) ) {
			if ( v1 & BIT ( 31 ) ) {
				unsigned cond = ( v1 & ( BIT ( 29 ) | BIT ( 28 ) ) ) >> 28;
				if ( cond == 3 ) {			/* endif */
					matched = 1;
					skipped = 0;
				} else if ( cond == 2 ) {		/* else */
					matched = ! skipped;
				} else if ( skipped ) {			/* if, else if */
					matched = 0;
				} else if ( check_positive ( rtl, v1, v2 ) ) {
					matched = 1;
					skipped = 1;
				} else {
					matched = 0;
					skipped = 0;
				}
			}
		} else if ( matched ) {
			table_write ( rtl, kind, v1, v2 );
		}
	}
}

/* ---------------------------------------------------------------- firmware commands
   (fw.c: _rtl8723be_fill_h2c_command: four mailboxes, taken in turn) */

static void h2c ( struct rtl_dev *rtl, uint8_t id, unsigned len, const uint8_t *buf ) {
	struct rtl8723be *c = rtl->chip_priv;
	static const uint16_t box[4] = { REG_HMEBOX_0, REG_HMEBOX_1, REG_HMEBOX_2, REG_HMEBOX_3 };
	static const uint16_t ext[4] = { REG_HMEBOX_EXT_0, REG_HMEBOX_EXT_1, REG_HMEBOX_EXT_2, REG_HMEBOX_EXT_3 };
	uint8_t content[4] = { id, 0, 0, 0 }, extc[4] = { 0, 0, 0, 0 };
	unsigned n = c->h2c_box, wait, i;

	for ( wait = 0; ( rtl_rd8 ( rtl, REG_HMETFR ) >> n ) & 1; wait++ ) {
		if ( wait >= 100 ) {
			c->h2c_lost++;
			LOG ( "firmware command %02x: mailbox %u not read\n", id, n );
			return;
		}
		udelay ( 10 );
	}
	for ( i = 0; i < len && i < 7; i++ ) {		/* (1-3 bytes in the box, 4-7 the rest in its extension) */
		if ( i < 3 )
			content[1 + i] = buf[i];
		else
			extc[i - 3] = buf[i];
	}
	if ( len > 3 )
		for ( i = 0; i < 4; i++ )
			rtl_wr8 ( rtl, ext[n] + i, extc[i] );
	for ( i = 0; i < 4; i++ )
		rtl_wr8 ( rtl, box[n] + i, content[i] );
	c->h2c_box = ( n + 1 ) % 4;
}

/* ---------------------------------------------------------------- Bluetooth sharing
   The card has one antenna for WiFi and Bluetooth, or two. Linux's
   coexistence code (btcoexist/halbtc8723b1ant.c) runs all the time, giving
   the antenna to Bluetooth while it's busy. DOS uses no Bluetooth: this is
   its set-up with Bluetooth off (ex_btc8723b1ant_power_on_setting,
   halbtc8723b1ant_init_hw_config for WiFi only, then
   halbtc8723b1ant_action_wifi_only), done once. (Two-antenna cards,
   halbtc8723b2ant: not yet.) */

static uint32_t fw_ver ( struct rtl_dev *rtl ) {	/* BTC_GET_U4_WIFI_FW_VER */
	return ( uint32_t ) rtl->fw_version << 16 | rtl->fw_subversion;
}

/* halbtc8723b1ant_set_ant_path, internal switch (firmware 0xc0000 on, no
   external switch in the efuse) */
enum { ANT_PATH_WIFI, ANT_PATH_BT, ANT_PATH_PTA };
static void set_ant_path ( struct rtl_dev *rtl, int path, int init ) {
	struct rtl8723be *c = rtl->chip_priv;
	int aux = ( c->ant_path == ANT_AUX );		/* btdm_ant_pos */
	uint8_t p[2];
	int n;

	if ( init ) {
		set_rfreg ( rtl, 0x1, 0xfffff, 0x780 );	/* WiFi TRx mask on */
		if ( fw_ver ( rtl ) >= 0x180000 ) {
			p[0] = 1;
			h2c ( rtl, 0x6e, 1, p );	/* GNT_BT high */
		} else {
			rtl_wr8 ( rtl, 0x765, 0x18 );
		}
		rtl_wr8 ( rtl, 0x76e, 0x4 );		/* wlan_act by PTA */
		wr8_mask ( rtl, 0x67, 0x20, 0x0 );	/* s0/s1 chosen by BT */
		wr8_mask ( rtl, 0x39, 0x8, 0x1 );
		rtl_wr8 ( rtl, 0x974, 0xff );
		wr8_mask ( rtl, 0x944, 0x3, 0x3 );
		rtl_wr8 ( rtl, 0x930, 0x77 );
	} else {
		if ( fw_ver ( rtl ) >= 0x180000 ) {
			if ( rtl_rd8 ( rtl, 0x765 ) != 0 ) {
				p[0] = 0;
				h2c ( rtl, 0x6e, 1, p );	/* GNT_BT low */
			}
		} else {
			/* Bluetooth calibrating (on this antenna, after power
			   on): Linux waits, up to 20 times 50 ms */
			for ( n = 0; n < ( rtl->open ? 4 : 20 ) && ( rtl_rd8 ( rtl, 0x49d ) & BIT ( 0 ) ); n++ )
				mdelay ( 50 );
			c->bt_cal_waits += n;
			if ( n )
				LOG ( "Bluetooth was calibrating: waited %d ms\n", n * 50 );
			rtl_wr8 ( rtl, 0x765, 0x0 );
		}
		if ( rtl_rd8 ( rtl, 0x76e ) != 0xc )
			rtl_wr8 ( rtl, 0x76e, 0xc );
		wr8_mask ( rtl, 0x67, 0x20, 0x1 );	/* s0/s1 chosen by WiFi */
	}
	if ( init ) {
		rtl_wr32 ( rtl, 0x4c, ( rtl_rd32 ( rtl, 0x4c ) | BIT ( 23 ) ) & ~BIT ( 24 ) );	/* antenna by 0x64 */
		wr8_mask ( rtl, 0x64, 0x1, 0x0 );	/* external switch main->S1, aux->S0 */
		p[0] = aux;				/* "antenna inverse" */
		p[1] = 0;				/* internal switch */
		h2c ( rtl, 0x65, 2, p );
	}
	switch ( path ) {
	case ANT_PATH_WIFI:
		rtl_wr32 ( rtl, 0x948, aux ? 0x280 : 0x0 );
		break;
	case ANT_PATH_BT:
		rtl_wr32 ( rtl, 0x948, aux ? 0x0 : 0x280 );
		break;
	default:
		rtl_wr32 ( rtl, 0x948, aux ? 0x80 : 0x200 );
		break;
	}
}

/* halbtc8723b1ant_ps_tdma ( off, type 8 ): no time slots for Bluetooth */
static void tdma_off ( struct rtl_dev *rtl ) {
	static const uint8_t p[5] = { 0x8, 0x0, 0x0, 0x0, 0x0 };
	h2c ( rtl, 0x60, 5, p );
	set_ant_path ( rtl, ANT_PATH_PTA, 0 );
}

/* halbtc8723b1ant_coex_table_with_type ( 0 ) */
static void coex_table_0 ( struct rtl_dev *rtl ) {
	rtl_wr32 ( rtl, 0x6c0, 0x55555555 );
	rtl_wr32 ( rtl, 0x6c4, 0x55555555 );
	rtl_wr32 ( rtl, 0x6c8, 0xffffff );
	rtl_wr8 ( rtl, 0x6cc, 0x3 );
}

/* ex_btc8723b1ant_power_on_setting (Linux: in _rtl8723be_init_mac) */
static void coex_power_on ( struct rtl_dev *rtl ) {
	struct rtl8723be *c = rtl->chip_priv;

	rtl_wr8 ( rtl, 0x67, 0x20 );
	rtl_wr16 ( rtl, 0x2, rtl_rd16 ( rtl, 0x2 ) | BIT ( 0 ) | BIT ( 1 ) );
	rtl_wr8 ( rtl, 0x765, 0x18 );			/* GRAN_BT = 1 */
	rtl_wr8 ( rtl, 0x76e, 0x4 );			/* WLAN_ACT = 0 */
	if ( c->ant_path == ANT_MAIN ) {
		rtl_wr32 ( rtl, 0x948, 0x280 );		/* S1 */
		rtl_wr8 ( rtl, 0x384, 0x0 );
	} else {
		rtl_wr32 ( rtl, 0x948, 0x0 );		/* S0, antenna inverse */
		rtl_wr8 ( rtl, 0x384, 0x1 );
	}
}

/* halbtc8723b1ant_init_hw_config ( wifi_only ), then
   halbtc8723b1ant_action_wifi_only */
static void coex_wifi_only ( struct rtl_dev *rtl ) {
	wr8_mask ( rtl, 0x550, 0x8, 0x1 );		/* TBTT interrupt */
	rtl_wr8 ( rtl, 0x790, 0x5 );
	rtl_wr8 ( rtl, 0x778, 0x1 );			/* counters */
	wr8_mask ( rtl, 0x40, 0x20, 0x1 );
	tdma_off ( rtl );
	set_ant_path ( rtl, ANT_PATH_WIFI, 1 );
	coex_table_0 ( rtl );

	coex_table_0 ( rtl );
	tdma_off ( rtl );
	set_ant_path ( rtl, ANT_PATH_PTA, 0 );
}

/* ---------------------------------------------------------------- the radio
   (hw.c: rtl8723be_hw_init after the firmware, with the parts of
   _rtl8723be_init_mac left for when the rings exist) */

/* rtl8723be_phy_set_txpower_level, without the per-rate differences
   (the PHY_REG_PG table: next) */
static void set_txpower ( struct rtl_dev *rtl, unsigned channel ) {
	struct rtl8723be *c = rtl->chip_priv;
	unsigned i = ( channel >= 1 && channel <= 14 ) ? channel - 1 : 0;
	uint8_t cck = c->pwr_cck[i];
	int ofdm = c->pwr_ht40[i] + c->pwr_ofdm_diff;
	int mcs = c->pwr_ht40[i] + c->pwr_ht20_diff;
	uint32_t o, m;

	if ( ofdm > MAX_POWER_INDEX )
		ofdm = MAX_POWER_INDEX;
	if ( mcs > MAX_POWER_INDEX )
		mcs = MAX_POWER_INDEX;
	if ( ofdm < 0 )
		ofdm = 0;
	if ( mcs < 0 )
		mcs = 0;
	if ( cck > MAX_POWER_INDEX )
		cck = MAX_POWER_INDEX;
	o = ofdm * 0x01010101u;
	m = mcs * 0x01010101u;
	rtl_set_bbreg ( rtl, RTXAGC_A_CCK1_MCS32, MASKBYTE1, cck );
	rtl_set_bbreg ( rtl, RTXAGC_B_CCK11_A_CCK2_11, 0xffffff00, cck * 0x010101u );
	rtl_set_bbreg ( rtl, RTXAGC_A_RATE18_06, MASKDWORD, o );
	rtl_set_bbreg ( rtl, RTXAGC_A_RATE54_24, MASKDWORD, o );
	rtl_set_bbreg ( rtl, RTXAGC_A_MCS03_MCS00, MASKDWORD, m );
	rtl_set_bbreg ( rtl, RTXAGC_A_MCS07_MCS04, MASKDWORD, m );
}

/* _rtl8723be_phy_sw_chnl_step_by_step: TX power, then RF_CHNLBW */
static void set_channel ( struct rtl_dev *rtl, unsigned channel ) {
	struct rtl8723be *c = rtl->chip_priv;

	set_txpower ( rtl, channel );
	c->rf_chnlval = ( c->rf_chnlval & 0xfffffc00 ) | channel;
	set_rfreg ( rtl, RF_CHNLBW, RFREG_OFFSET_MASK, c->rf_chnlval );
	mdelay ( 10 );
}

/* rtl8723be_phy_set_bw_mode_callback, rtl8723be_phy_rf6052_set_bandwidth:
   20 MHz */
static void set_bw20 ( struct rtl_dev *rtl ) {
	struct rtl8723be *c = rtl->chip_priv;

	rtl_wr8 ( rtl, REG_BWOPMODE, rtl_rd8 ( rtl, REG_BWOPMODE ) | BW_OPMODE_20MHZ );
	rtl_set_bbreg ( rtl, RFPGA0_RFMOD, BRFMOD, 0x0 );
	rtl_set_bbreg ( rtl, RFPGA1_RFMOD, BRFMOD, 0x0 );
	c->rf_chnlval = ( c->rf_chnlval & 0xfffff3ff ) | BIT ( 10 ) | BIT ( 11 );
	set_rfreg ( rtl, RF_CHNLBW, RFREG_OFFSET_MASK, c->rf_chnlval );
}

/* _rtl8723be_phy_lc_calibrate */
static void lc_calibrate ( struct rtl_dev *rtl ) {
	uint8_t tmp = rtl_rd8 ( rtl, 0xd03 );
	uint32_t rf_a_mode = 0;

	if ( tmp & 0x70 )
		rtl_wr8 ( rtl, 0xd03, tmp & 0x8f );
	else
		rtl_wr8 ( rtl, REG_TXPAUSE, 0xff );
	if ( tmp & 0x70 ) {
		rf_a_mode = get_rfreg ( rtl, 0x00, MASK12BITS );
		set_rfreg ( rtl, 0x00, MASK12BITS, ( rf_a_mode & 0x8ffff ) | 0x10000 );
	}
	get_rfreg ( rtl, 0x18, MASK12BITS );
	set_rfreg ( rtl, 0xb0, RFREG_OFFSET_MASK, 0xdfbe0 );
	set_rfreg ( rtl, 0x18, MASK12BITS, 0x8c0a );
	mdelay ( 50 );
	set_rfreg ( rtl, 0xb0, RFREG_OFFSET_MASK, 0xdffe0 );
	if ( tmp & 0x70 ) {
		rtl_wr8 ( rtl, 0xd03, tmp );
		set_rfreg ( rtl, 0x00, MASK12BITS, rf_a_mode );
	} else {
		rtl_wr8 ( rtl, REG_TXPAUSE, 0x00 );
	}
}

/* _rtl8723be_phy_rf6052_config_parafile, path A */
static void rf_config ( struct rtl_dev *rtl ) {
	uint32_t env = get_bbreg ( rtl, RFPGA0_XAB_RFINTERFACESW, BRFSI_RFENV );

	rtl_set_bbreg ( rtl, RFPGA0_XA_RFINTERFACEOE, BRFSI_RFENV << 16, 0x1 );
	udelay ( 1 );
	rtl_set_bbreg ( rtl, RFPGA0_XA_RFINTERFACEOE, BRFSI_RFENV, 0x1 );
	udelay ( 1 );
	rtl_set_bbreg ( rtl, RFPGA0_XA_HSSIPARAMETER2, B3WIREADDREAALENGTH, 0x0 );
	udelay ( 1 );
	rtl_set_bbreg ( rtl, RFPGA0_XA_HSSIPARAMETER2, B3WIREDATALENGTH, 0x0 );
	udelay ( 1 );
	config_table ( rtl, RTL8723BE_RADIOA_1TARRAY, RTL8723BE_RADIOA_1TARRAYLEN, T_RF );
	/* (rtl8723be_phy_config_rf_with_headerfile: Linux's RT_CID_819X_HP) */
	if ( rtl->did == 0x8176 && rtl->svid == 0x103c && rtl->smid == 0x1629 )
		table_write ( rtl, T_RF, 0x52, 0x7e4bd );
	rtl_set_bbreg ( rtl, RFPGA0_XAB_RFINTERFACESW, BRFSI_RFENV, env );
}

/* rtl8723be_phy_bb_config, _rtl8723be_phy_bb8723b_config_parafile */
static void bb_config ( struct rtl_dev *rtl ) {
	struct rtl8723be *c = rtl->chip_priv;
	uint8_t cap = c->crystal & 0x3f;

	rtl_wr16 ( rtl, REG_SYS_FUNC_EN, rtl_rd16 ( rtl, REG_SYS_FUNC_EN ) | BIT ( 13 ) | BIT ( 0 ) | BIT ( 1 ) );
	rtl_wr8 ( rtl, REG_RF_CTRL, RF_EN | RF_RSTB | RF_SDMRSTB );
	rtl_wr8 ( rtl, REG_SYS_FUNC_EN, FEN_PPLL | FEN_PCIEA | FEN_DIO_PCIE | FEN_BB_GLB_RSTN | FEN_BBRSTB );
	rtl_wr32 ( rtl, 0x4c, rtl_rd32 ( rtl, 0x4c ) | BIT ( 23 ) );
	rtl_wr8 ( rtl, REG_AFE_XTAL_CTRL + 1, 0x80 );
	rtl_wr32 ( rtl, 0x948, c->ant_path == ANT_MAIN ? 0x280 : 0x0 );	/* (antenna to BT) */
	config_table ( rtl, RTL8723BEPHY_REG_1TARRAY, RTL8723BEPHY_REG_1TARRAYLEN, T_BB );
	config_table ( rtl, RTL8723BEAGCTAB_1TARRAY, RTL8723BEAGCTAB_1TARRAYLEN, T_AGC );
	rtl_set_bbreg ( rtl, REG_MAC_PHY_CTRL, 0xfff000, cap | cap << 6 );
}

/* _rtl8723be_hw_configure */
static void hw_configure ( struct rtl_dev *rtl ) {
	struct rtl8723be *c = rtl->chip_priv;

	rtl_wr32 ( rtl, REG_RRSR, RATE_ALL_CCK | RATE_ALL_OFDM_AG );
	rtl_wr32 ( rtl, REG_ARFR0 + 4, 0xfffff000 );
	rtl_wr32 ( rtl, REG_ARFR1 + 4, 0x003ff000 );
	rtl_wr16 ( rtl, REG_FWHW_TXQ_CTRL, 0x1f00 );
	rtl_wr8 ( rtl, REG_AMPDU_MAX_TIME, 0x70 );
	rtl_wr16 ( rtl, REG_RL, 0x0707 );
	rtl_wr32 ( rtl, REG_DARFRC, 0x01000000 );
	rtl_wr32 ( rtl, REG_DARFRC + 4, 0x07060504 );
	rtl_wr32 ( rtl, REG_RARFRC, 0x01000000 );
	rtl_wr32 ( rtl, REG_RARFRC + 4, 0x07060504 );
	c->bcn_ctrl = 0x1d;
	rtl_wr8 ( rtl, REG_BCN_CTRL, c->bcn_ctrl );
	rtl_wr8 ( rtl, REG_TBTT_PROHIBIT + 1, 0xff );
	rtl_wr16 ( rtl, REG_NAV_PROT_LEN, 0x0040 );
	rtl_wr32 ( rtl, REG_FAST_EDCA_CTRL, 0x03086666 );
	rtl_wr8 ( rtl, REG_HT_SINGLE_AMPDU, 0x80 );
	rtl_wr8 ( rtl, REG_RX_PKT_LIMIT, 0x20 );
	rtl_wr8 ( rtl, REG_MAX_AGGR_NUM, 0x1f );
}

/* the baseband's counters (dm.c: rtl8723be_dm_false_alarm_counter_statistics):
   frame starts heard (CCA) and false alarms, OFDM and CCK, since the last
   reset; then reset them (and start the CCK ones counting) */
struct bb_counts { unsigned ofdm_cca, cck_cca, ofdm_fa, cck_fa; };
static void bb_counters ( struct rtl_dev *rtl, struct bb_counts *n ) {
	uint32_t v;

	if ( n ) {
		rtl_set_bbreg ( rtl, 0xc00, BIT ( 31 ), 1 );		/* hold */
		rtl_set_bbreg ( rtl, 0xd00, BIT ( 31 ), 1 );
		v = rtl_rd32 ( rtl, 0xcf0 );
		n->ofdm_fa = ( v & 0xffff ) + ( v >> 16 );
		v = rtl_rd32 ( rtl, 0xda0 );
		n->ofdm_cca = v & 0xffff;
		n->ofdm_fa += v >> 16;
		v = rtl_rd32 ( rtl, 0xda4 );
		n->ofdm_fa += ( v & 0xffff ) + ( v >> 16 );
		n->ofdm_fa += rtl_rd32 ( rtl, 0xda8 ) & 0xffff;
		rtl_set_bbreg ( rtl, 0xa2c, BIT ( 12 ), 1 );
		rtl_set_bbreg ( rtl, 0xa2c, BIT ( 14 ), 1 );
		n->cck_fa = rtl_rd8 ( rtl, 0xa5c ) | ( rtl_rd8 ( rtl, 0xa58 + 3 ) << 8 );
		v = rtl_rd32 ( rtl, 0xa60 );
		n->cck_cca = ( ( v & 0xff ) << 8 ) | ( ( v & 0xff00 ) >> 8 );
	}
	rtl_set_bbreg ( rtl, 0xc0c, BIT ( 31 ), 1 );			/* reset */
	rtl_set_bbreg ( rtl, 0xc0c, BIT ( 31 ), 0 );
	rtl_set_bbreg ( rtl, 0xd00, BIT ( 27 ), 1 );
	rtl_set_bbreg ( rtl, 0xd00, BIT ( 27 ), 0 );
	rtl_set_bbreg ( rtl, 0xc00, BIT ( 31 ), 0 );			/* release */
	rtl_set_bbreg ( rtl, 0xd00, BIT ( 31 ), 0 );
	rtl_set_bbreg ( rtl, 0xa2c, BIT ( 13 ) | BIT ( 12 ), 0 );
	rtl_set_bbreg ( rtl, 0xa2c, BIT ( 13 ) | BIT ( 12 ), 2 );
	rtl_set_bbreg ( rtl, 0xa2c, BIT ( 15 ) | BIT ( 14 ), 0 );
	rtl_set_bbreg ( rtl, 0xa2c, BIT ( 15 ) | BIT ( 14 ), 2 );
}

static void tx_ring_init ( struct rtl_dev *rtl, void *ring, unsigned n, uint32_t dma );

/* rtl8723be_dm_dig: the receiver's initial gain (0xc50). Too sensitive, near
   an access point or in a noisy place, and it's busy with noise when the
   frames come; too deaf, and they're missed. By the access point's signal,
   and the false alarms since the last time. Then
   rtl8723be_dm_cck_packet_detection_thresh. */
#define DIG_MIN		0x1e			/* (DM_DIG_MIN) */
#define DIG_MAX		0x5a
#define DIG_MAX_LINK	0x32			/* (DM_DIG_MAX_AP) */

static void dig_reset ( struct rtl8723be *c ) {	/* rtl_dm_diginit */
	c->igi = 0x20;				/* (table.c's 0xc50) */
	c->igi_min = c->igi_bad = DIG_MIN;
	c->igi_max = DIG_MAX;
	c->fa_hits = c->fa_recover = c->dig_linked = 0;
	c->cck_thresh = 0x83;
}

static void adapt ( struct rtl_dev *rtl, unsigned percent ) {
	struct rtl8723be *c = rtl->chip_priv;
	int rssi = percent, linked = percent != 0, low = DIG_MIN, igi = c->igi;
	struct bb_counts n;
	unsigned fa;
	uint8_t cck;

	bb_counters ( rtl, &n );
	c->fa_all = fa = n.ofdm_fa + n.cck_fa;
	if ( c->dig_off )
		return;
	c->igi_max = DIG_MAX;
	if ( linked ) {
		c->igi_max = rssi + 10 > DIG_MAX ? DIG_MAX : rssi + 10 < DIG_MIN ? DIG_MIN : rssi + 10;
		low = rssi - 12 < DIG_MIN ? DIG_MIN : rssi - 12 > DIG_MAX_LINK ? DIG_MAX_LINK : rssi - 12;
	}
	if ( fa > 10000 ) {			/* this gain is no good here: not below it for a while */
		if ( c->fa_hits != 3 )
			c->fa_hits++;
		if ( c->igi_bad < igi ) {
			c->igi_bad = igi;
			c->fa_hits = 1;
		}
		if ( c->fa_hits >= 3 ) {
			c->igi_min = c->igi_bad + 1 > c->igi_max ? c->igi_max : c->igi_bad + 1;
			c->fa_recover = 3600;
		}
	} else if ( c->fa_recover ) {
		c->fa_recover--;
	} else if ( c->fa_hits < 3 ) {
		if ( c->igi_bad - 1 < low ) {
			c->igi_bad = c->igi_min = low;
		} else {
			c->igi_bad--;
			c->igi_min = c->igi_bad + 1;
		}
	} else {
		c->fa_hits = 0;
	}
	if ( c->igi_min > c->igi_max )
		c->igi_min = c->igi_max;

	if ( linked && ! c->dig_linked ) {
		igi = rssi <= DIG_MAX_LINK ? rssi : DIG_MAX_LINK;
		c->fa_hits = 0;
	} else if ( linked ) {
		igi += fa > 0x400 ? 4 : fa > 0x300 ? 2 : fa < 0x200 ? -2 : 0;	/* (DM_DIG_FA_TH2, 1, 0) */
	} else if ( c->dig_linked ) {
		igi = c->igi_min;
	} else {
		igi += fa > 10000 ? 4 : fa > 8000 ? 2 : fa < 500 ? -2 : 0;
	}
	if ( igi > c->igi_max )
		igi = c->igi_max;
	if ( igi < c->igi_min )
		igi = c->igi_min;
	if ( igi != c->igi )
		rtl_set_bbreg ( rtl, 0xc50, 0x7f, igi );
	c->igi = igi;
	c->dig_linked = linked;

	cck = ( linked && rssi > 25 ) ? 0xcd : ( linked && rssi > 10 ) || n.cck_fa > 1000 ? 0x83 : 0x40;
	if ( cck != c->cck_thresh )
		rtl_set_bbreg ( rtl, RCCK0_CCA, 0x00ff0000, cck );
	c->cck_thresh = cck;
}

#define RECEIVE_CONFIG	( RCR_APPFCS | RCR_APP_MIC | RCR_APP_ICV | RCR_APP_PHYST_RXFF | RCR_HTC_LOC_CTRL | \
			  RCR_AMF | RCR_ACF | RCR_ADF | RCR_AICV | RCR_AB | RCR_AM | RCR_APM )	/* (sw.c) */
#define TRANSMIT_CONFIG	( CFENDFORM | BIT ( 15 ) | BIT ( 24 ) | BIT ( 25 ) )

static int start ( struct rtl_dev *rtl ) {
	struct rtl8723be *c = rtl->chip_priv;
	uint32_t rcr;
	uint8_t b;

	/* (_rtl8723be_init_mac, after the TX buffer list: the receive and
	   transmit set-up and the rings. Only the management and best-effort
	   rings are used; the others point at the best-effort one.) */
	rtl_wr32 ( rtl, REG_RCR, RECEIVE_CONFIG );
	rtl_wr16 ( rtl, REG_RXFLTMAP2, 0xffff );
	rtl_wr32 ( rtl, REG_TCR, TRANSMIT_CONFIG );
	/* the queues not used (beacon, VO, VI, BK, high) each get a ring of
	   their own, empty (2 entries, own clear): never one of ours, which
	   the chip's other engines would then work on too (the beacon
	   engine did: HISR's beacon-sent bit) */
	{
		static const uint16_t spare[5] = { REG_BCNQ_DESA, REG_VOQ_DESA, REG_VIQ_DESA, REG_BKQ_DESA, REG_HQ_DESA };
		unsigned i;
		if ( ! c->spare_rings && ! ( c->spare_rings = rtl_pages ( 5 * 2 * 64 ) ) )
			return -ENOMEM;
		memset ( c->spare_rings, 0, 5 * 2 * 64 );
		for ( i = 0; i < 5; i++ ) {
			uint8_t *r = ( uint8_t * ) c->spare_rings + i * 2 * 64;
			tx_ring_init ( rtl, r, 2, rtl_bus ( r ) );
			rtl_wr32 ( rtl, spare[i], rtl_bus ( r ) );
		}
	}
	rtl_wr32 ( rtl, REG_MGQ_DESA, rtl->tx[RTL_Q_MGMT].dma );
	rtl_wr32 ( rtl, REG_BEQ_DESA, rtl->tx[RTL_Q_BE].dma );
	rtl_wr32 ( rtl, REG_RX_DESA, rtl->rx_dma );
	rtl_wr8 ( rtl, REG_PCIE_CTRL_REG + 3, rtl_rd8 ( rtl, REG_PCIE_CTRL_REG + 3 ) | 0x77 );
	rtl_wr32 ( rtl, REG_INT_MIG, 0 );
	rtl_wr32 ( rtl, REG_MCUTST_1, 0x0 );
	rtl_wr8 ( rtl, REG_SECONDARY_CCA_CTRL, 0x3 );
	coex_power_on ( rtl );

	/* rtl8723be_phy_mac_config */
	c->h2c_box = 0;
	config_table ( rtl, RTL8723BEMAC_1T_ARRAY, RTL8723BEMAC_1T_ARRAYLEN, T_MAC );
	rtl_wr8 ( rtl, 0x04ca, 0x0b );
	rcr = rtl_rd32 ( rtl, REG_RCR ) & ~( RCR_ACRC32 | RCR_AICV );
	rtl_wr32 ( rtl, REG_RCR, rcr );

	bb_config ( rtl );
	rf_config ( rtl );
	c->rf_chnlval = ( get_rfreg ( rtl, RF_CHNLBW, RFREG_OFFSET_MASK ) & 0xfff03ff ) | BIT ( 10 ) | BIT ( 11 );
	hw_configure ( rtl );
	rtl_wr32 ( rtl, REG_CAMCMD, BIT ( 31 ) | BIT ( 30 ) );	/* (rtl_cam_reset_all_entry) */
	rtl_wr8 ( rtl, REG_SECCFG, 0 );				/* (no hardware encryption) */

	coex_wifi_only ( rtl );					/* (rtl8723be_bt_hw_init) */
	rtl_set_bbreg ( rtl, 0x92c, MASKDWORD, 0x1 );		/* (rtl8723be_phy_set_rfpath_switch ( 1 )) */
	/* (Linux calibrates IQ only on two-antenna cards; not yet here) */
	lc_calibrate ( rtl );
	rtl_wr8 ( rtl, REG_NAV_UPPER, ( 30000 + 127 ) / 128 );

	/* receive on: RX DMA, then the PCIe DMA */
	b = rtl_rd8 ( rtl, REG_RXDMA_CONTROL );
	if ( b & BIT ( 2 ) )
		rtl_wr8 ( rtl, REG_RXDMA_CONTROL, b & ~BIT ( 2 ) );
	rtl_wr8 ( rtl, REG_PCIE_CTRL_REG + 1, 0 );
	rtl_wr32 ( rtl, REG_HIMR, 0 );				/* (polled) */
	rtl_wr32 ( rtl, REG_HIMRE, 0 );
	set_bw20 ( rtl );

	/* rtl8723be_phy_set_rf_on: the switching regulator, a baseband
	   reset pulse, TX unpaused. Linux runs it when it leaves inactive
	   power save, which here never happens: without it the baseband hears
	   nothing at all (no CCA, no false alarms; found on the hardware). */
	rtl_wr8 ( rtl, REG_SPS0_CTRL, 0x2b );
	rtl_wr8 ( rtl, REG_SYS_FUNC_EN, 0xe3 );
	rtl_wr8 ( rtl, REG_SYS_FUNC_EN, 0xe2 );
	rtl_wr8 ( rtl, REG_SYS_FUNC_EN, 0xe3 );
	rtl_wr8 ( rtl, REG_TXPAUSE, 0x00 );

	dig_reset ( c );
	bb_counters ( rtl, NULL );			/* (counting from now) */
	return 0;
}

/* HW_VAR_ETHER_ADDR */
static void set_mac ( struct rtl_dev *rtl, const uint8_t *mac ) {
	unsigned i;
	for ( i = 0; i < ETH_ALEN; i++ )
		rtl_wr8 ( rtl, REG_MACID + i, mac[i] );
}

/* rtlwifi/wifi.h: rate sets */
#define RATR_INX_WIRELESS_NGB		0
#define RATR_INX_WIRELESS_GB		4
#define RATR_INX_WIRELESS_B		6
#define H2C_8723B_MSRRPT		0x01
#define H2C_8723B_RA_MASK		0x40
#define H2C_RSSIBE_REPORT		0x42

/* HW_VAR_BSSID, _rtl8723be_set_media_status (station: linked or not),
   then the firmware's side (rtl8723be_set_fw_media_status_rpt_cmd,
   rtl8723be_update_hal_rate_mask for MAC ID 0, the access point): its
   rate adaptation picks the data rate from the rates it has, with
   fallback on retries */
static void set_link ( struct rtl_dev *rtl, const uint8_t *bssid ) {
	struct rtl8723be *c = rtl->chip_priv;
	static const uint8_t none[ETH_ALEN];
	uint8_t msr = rtl_rd8 ( rtl, MSR ) & 0xfc;
	uint8_t p[7];
	uint32_t mask;
	unsigned i;

	for ( i = 0; i < ETH_ALEN; i++ )
		rtl_wr8 ( rtl, REG_BSSID + i, bssid ? bssid[i] : none[i] );
	/* (_rtl8723be_stop_tx_beacon, _rtl8723be_enable_bcn_sub_func: a
	   station sends no beacons) */
	rtl_wr8 ( rtl, REG_FWHW_TXQ_CTRL + 2, rtl_rd8 ( rtl, REG_FWHW_TXQ_CTRL + 2 ) & ~BIT ( 6 ) );
	rtl_wr8 ( rtl, REG_TBTT_PROHIBIT + 1, 0x64 );
	rtl_wr8 ( rtl, REG_TBTT_PROHIBIT + 2, rtl_rd8 ( rtl, REG_TBTT_PROHIBIT + 2 ) & ~BIT ( 0 ) );
	c->bcn_ctrl &= ~BIT ( 1 );
	rtl_wr8 ( rtl, REG_BCN_CTRL, c->bcn_ctrl );
	rtl_wr8 ( rtl, MSR, msr | ( bssid ? MSR_INFRA : MSR_NOLINK ) );
	rtl_wr8 ( rtl, REG_BCNTCFG + 1, 0x66 );

	p[0] = bssid ? 1 : 0;			/* connected; MAC ID 0 */
	p[1] = 0;
	p[2] = 0;
	h2c ( rtl, H2C_8723B_MSRRPT, 3, p );
	c->rssi_pct = 0;
	if ( ! bssid )
		return;

	/* HW_VAR_BASIC_RATE: our ACKs at rates every access point hears well
	   (1, 2, 5.5, 11, 6, 12, 24 Mbps, those it has), not up to 54 */
	mask = ( rtl->link_rates & 0x15f ) | 0x01;
	rtl_wr8 ( rtl, REG_RRSR, mask & 0xff );
	rtl_wr8 ( rtl, REG_RRSR + 1, ( mask >> 8 ) & 0xff );
	for ( i = 0; mask > 1; mask >>= 1 )
		i++;
	rtl_wr8 ( rtl, REG_INIRTS_RATE_SEL, i );

	mask = rtl->link_rates;
	if ( rtl->link_ht ) {			/* (WIRELESS_MODE_N_24G, one stream, 20 MHz) */
		c->ratr_index = RATR_INX_WIRELESS_NGB;
		mask &= 0x000ff005;
		p[1] = 1 | ( rtl->link_sgi ? 0x80 : 0x00 );
	} else if ( mask & 0xff0 ) {		/* (WIRELESS_MODE_G: no 2 and 11 Mbps, as Linux) */
		c->ratr_index = RATR_INX_WIRELESS_GB;
		mask &= 0x00000ff5;
		p[1] = 6;			/* (_rtl8723be_mrate_idx_to_arfr_id) */
	} else {				/* (WIRELESS_MODE_B) */
		c->ratr_index = RATR_INX_WIRELESS_B;
		mask &= ( mask & 0x0000000c ) ? 0x0000000d : 0x0000000f;
		p[1] = 8;
	}
	c->ra_mask = mask;
	p[0] = 0;				/* MAC ID */
	p[2] = 0;				/* 20 MHz; bandwidth updated */
	p[3] = mask;
	p[4] = mask >> 8;
	p[5] = mask >> 16;
	p[6] = mask >> 24;
	h2c ( rtl, H2C_8723B_RA_MASK, 7, p );
	c->bcn_ctrl |= BIT ( 3 );		/* (_rtl8723be_set_bcn_ctrl_reg ( BIT ( 3 ), 0 ): sync to its beacons) */
	rtl_wr8 ( rtl, REG_BCN_CTRL, c->bcn_ctrl );
}

/* the access point's signal for the rate adaptation (rtl8723be_dm_check_rssi_monitor) */
static void rssi_report ( struct rtl_dev *rtl, unsigned percent ) {
	struct rtl8723be *c = rtl->chip_priv;
	uint8_t p[3] = { 0, 0x20, percent };

	c->rssi_pct = percent;
	h2c ( rtl, H2C_RSSIBE_REPORT, 3, p );
}

/* HW_VAR_SLOT_TIME */
static void set_slot ( struct rtl_dev *rtl, int short_slot ) {
	rtl_wr8 ( rtl, REG_SLOT, short_slot ? 9 : 20 );
}

/* ---------------------------------------------------------------- descriptors
   (trx.c, trx.h: the "old" flow, descriptors in the ring) */

static void rx_desc_init ( struct rtl_dev *rtl, void *desc, uint32_t buf, unsigned len, int last ) {
	__le32 *d = desc;

	memset ( d, 0, RX_DESC_SIZE );
	set_rx_desc_buff_addr ( d, buf );
	set_rx_desc_pkt_len ( d, len );
	if ( last )
		set_rx_desc_eor ( d, 1 );
	__asm__ __volatile__ ( "" : : : "memory" );
	set_rx_desc_own ( d, 1 );
}

/* rtl8723be_rx_query_desc, _rtl8723be_query_rxphystatus (the signal) */
static int rx_desc_query ( struct rtl_dev *rtl, void *desc, const uint8_t *buf, struct rtl_rx *rx ) {
	static const uint16_t rates[12] = { 10, 20, 55, 110, 60, 90, 120, 180, 240, 360, 480, 540 };
	volatile __le32 *vd = desc;
	__le32 d[RX_DESC_SIZE / 4];
	unsigned rate, i;

	if ( le32_to_cpu ( vd[0] ) & BIT ( 31 ) )		/* (own: the hardware's) */
		return 0;
	__asm__ __volatile__ ( "" : : : "memory" );
	for ( i = 0; i < RX_DESC_SIZE / 4; i++ )
		d[i] = vd[i];
	rx->len = get_rx_desc_pkt_len ( d );
	rx->offset = get_rx_desc_drv_info_size ( d ) * RX_DRV_INFO_SIZE_UNIT + ( get_rx_desc_shift ( d ) & 0x03 );
	rx->error = get_rx_desc_crc32 ( d ) || get_rx_desc_icv ( d );
	rx->report = !! get_rx_status_desc_rpt_sel ( d );
	rate = get_rx_desc_rxmcs ( d );
	rx->rate = ( ! get_rx_desc_rxht ( d ) && rate < 12 ) ? rates[rate] : 0;
	if ( get_rx_desc_physt ( d ) && get_rx_desc_drv_info_size ( d ) ) {
		const struct phy_status_rpt *ph = ( const void * ) buf;
		if ( RX_HAL_IS_CCK_RATE ( rate ) && ! get_rx_desc_rxht ( d ) ) {
			uint8_t agc = ph->cck_agc_rpt_ofdm_cfosho_a;
			int vga = agc & 0x1f;
			switch ( ( agc & 0xe0 ) >> 5 ) {
			case 6: rx->signal = -34 - 2 * vga; break;
			case 4: rx->signal = -14 - 2 * vga; break;
			case 1: rx->signal = 6 - 2 * vga; break;
			case 0: rx->signal = 16 - 2 * vga; break;
			}
		} else {
			rx->signal = ( ( ph->cck_sig_qual_ofdm_pwdb_all >> 1 ) & 0x7f ) - 110;
		}
	}
	return 1;
}

static void tx_ring_init ( struct rtl_dev *rtl, void *ring, unsigned n, uint32_t dma ) {
	unsigned i;
	for ( i = 0; i < n; i++ )
		set_tx_desc_next_desc_address ( ( __le32 * ) ( ( uint8_t * ) ring + i * 64 ),
						dma + ( ( i + 1 ) % n ) * 64 );
}

/* rtl8723be_tx_fill_desc for one whole frame: at the rate given (no
   fallback), or (rate 0) at the firmware's, with fallback; hardware
   sequence numbers, no encryption (net80211's); then the own bit
   (rtl_pci_tx) */
static void tx_desc_fill ( struct rtl_dev *rtl, void *desc, enum rtl_queue q,
			   const void *data, unsigned len, unsigned rate ) {
	static const uint16_t rates[12] = { 10, 20, 55, 110, 60, 90, 120, 180, 240, 360, 480, 540 };
	const uint8_t *f = data;
	__le32 *d = desc;
	uint32_t next = le32_to_cpu ( d[12] );
	unsigned hw_rate = 0, i;

	struct rtl8723be *c = rtl->chip_priv;
	int fw_rate = ( rate == 0 );		/* (the firmware's rate adaptation) */

	for ( i = 0; i < 20; i++ )		/* (the mask's bit = the descriptor's rate code) */
		if ( ( i < 12 && rates[i] == rate ) || ( fw_rate && ( c->ra_mask & ( 1u << i ) ) ) )
			hw_rate = i;			/* (firmware's: start at the highest) */
	memset ( d, 0, TX_DESC_SIZE );
	set_tx_desc_next_desc_address ( d, next );
	set_tx_desc_offset ( d, USB_HWDESC_HEADER_LEN );
	set_tx_desc_tx_rate ( d, hw_rate );
	set_tx_desc_seq ( d, ( f[22] | ( f[23] << 8 ) ) >> 4 );
	set_tx_desc_data_bw ( d, 0 );
	if ( fw_rate && rtl->link_sgi )
		set_tx_desc_data_shortgi ( d, 1 );
	set_tx_desc_pkt_size ( d, len );
	set_tx_desc_queue_sel ( d, q == RTL_Q_MGMT ? QSLT_MGNT : QSLT_BE );
	set_tx_desc_data_rate_fb_limit ( d, 0x1f );
	set_tx_desc_rts_rate_fb_limit ( d, 0xf );
	set_tx_desc_disable_fb ( d, ! fw_rate );
	set_tx_desc_use_rate ( d, ! fw_rate );
	set_tx_desc_first_seg ( d, 1 );
	set_tx_desc_last_seg ( d, 1 );
	set_tx_desc_tx_buffer_size ( d, len );
	set_tx_desc_tx_buffer_address ( d, rtl_bus ( data ) );
	set_tx_desc_rate_id ( d, fw_rate ? c->ratr_index : 0 );	/* (ratr_index; MAC ID 0: the access point) */
	set_tx_desc_macid ( d, 0 );
	if ( ( f[0] & 0x8c ) != 0x88 ) {			/* (not QoS data) */
		set_tx_desc_hwseq_en ( d, 1 );
		set_tx_desc_hwseq_sel ( d, 0 );
	}
	if ( f[4] & 0x01 )					/* (group address) */
		set_tx_desc_bmc ( d, 1 );
	__asm__ __volatile__ ( "" : : : "memory" );
	set_tx_desc_own ( d, 1 );
}

static int tx_desc_done ( struct rtl_dev *rtl, void *desc ) {
	volatile __le32 *d = desc;
	return ! ( le32_to_cpu ( d[0] ) & BIT ( 31 ) );
}

/* rtl8723be_tx_polling */
static void tx_kick ( struct rtl_dev *rtl, enum rtl_queue q ) {
	rtl_wr16 ( rtl, REG_PCIE_CTRL_REG, BIT ( q == RTL_Q_MGMT ? LINUX_MGNT_QUEUE : LINUX_BE_QUEUE ) );
}

/* VMMOD rtlwifi args, for trying things on the hardware:
     rd=ADDR          a register (32 bits)       wr=ADDR,VALUE   wr8=ADDR,VALUE
     rf=REG           an RF register             rfw=REG,VALUE
     ant=wifi|bt|pta  where the shared antenna goes (halbtc8723b1ant_set_ant_path)
     cca              the baseband's counters since the last cca, then reset
   (numbers in hex) */
/* Linux's ant_sel: some laptops' cards say the wrong antenna in their
   efuse (or have only the other one wired). Hearing beacons is no proof of
   the right one: a strong access point is heard without any. */
static int antenna ( struct rtl_dev *rtl, int which ) {
	struct rtl8723be *c = rtl->chip_priv;

	if ( which >= 0 ) {
		c->ant_path = which ? ANT_AUX : ANT_MAIN;
		if ( rtl->open ) {			/* (as start does) */
			rtl_wr8 ( rtl, 0x384, which ? 0x1 : 0x0 );
			coex_wifi_only ( rtl );
		}
	}
	return c->ant_path == ANT_AUX;
}

static int control ( struct rtl_dev *rtl, char *buf, unsigned len ) {
	uint32_t a, v;
	const char *p;

	if ( strncmp ( buf, "rd=", 3 ) == 0 && rtl_hex ( buf + 3, &a ) ) {
		snprintf ( buf, len, "%04x: %08x", a, rtl_rd32 ( rtl, a & ~3u ) );
		return 0;
	}
	if ( ( strncmp ( buf, "wr=", 3 ) == 0 || strncmp ( buf, "wr8=", 4 ) == 0 ) &&
	     ( p = rtl_hex ( buf + ( buf[2] == '8' ? 4 : 3 ), &a ) ) && *p == ',' && rtl_hex ( p + 1, &v ) ) {
		if ( buf[2] == '8' )
			rtl_wr8 ( rtl, a, v );
		else
			rtl_wr32 ( rtl, a & ~3u, v );
		snprintf ( buf, len, "%04x: %08x", a & ~3u, rtl_rd32 ( rtl, a & ~3u ) );
		return 0;
	}
	if ( strncmp ( buf, "rf=", 3 ) == 0 && rtl_hex ( buf + 3, &a ) ) {
		snprintf ( buf, len, "RF %02x: %05x", a & 0xff, get_rfreg ( rtl, a, RFREG_OFFSET_MASK ) );
		return 0;
	}
	if ( strncmp ( buf, "rfw=", 4 ) == 0 && ( p = rtl_hex ( buf + 4, &a ) ) && *p == ',' && rtl_hex ( p + 1, &v ) ) {
		set_rfreg ( rtl, a, RFREG_OFFSET_MASK, v );
		snprintf ( buf, len, "RF %02x: %05x", a & 0xff, get_rfreg ( rtl, a, RFREG_OFFSET_MASK ) );
		return 0;
	}
	if ( strncmp ( buf, "ant=", 4 ) == 0 ) {
		int path = strcmp ( buf + 4, "wifi" ) == 0 ? ANT_PATH_WIFI : strcmp ( buf + 4, "bt" ) == 0 ? ANT_PATH_BT :
			   strcmp ( buf + 4, "pta" ) == 0 ? ANT_PATH_PTA : -1;
		if ( path < 0 )
			return snprintf ( buf, len, "ant=wifi, ant=bt or ant=pta" ), 1;
		set_ant_path ( rtl, path, 0 );
		snprintf ( buf, len, "antenna: 0x948 %08x, 0x765 %02x, 0x67 %02x, 0x76e %02x", rtl_rd32 ( rtl, 0x948 ),
			   rtl_rd8 ( rtl, 0x765 ), rtl_rd8 ( rtl, 0x67 ), rtl_rd8 ( rtl, 0x76e ) );
		return 0;
	}
	if ( strcmp ( buf, "dig=0" ) == 0 || strcmp ( buf, "dig=1" ) == 0 ) {
		struct rtl8723be *c = rtl->chip_priv;
		c->dig_off = buf[4] == '0';
		if ( rtl->open ) {
			dig_reset ( c );
			rtl_set_bbreg ( rtl, 0xc50, 0x7f, c->igi );
			rtl_set_bbreg ( rtl, RCCK0_CCA, 0x00ff0000, c->cck_thresh );
		}
		snprintf ( buf, len, "Sensitivity: %s", c->dig_off ? "fixed." : "adapted to the noise." );
		return 0;
	}
	if ( strcmp ( buf, "cca" ) == 0 ) {
		struct bb_counts n;
		bb_counters ( rtl, &n );
		snprintf ( buf, len, "since the last cca: OFDM CCA %u, false alarms %u; CCK CCA %u, false alarms %u",
			   n.ofdm_cca, n.ofdm_fa, n.cck_cca, n.cck_fa );
		return 0;
	}
	if ( strcmp ( buf, "help" ) == 0 ) {
		snprintf ( buf, len, "rtlwifi (RTL8723BE): rd=ADDR, wr=ADDR,VAL, wr8=ADDR,VAL, rf=REG, rfw=REG,VAL,"
			   " ant=wifi|bt|pta, cca (hex numbers), antenna=main|aux|auto, dig=0|1" );
		return 0;
	}
	return -1;
}

/* ---------------------------------------------------------------- VMMOD rtlwifi */

static int status ( struct rtl_dev *rtl, char *buf, unsigned len ) {
	struct rtl8723be *c = rtl->chip_priv;
	static const char *const packages[] = { "default", "default", "default", "default",
						"TFBGA79", "TFBGA90", "QFN68", "TFBGA80" };
	int n = 0;

#define ADD( ... ) do {								\
		if ( ( unsigned ) n + 1 < len )					\
			n += snprintf ( buf + n, len - n, __VA_ARGS__ );	\
		if ( len && ( unsigned ) n >= len )				\
			n = len - 1;						\
	} while ( 0 )

	ADD ( "\r\n  chip: RTL8723B%s, cut %c, %s, package %s, crystal %02x%s",
	      ( c->version & CHIP_8723B ) == CHIP_8723B ? "" : " (unrecognised)",
	      'A' + ( int ) ( ( c->version & CHIP_VER_RTL_MASK ) >> 12 ),
	      ( c->version & CHIP_VENDOR_SMIC ) ? "SMIC" : "TSMC", packages[c->package], c->crystal,
	      c->mac_was_on ? "; was running at load" : "" );
	ADD ( "\r\n  antennas: %s, %s path; Bluetooth %s (efuse 0xc3 = %02x)",
	      c->ant_num == ANT_X1 ? "one (shared with Bluetooth)" : "two",
	      c->ant_path == ANT_AUX ? "aux" : "main",
	      c->btcoexist ? "on this card" : "absent", c->bt_setting );
	ADD ( "\r\n  TX power index: CCK %u/%u/%u, HT40 %u/%u/%u (channels 1, 6, 11), OFDM %+d, HT20 %+d",
	      c->pwr_cck[0], c->pwr_cck[5], c->pwr_cck[10], c->pwr_ht40[0], c->pwr_ht40[5], c->pwr_ht40[10],
	      c->pwr_ofdm_diff, c->pwr_ht20_diff );
	if ( rtl->powered )
		ADD ( "\r\n  registers: CR %04x, SYS_CFG %08x, SYS_FUNC_EN %04x, APS_FSMCO %08x, MCUFWDL %08x",
		      rtl_rd16 ( rtl, REG_CR ), rtl_rd32 ( rtl, REG_SYS_CFG ), rtl_rd16 ( rtl, REG_SYS_FUNC_EN ),
		      rtl_rd32 ( rtl, REG_APS_FSMCO ), rtl_rd32 ( rtl, REG_MCUFWDL ) );
	if ( rtl->open )
		ADD ( "\r\n  radio registers: RCR %08x, MSR %02x, RF 0x18 %05x, antenna 0x948 %08x 0x92c %08x,"
		      " BT grant 0x765 %02x, 0x67 %02x, 0x76e %02x; firmware commands lost %u, waits for Bluetooth %u",
		      rtl_rd32 ( rtl, REG_RCR ), rtl_rd8 ( rtl, MSR ), c->rf_chnlval, rtl_rd32 ( rtl, 0x948 ),
		      rtl_rd32 ( rtl, 0x92c ), rtl_rd8 ( rtl, 0x765 ), rtl_rd8 ( rtl, 0x67 ), rtl_rd8 ( rtl, 0x76e ),
		      c->h2c_lost, c->bt_cal_waits );
	if ( rtl->open )
		ADD ( "\r\n  sensitivity: gain %02x%s, CCK threshold %02x; false alarms in the last 2 s: %u",
		      rtl_rd32 ( rtl, 0xc50 ) & 0x7f, c->dig_off ? " (dig=0)" : "", c->cck_thresh, c->fa_all );
	if ( rtl->linked )
		ADD ( "\r\n  rate adaptation (firmware): rates %05x (set %u), signal told it %u%%",
		      c->ra_mask, c->ratr_index, c->rssi_pct );
	return n;
#undef ADD
}

const struct rtl_chip rtl8723be_chip = {
	.name = "RTL8723BE",
	.firmware = firmware,
	.efuse = &efuse,
	.priv_size = sizeof ( struct rtl8723be ),
	.ht = 1,
	.read_version = read_version,
	.efuse_power = efuse_power,
	.read_info = read_info,
	.power_on = power_on,
	.power_off = power_off,
	.load_fw = load_fw,
	.status = status,
	.rx_desc_size = RX_DESC_SIZE,
	.tx_desc_size = 64,				/* (struct rtl_tx_desc) */
	.rx_desc_init = rx_desc_init,
	.rx_desc_query = rx_desc_query,
	.tx_ring_init = tx_ring_init,
	.tx_desc_fill = tx_desc_fill,
	.tx_desc_done = tx_desc_done,
	.tx_kick = tx_kick,
	.start = start,
	.set_channel = set_channel,
	.set_link = set_link,
	.rssi_report = rssi_report,
	.set_slot = set_slot,
	.set_mac = set_mac,
	.antenna = antenna,
	.adapt = adapt,
	.control = control,
	.quiesce = quiesce,
	.dma_hung = dma_hung,
	.snapshot = snapshot,
};
