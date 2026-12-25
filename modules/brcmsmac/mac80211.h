/* mac80211.h: what brcmsmac uses of Linux's <linux/ieee80211.h>,
   <net/cfg80211.h> and <net/mac80211.h> (from linux.h). Values that go on
   the air are the standard's; the rest only has to agree with linux.c. */
#ifndef VMD_MAC80211_H
#define VMD_MAC80211_H

/* ---- <linux/ieee80211.h> */
#define FCS_LEN 4
#define WLAN_PMKID_LEN 16
#define IEEE80211_FCTL_FTYPE 0x000c
#define IEEE80211_FCTL_STYPE 0x00f0
#define IEEE80211_FCTL_MOREFRAGS 0x0400
#define IEEE80211_FTYPE_MGMT 0x0000
#define IEEE80211_FTYPE_CTL 0x0004
#define IEEE80211_FTYPE_DATA 0x0008
#define IEEE80211_STYPE_BEACON 0x0080
#define IEEE80211_STYPE_PROBE_RESP 0x0050
#define IEEE80211_STYPE_PSPOLL 0x00a0
#define IEEE80211_STYPE_RTS 0x00b0
#define IEEE80211_STYPE_CTS 0x00c0
#define IEEE80211_STYPE_QOS_DATA 0x0080
#define IEEE80211_MAX_SSID_LEN 32
#define IEEE80211_NUM_ACS 4
#define IEEE80211_NUM_TIDS 16
#define IEEE80211_HT_MCS_MASK_LEN 10
#define IEEE80211_HT_MCS_TX_DEFINED 0x01
#define IEEE80211_HT_CAP_GRN_FLD 0x0010
#define IEEE80211_HT_CAP_SGI_20 0x0020
#define IEEE80211_HT_CAP_SGI_40 0x0040
#define IEEE80211_HT_AMPDU_PARM_FACTOR 0x03
#define IEEE80211_HT_MAX_AMPDU_FACTOR 13
#define IEEE80211_HT_MAX_AMPDU_8K 0
#define IEEE80211_HT_MAX_AMPDU_16K 1
#define IEEE80211_HT_MAX_AMPDU_32K 2
#define IEEE80211_HT_MAX_AMPDU_64K 3
#define IEEE80211_HT_OP_MODE_PROTECTION 0x0003
#define IEEE80211_HT_OP_MODE_NON_GF_STA_PRSNT 0x0004
#define IEEE80211_HT_OP_MODE_NON_HT_STA_PRSNT 0x0010
#define IEEE80211_QOS_CTL_TID_MASK 0x000f

struct ieee80211_hdr {
	__le16 frame_control, duration_id;
	u8 addr1[6], addr2[6], addr3[6];
	__le16 seq_ctrl;
	u8 addr4[6];
} __packed __aligned(2);
struct ieee80211_rts { __le16 frame_control, duration; u8 ra[6], ta[6]; } __packed __aligned(2);
struct ieee80211_cts { __le16 frame_control, duration; u8 ra[6]; } __packed __aligned(2);

#define LX_FC(n, mask, v) static inline bool n(__le16 fc) { return (fc & (mask)) == (v); }
#define LX_TS (IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)
LX_FC(ieee80211_is_mgmt, IEEE80211_FCTL_FTYPE, IEEE80211_FTYPE_MGMT)
LX_FC(ieee80211_is_ctl, IEEE80211_FCTL_FTYPE, IEEE80211_FTYPE_CTL)
LX_FC(ieee80211_is_data, IEEE80211_FCTL_FTYPE, IEEE80211_FTYPE_DATA)
LX_FC(ieee80211_is_beacon, LX_TS, IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_BEACON)
LX_FC(ieee80211_is_probe_resp, LX_TS, IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_PROBE_RESP)
LX_FC(ieee80211_is_pspoll, LX_TS, IEEE80211_FTYPE_CTL | IEEE80211_STYPE_PSPOLL)
LX_FC(ieee80211_is_rts, LX_TS, IEEE80211_FTYPE_CTL | IEEE80211_STYPE_RTS)
LX_FC(ieee80211_is_cts, LX_TS, IEEE80211_FTYPE_CTL | IEEE80211_STYPE_CTS)
LX_FC(ieee80211_is_data_qos, IEEE80211_FCTL_FTYPE | IEEE80211_STYPE_QOS_DATA, IEEE80211_FTYPE_DATA | IEEE80211_STYPE_QOS_DATA)
static inline bool ieee80211_has_morefrags(__le16 fc) { return fc & IEEE80211_FCTL_MOREFRAGS; }

struct ieee80211_mcs_info { u8 rx_mask[IEEE80211_HT_MCS_MASK_LEN]; __le16 rx_highest; u8 tx_params, reserved[3]; } __packed;

/* ---- <net/cfg80211.h>, <net/regulatory.h> */
enum nl80211_band { NL80211_BAND_2GHZ, NL80211_BAND_5GHZ, NUM_NL80211_BANDS };
enum nl80211_iftype { NL80211_IFTYPE_UNSPECIFIED, NL80211_IFTYPE_ADHOC, NL80211_IFTYPE_STATION, NL80211_IFTYPE_AP };
enum nl80211_chan_width { NL80211_CHAN_WIDTH_20_NOHT, NL80211_CHAN_WIDTH_20, NL80211_CHAN_WIDTH_40 };
enum nl80211_reg_initiator {
	NL80211_REGDOM_SET_BY_CORE, NL80211_REGDOM_SET_BY_USER,
	NL80211_REGDOM_SET_BY_DRIVER, NL80211_REGDOM_SET_BY_COUNTRY_IE,
};
#define NL80211_RRF_DFS BIT(4)
#define NL80211_RRF_NO_IR BIT(7)
#define NL80211_EXT_FEATURE_CQM_RSSI_LIST 0
#define IEEE80211_CHAN_DISABLED BIT(0)
#define IEEE80211_CHAN_NO_IR BIT(1)
#define IEEE80211_CHAN_RADAR BIT(3)
#define IEEE80211_CHAN_NO_HT40PLUS BIT(4)
#define IEEE80211_CHAN_NO_HT40MINUS BIT(5)
#define IEEE80211_CHAN_NO_OFDM BIT(6)
#define IEEE80211_RATE_SHORT_PREAMBLE BIT(0)
#define WIPHY_FLAG_AP_PROBE_RESP_OFFLOAD BIT(19)
#define REGULATORY_CUSTOM_REG BIT(0)
#define REGULATORY_STRICT_REG BIT(1)
#define MHZ_TO_KHZ(f) ((f) * 1000)

struct ieee80211_channel {
	enum nl80211_band band;
	u32 center_freq;
	u16 hw_value;
	u32 flags;
	int max_antenna_gain, max_power;
	bool beacon_found;
};
struct ieee80211_rate { u32 flags; u16 bitrate, hw_value, hw_value_short; };
struct ieee80211_sta_ht_cap { u16 cap; bool ht_supported; u8 ampdu_factor, ampdu_density; struct ieee80211_mcs_info mcs; };
struct ieee80211_supported_band {
	struct ieee80211_channel *channels;
	struct ieee80211_rate *bitrates;
	enum nl80211_band band;
	int n_channels, n_bitrates;
	struct ieee80211_sta_ht_cap ht_cap;
};
struct ieee80211_reg_rule {
	struct { u32 start_freq_khz, end_freq_khz, max_bandwidth_khz; } freq_range;
	struct { u32 max_antenna_gain, max_eirp; } power_rule;	/* 1/100 dB */
	u32 flags;
};
struct ieee80211_regdomain { u32 n_reg_rules; char alpha2[3]; struct ieee80211_reg_rule reg_rules[]; };
#define REG_RULE(start, end, bw, gain, eirp, f) \
	{ .freq_range = { (start) * 1000, (end) * 1000, (bw) * 1000 }, .power_rule = { (gain) * 100, (eirp) * 100 }, .flags = (f) }
struct regulatory_request { enum nl80211_reg_initiator initiator; char alpha2[3]; };
struct wiphy {
	struct ieee80211_supported_band *bands[NUM_NL80211_BANDS];
	u32 flags, regulatory_flags;
	u16 interface_modes;
	u8 perm_addr[6];
	char fw_version[32];
	void (*reg_notifier)(struct wiphy *w, struct regulatory_request *r);
	const struct ieee80211_regdomain *regd;
};
void wiphy_apply_custom_regulatory(struct wiphy *w, const struct ieee80211_regdomain *r);
const struct ieee80211_reg_rule *freq_reg_info(struct wiphy *w, u32 khz);
#define IS_ERR(p) ((uintptr_t)(p) >= (uintptr_t)-4095)
static inline void lx_rcu(void) {}
#define guard(x) lx_rcu
#define regulatory_hint(w, cc) 0		/* (the driver's own world rules stay) */
#define wiphy_ext_feature_set(w, f) do {} while (0)
void wiphy_rfkill_set_hw_state(struct wiphy *w, bool blocked);
void lx_rfkill_poll(bool on);
#define wiphy_rfkill_start_polling(w) lx_rfkill_poll(true)
#define wiphy_rfkill_stop_polling(w) lx_rfkill_poll(false)
static inline int ieee80211_channel_to_frequency(int ch, enum nl80211_band b)
{
	return b == NL80211_BAND_5GHZ ? 5000 + ch * 5 : ch == 14 ? 2484 : 2407 + ch * 5;
}

/* ---- <net/mac80211.h> */
#define IEEE80211_TX_MAX_RATES 4
enum ieee80211_ac_numbers { IEEE80211_AC_VO, IEEE80211_AC_VI, IEEE80211_AC_BE, IEEE80211_AC_BK };
#define IEEE80211_TX_CTL_REQ_TX_STATUS BIT(0)
#define IEEE80211_TX_CTL_ASSIGN_SEQ BIT(1)
#define IEEE80211_TX_CTL_FIRST_FRAGMENT BIT(3)
#define IEEE80211_TX_CTL_AMPDU BIT(6)
#define IEEE80211_TX_STAT_ACK BIT(9)
#define IEEE80211_TX_STAT_AMPDU BIT(10)
#define IEEE80211_TX_STAT_AMPDU_NO_BACK BIT(11)
#define IEEE80211_TX_RC_USE_RTS_CTS BIT(0)
#define IEEE80211_TX_RC_USE_CTS_PROTECT BIT(1)
#define IEEE80211_TX_RC_USE_SHORT_PREAMBLE BIT(2)
#define IEEE80211_TX_RC_MCS BIT(3)
#define IEEE80211_TX_RC_GREEN_FIELD BIT(4)
#define IEEE80211_TX_RC_40_MHZ_WIDTH BIT(5)
#define IEEE80211_TX_RC_SHORT_GI BIT(7)
struct ieee80211_tx_rate { s8 idx; u16 count:5, flags:11; } __packed;
struct ieee80211_tx_info {
	u32 flags, band;
	union {
		struct { struct ieee80211_tx_rate rates[IEEE80211_TX_MAX_RATES]; } control;
		struct {
			struct ieee80211_tx_rate rates[IEEE80211_TX_MAX_RATES];
			s32 ack_signal;
			u8 ampdu_ack_len, ampdu_len, antenna;
		} status;
		struct {
			struct ieee80211_tx_rate driver_rates[IEEE80211_TX_MAX_RATES];
			void *rate_driver_data[4];
		};
	};
};
#define RX_FLAG_FAILED_FCS_CRC BIT(5)
#define RX_FLAG_FAILED_PLCP_CRC BIT(6)
#define RX_FLAG_MACTIME_START BIT(7)
#define RX_ENC_FLAG_SHORTPRE BIT(0)
#define RX_ENC_FLAG_SHORT_GI BIT(2)
enum { RX_ENC_LEGACY, RX_ENC_HT };
enum { RATE_INFO_BW_20, RATE_INFO_BW_40 };
struct ieee80211_rx_status {
	u64 mactime;
	u32 flag;
	u16 freq;
	u8 enc_flags, encoding:3, bw:4, rate_idx, antenna, band;
	s8 signal;
};
#define IEEE80211_SKB_CB(p) ((struct ieee80211_tx_info *)(p)->cb)
#define IEEE80211_SKB_RXCB(p) ((struct ieee80211_rx_status *)(p)->cb)
_Static_assert(sizeof(struct ieee80211_tx_info) <= 48 && sizeof(struct ieee80211_rx_status) <= 48, "sk_buff.cb");
static inline void ieee80211_tx_info_clear_status(struct ieee80211_tx_info *i)
{
	int k;
	for (k = 0; k < IEEE80211_TX_MAX_RATES; k++)
		i->status.rates[k].count = 0;
	i->status.ack_signal = 0;
	i->status.ampdu_ack_len = i->status.ampdu_len = i->status.antenna = 0;
}

struct cfg80211_chan_def { struct ieee80211_channel *chan; enum nl80211_chan_width width; };
#define IEEE80211_CONF_MONITOR BIT(0)
#define IEEE80211_CONF_PS BIT(1)
#define IEEE80211_CONF_CHANGE_LISTEN_INTERVAL BIT(2)
#define IEEE80211_CONF_CHANGE_MONITOR BIT(3)
#define IEEE80211_CONF_CHANGE_PS BIT(4)
#define IEEE80211_CONF_CHANGE_POWER BIT(5)
#define IEEE80211_CONF_CHANGE_CHANNEL BIT(6)
#define IEEE80211_CONF_CHANGE_RETRY_LIMITS BIT(7)
struct ieee80211_conf {
	u32 flags;
	int power_level;
	u16 listen_interval;
	u8 long_frame_max_tx_count, short_frame_max_tx_count;
	struct cfg80211_chan_def chandef;
};
struct ieee80211_hw {
	struct ieee80211_conf conf;
	struct wiphy *wiphy;
	const char *rate_control_algorithm;
	void *priv;
	unsigned extra_tx_headroom;
	int sta_data_size;
	u16 queues;
	u8 max_rates;
};
#define ieee80211_hw_set(hw, f) do {} while (0)
#define SET_IEEE80211_DEV(hw, d) ((void)(d))
#define SET_IEEE80211_PERM_ADDR(hw, a) memcpy((hw)->wiphy->perm_addr, a, 6)
struct ieee80211_hw *wiphy_to_ieee80211_hw(struct wiphy *w);

#define BSS_CHANGED_ASSOC BIT(0)
#define BSS_CHANGED_ERP_CTS_PROT BIT(1)
#define BSS_CHANGED_ERP_PREAMBLE BIT(2)
#define BSS_CHANGED_ERP_SLOT BIT(3)
#define BSS_CHANGED_HT BIT(4)
#define BSS_CHANGED_BASIC_RATES BIT(5)
#define BSS_CHANGED_BEACON_INT BIT(6)
#define BSS_CHANGED_BSSID BIT(7)
#define BSS_CHANGED_BEACON BIT(8)
#define BSS_CHANGED_BEACON_ENABLED BIT(9)
#define BSS_CHANGED_CQM BIT(10)
#define BSS_CHANGED_IBSS BIT(11)
#define BSS_CHANGED_ARP_FILTER BIT(12)
#define BSS_CHANGED_QOS BIT(13)
#define BSS_CHANGED_SSID BIT(15)
#define BSS_CHANGED_AP_PROBE_RESP BIT(16)
struct ieee80211_bss_conf {
	const u8 *bssid;
	bool use_short_slot, use_cts_prot, use_short_preamble, enable_beacon, qos;
	u8 dtim_period;
	u16 beacon_int, ht_operation_mode;
	u32 basic_rates;
	s32 cqm_rssi_thold;
	u32 cqm_rssi_hyst;
};
struct ieee80211_vif {
	enum nl80211_iftype type;
	struct ieee80211_bss_conf bss_conf;
	struct { bool assoc, ibss_joined; u16 aid; u8 ssid[32]; size_t ssid_len; int arp_addr_cnt; } cfg;
	u8 addr[6];
};
struct ieee80211_sta { u8 addr[6]; struct { struct ieee80211_sta_ht_cap ht_cap; } deflink; };
struct ieee80211_tx_control { struct ieee80211_sta *sta; };
struct ieee80211_tx_queue_params { u16 txop, cw_min, cw_max; u8 aifs; bool acm, uapsd; };
struct ieee80211_chanctx_conf;
struct ieee80211_txq;
enum ieee80211_ampdu_mlme_action {
	IEEE80211_AMPDU_RX_START, IEEE80211_AMPDU_RX_STOP, IEEE80211_AMPDU_TX_START,
	IEEE80211_AMPDU_TX_STOP_CONT, IEEE80211_AMPDU_TX_STOP_FLUSH,
	IEEE80211_AMPDU_TX_STOP_FLUSH_CONT, IEEE80211_AMPDU_TX_OPERATIONAL,
};
#define IEEE80211_AMPDU_TX_START_IMMEDIATE 1
struct ieee80211_ampdu_params { enum ieee80211_ampdu_mlme_action action; struct ieee80211_sta *sta; u16 tid; };
#define FIF_ALLMULTI BIT(1)
#define FIF_FCSFAIL BIT(2)
#define FIF_PLCPFAIL BIT(3)
#define FIF_BCN_PRBRESP_PROMISC BIT(4)
#define FIF_CONTROL BIT(5)
#define FIF_OTHER_BSS BIT(6)
#define FIF_PSPOLL BIT(7)

/* (the chanctx and txq hooks are mac80211's own helpers: nothing here) */
struct ieee80211_ops {
	void (*add_chanctx)(void), (*remove_chanctx)(void), (*change_chanctx)(void),
	     (*switch_vif_chanctx)(void), (*wake_tx_queue)(void);
	void (*tx)(struct ieee80211_hw *, struct ieee80211_tx_control *, struct sk_buff *);
	int (*start)(struct ieee80211_hw *);
	void (*stop)(struct ieee80211_hw *, bool suspend);
	int (*add_interface)(struct ieee80211_hw *, struct ieee80211_vif *);
	void (*remove_interface)(struct ieee80211_hw *, struct ieee80211_vif *);
	int (*config)(struct ieee80211_hw *, int radio, u32 changed);
	void (*bss_info_changed)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_bss_conf *, u64 changed);
	void (*configure_filter)(struct ieee80211_hw *, unsigned changed, unsigned *total, u64 multicast);
	void (*sw_scan_start)(struct ieee80211_hw *, struct ieee80211_vif *, const u8 *);
	void (*sw_scan_complete)(struct ieee80211_hw *, struct ieee80211_vif *);
	int (*conf_tx)(struct ieee80211_hw *, struct ieee80211_vif *, unsigned link, u16 ac, const struct ieee80211_tx_queue_params *);
	int (*sta_add)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_sta *);
	int (*ampdu_action)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_ampdu_params *);
	void (*rfkill_poll)(struct ieee80211_hw *);
	void (*flush)(struct ieee80211_hw *, struct ieee80211_vif *, u32 queues, bool drop);
	u64 (*get_tsf)(struct ieee80211_hw *, struct ieee80211_vif *);
	void (*set_tsf)(struct ieee80211_hw *, struct ieee80211_vif *, u64);
	int (*set_tim)(struct ieee80211_hw *, struct ieee80211_sta *, bool);
};
#define ieee80211_emulate_add_chanctx NULL
#define ieee80211_emulate_remove_chanctx NULL
#define ieee80211_emulate_change_chanctx NULL
#define ieee80211_emulate_switch_vif_chanctx NULL
#define ieee80211_handle_wake_tx_queue NULL

struct ieee80211_hw *ieee80211_alloc_hw(size_t priv, const struct ieee80211_ops *ops);
void ieee80211_free_hw(struct ieee80211_hw *hw);
int ieee80211_register_hw(struct ieee80211_hw *hw);
void ieee80211_unregister_hw(struct ieee80211_hw *hw);
void ieee80211_restart_hw(struct ieee80211_hw *hw);
void ieee80211_queue_delayed_work(struct ieee80211_hw *hw, struct delayed_work *w, unsigned long delay);
void ieee80211_rx_irqsafe(struct ieee80211_hw *hw, struct sk_buff *p);
void ieee80211_tx_status_irqsafe(struct ieee80211_hw *hw, struct sk_buff *p);
void ieee80211_stop_queue(struct ieee80211_hw *hw, int q);
void ieee80211_wake_queue(struct ieee80211_hw *hw, int q);
void ieee80211_stop_queues(struct ieee80211_hw *hw);
void ieee80211_wake_queues(struct ieee80211_hw *hw);
int ieee80211_queue_stopped(struct ieee80211_hw *hw, int q);
#define ieee80211_stop_tx_ba_cb_irqsafe(v, a, t) do {} while (0)
#define ieee80211_beacon_get_tim(hw, v, o, l, i) ((struct sk_buff *)NULL)	/* (a station) */
#define ieee80211_proberesp_get(hw, v) ((struct sk_buff *)NULL)
static inline struct ieee80211_rate *ieee80211_get_tx_rate(const struct ieee80211_hw *hw, const struct ieee80211_tx_info *i)
{
	return &hw->wiphy->bands[i->band]->bitrates[i->control.rates[0].idx < 0 ? 0 : i->control.rates[0].idx];
}

#endif
