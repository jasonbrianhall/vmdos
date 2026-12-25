/* linux.c: the kernel around Linux's brcmsmac (third_party/brcmsmac) in
   BRCMSMAC.VMD: memory, time, PCI, firmware, deferred work, and mac80211's
   part in it: starting the card, telling it the channel and the network,
   handing it frames. Its other side is brcmsmac.c (smac.h).

   The card's interrupt isn't used: smac_poll(), from vmdos's tick, calls
   the driver's interrupt handler, tasklet and timers as Linux would. */
#include "linux.h"
#include "bcma_private.h"
#include "smac.h"
#include "types.h"
#include "pub.h"
#include "main.h"
#include "mac80211_if.h"
#include "debug.h"
#include "../../src/vmd.h"

#undef udelay
extern const struct vmd_kapi *K;
extern void *zalloc(size_t n);
extern void free(void *p);
extern void *dma_alloc(size_t n, size_t align);
extern void dma_free(void *p, size_t n);
extern int bcma_host_pci_init(void);
extern int lx_module_init(void);
extern void lx_module_exit(void);
extern struct bcma_bus *lx_bus(void);

/* ---- the log. Errors that come with every frame don't fill it. */
static u32 log_sec, log_lines;
static unsigned long log_dropped;
static unsigned long warnings;
static char last_error[96];

static bool log_room(void)
{
	u32 s = *K->ticks / 1000;

	if (s != log_sec) {
		log_sec = s;
		log_lines = 0;
	}
	if (log_lines++ < 40)
		return true;
	log_dropped++;
	return false;
}
void lx_vlog(const char *fmt, va_list ap)
{
	char b[240];
	size_t n;

	if (!log_room())
		return;
	vsnprintf(b, sizeof(b), fmt, ap);
	n = strlen(b);
	K->log("brcmsmac: %s%s", b, n && b[n - 1] == '\n' ? "" : "\n");
}
void lx_log(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	lx_vlog(fmt, ap);
	va_end(ap);
}
void lx_warn(const char *file, int line)
{
	warnings++;
	snprintf(last_error, sizeof(last_error), "warning at %s:%d", file, line);
	lx_log("%s\n", last_error);
}
void __brcms_info(struct device *d, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	lx_vlog(fmt, ap);
	va_end(ap);
}
void __brcms_warn(struct device *d, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	lx_vlog(fmt, ap);
	va_end(ap);
}
void __brcms_err(struct device *d, const char *fmt, ...)
{
	va_list ap;
	size_t n;

	/* (mac80211_if.c says when it joins and leaves as an error: the bridge
	   says so already) */
	if (!strcmp(fmt, "%s: %s: %sassociated\n"))
		return;
	va_start(ap, fmt);
	vsnprintf(last_error, sizeof(last_error), fmt, ap);
	va_end(ap);
	n = strlen(last_error);
	if (n && last_error[n - 1] == '\n')
		last_error[n - 1] = 0;
	lx_log("%s\n", last_error);
}
void __brcms_crit(struct device *d, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	lx_vlog(fmt, ap);
	va_end(ap);
}
void brcms_debugfs_init(void) {}
void brcms_debugfs_exit(void) {}
void brcms_debugfs_attach(struct brcms_pub *p) {}
void brcms_debugfs_detach(struct brcms_pub *p) {}
void brcms_debugfs_create_files(struct brcms_pub *p) {}

/* ---- memory */
void *lx_kzalloc(size_t n) { return zalloc(n ? n : 1); }
void lx_kfree(const void *p) { free((void *)p); }
void *lx_memdup(const void *p, size_t n)
{
	void *d = lx_kzalloc(n);

	if (d)
		memcpy(d, p, n);
	return d;
}
/* (as Linux: aligned to its size) */
void *lx_dma_alloc(size_t n, dma_addr_t *pa)
{
	size_t a = PAGE_SIZE;
	void *p;

	while (a < n)
		a <<= 1;
	p = dma_alloc(n, a);
	if (p)
		memset(p, 0, n);
	*pa = (dma_addr_t)(uintptr_t)p;
	return p;
}
void lx_dma_free(void *p) { dma_free(p, 0); }

/* ---- time */
static u32 delayed_us, delayed_ms;

void lx_udelay(unsigned long us)
{
	K->udelay(us);
	delayed_us += us;
	delayed_ms += delayed_us / 1000;
	delayed_us %= 1000;
}
unsigned long lx_jiffies(void) { return *K->ticks + delayed_ms; }

/* ---- deferred work */
static struct tasklet_struct *the_tasklet;
static struct delayed_work *works;

void tasklet_schedule(struct tasklet_struct *t)
{
	the_tasklet = t;
	t->set = true;
}
static void work_unlink(struct delayed_work *w)
{
	struct delayed_work **p;

	for (p = &works; *p; p = &(*p)->next)
		if (*p == w) {
			*p = w->next;
			break;
		}
	w->set = false;
}
void ieee80211_queue_delayed_work(struct ieee80211_hw *hw, struct delayed_work *w, unsigned long delay)
{
	if (w->set)
		return;			/* (pending: as it is) */
	w->set = true;
	w->due = *K->ticks + delay;
	w->next = works;
	works = w;
}
bool cancel_delayed_work(struct delayed_work *w)
{
	bool was = w->set;

	if (was)
		work_unlink(w);
	return was;
}
static void run_works(void)
{
	struct delayed_work *w;
	int n;

	for (n = 0; n < 4; n++) {
		for (w = works; w; w = w->next)
			if ((s32)(*K->ticks - w->due) >= 0)
				break;
		if (!w)
			return;
		work_unlink(w);
		w->work.fn(&w->work);
	}
}

static irqreturn_t (*irq_fn)(int, void *);
static void *irq_dev;

int request_irq(unsigned irq, irqreturn_t (*fn)(int, void *), unsigned long f, const char *n, void *dev)
{
	irq_fn = fn;
	irq_dev = dev;
	return 0;
}
void free_irq(unsigned irq, void *dev) { irq_fn = NULL; }

/* ---- PCI (BRCMSMAC_SIM: the pretend card's, modules/brcmsim) */
#ifdef BRCMSMAC_SIM
u32 sim_pci_read(int off);
void sim_pci_write(int off, u32 v);
void *sim_bar(void);
#endif
static struct pci_dev the_pci;
static bool pci_there;

static struct vmd_pci vpci(struct pci_dev *d)
{
	return (struct vmd_pci) { d->bus, d->slot, d->fn };
}
int pci_read_config_dword_lx(struct pci_dev *d, int off, u32 *v)
{
#ifdef BRCMSMAC_SIM
	*v = sim_pci_read(off);
#else
	struct vmd_pci p = vpci(d);

	*v = K->pci_read(&p, off);
#endif
	return 0;
}
int pci_write_config_dword_lx(struct pci_dev *d, int off, u32 v)
{
	/* (which cores interrupt the PC: none, the driver is polled) */
	if (off == BCMA_PCI_IRQMASK)
		v &= ~0xff00u;
#ifdef BRCMSMAC_SIM
	sim_pci_write(off, v);
#else
	struct vmd_pci p = vpci(d);

	K->pci_write(&p, off, v);
#endif
	return 0;
}
/* memory, bus master; the interrupt line off (nobody would answer it) */
void pci_set_master(struct pci_dev *d)
{
	u32 v;

	pci_read_config_dword_lx(d, 4, &v);
	pci_write_config_dword_lx(d, 4, (v & 0xffff) | 0x0406);
}
void *pci_iomap(struct pci_dev *d, int bar, unsigned long len)
{
#ifdef BRCMSMAC_SIM
	return sim_bar();
#else
	struct vmd_pci p = vpci(d);

	return (void *)K->map_bar(&p, bar, 4 * BCMA_CORE_SIZE);
#endif
}
int pci_register_driver(struct pci_driver *drv)
{
	const struct pci_device_id *id;

	for (id = drv->id_table; id->vendor; id++) {
		int err;

		if (id->vendor != the_pci.vendor || id->device != the_pci.device ||
		    (id->subvendor != PCI_ANY_ID && id->subvendor != the_pci.subsystem_vendor) ||
		    (id->subdevice != PCI_ANY_ID && id->subdevice != the_pci.subsystem_device))
			continue;
		err = drv->probe(&the_pci, id);
		pci_there = !err;
		return err;
	}
	return -ENODEV;
}

/* ---- firmware (VMMOD brought it) */
static const char *fw_missing;

int request_firmware(const struct firmware **fw, const char *name, struct device *d)
{
	struct firmware *f;
	uint32_t len = 0;
	const void *data = K->firmware(name, &len);

	*fw = NULL;
	if (!data) {
		fw_missing = strcmp(name, "brcm/bcm43xx-0.fw") ? "bcm43xx_hdr-0.fw" : "bcm43xx-0.fw";
		return -ENOENT;
	}
	f = kzalloc_obj(*f);
	if (!f)
		return -ENOMEM;
	f->data = data;
	f->size = len;
	*fw = f;
	return 0;
}
void release_firmware(const struct firmware *fw) { kfree(fw); }

/* ---- packets */
struct sk_buff *dev_alloc_skb(unsigned n)
{
	struct sk_buff *p = lx_kzalloc(sizeof(*p));

	if (!p)
		return NULL;
	p->head = zalloc(n + 32);
	if (!p->head) {
		kfree(p);
		return NULL;
	}
	p->size = n + 32;
	p->data = p->head;
	return p;
}

static unsigned long n_tx, n_acked, n_noack, n_lost, n_retries, n_rx, n_beacons, n_full, n_restarts, n_nofw;
static int last_dbm;

static void tx_report(struct sk_buff *p, int acked, int tries)
{
	void *c = p->cookie;

	if (!c)
		return;
	p->cookie = NULL;
	smac_tx_done(c, acked, tries);
}
/* (a frame thrown away unsent: net80211 hears of it here) */
void lx_free_skb(struct sk_buff *p)
{
	if (!p)
		return;
	if (p->cookie) {
		n_lost++;
		tx_report(p, 0, 1);
	}
	free(p->head);
	kfree(p);
}

/* ---- mac80211 */
static struct ieee80211_hw *hw;
static const struct ieee80211_ops *ops;
static struct ieee80211_vif vif;
static struct ieee80211_sta sta;
static struct smac_bss bss;
static bool registered, opened, running, scanning, restart, rfkill_blocked, rfkill_polled;
static u32 rfkill_time, restart_time;
static bool stopped[IEEE80211_NUM_ACS];

const uint16_t smac_rates[SMAC_RATES] = { 10, 20, 55, 110, 60, 90, 120, 180, 240, 360, 480, 540 };

struct ieee80211_hw *ieee80211_alloc_hw(size_t priv, const struct ieee80211_ops *o)
{
	struct ieee80211_hw *h = lx_kzalloc(sizeof(*h));

	if (!h)
		return NULL;
	h->wiphy = lx_kzalloc(sizeof(*h->wiphy));
	h->priv = lx_kzalloc(priv);
	h->conf.listen_interval = 1;
	h->conf.long_frame_max_tx_count = 4;
	h->conf.short_frame_max_tx_count = 7;
	h->max_rates = 1;
	hw = h;
	ops = o;
	if (!h->wiphy || !h->priv) {
		ieee80211_free_hw(h);
		return NULL;
	}
	return h;
}
void ieee80211_free_hw(struct ieee80211_hw *h)
{
	kfree(h->priv);
	kfree(h->wiphy);
	kfree(h);
	hw = NULL;
}
struct ieee80211_hw *wiphy_to_ieee80211_hw(struct wiphy *w) { return hw; }
int ieee80211_register_hw(struct ieee80211_hw *h)
{
	registered = true;
	return 0;
}
void ieee80211_unregister_hw(struct ieee80211_hw *h) { registered = false; }
void ieee80211_restart_hw(struct ieee80211_hw *h) { restart = true; }
void ieee80211_stop_queue(struct ieee80211_hw *h, int q) { stopped[q] = true; }
void ieee80211_wake_queue(struct ieee80211_hw *h, int q) { stopped[q] = false; }
void ieee80211_stop_queues(struct ieee80211_hw *h) { memset(stopped, 1, sizeof(stopped)); }
void ieee80211_wake_queues(struct ieee80211_hw *h) { memset(stopped, 0, sizeof(stopped)); }
int ieee80211_queue_stopped(struct ieee80211_hw *h, int q) { return stopped[q]; }
void wiphy_rfkill_set_hw_state(struct wiphy *w, bool blocked)
{
	if (blocked != rfkill_blocked)
		lx_log("the wireless switch is %s\n", blocked ? "off" : "on");
	rfkill_blocked = blocked;
}
void lx_rfkill_poll(bool on) { rfkill_polled = on; }

/* (net/wireless/reg.c: a channel no rule covers is off; the rule's power
   and flags for the rest) */
const struct ieee80211_reg_rule *freq_reg_info(struct wiphy *w, u32 khz)
{
	u32 i;

	for (i = 0; w->regd && i < w->regd->n_reg_rules; i++) {
		const struct ieee80211_reg_rule *r = &w->regd->reg_rules[i];

		if (khz - 10000 >= r->freq_range.start_freq_khz && khz + 10000 <= r->freq_range.end_freq_khz)
			return r;
	}
	return (void *)-ERANGE;
}
void wiphy_apply_custom_regulatory(struct wiphy *w, const struct ieee80211_regdomain *rd)
{
	int b, i;

	w->regd = rd;
	for (b = 0; b < NUM_NL80211_BANDS; b++) {
		struct ieee80211_supported_band *s = w->bands[b];

		for (i = 0; s && i < s->n_channels; i++) {
			struct ieee80211_channel *c = &s->channels[i];
			const struct ieee80211_reg_rule *r = freq_reg_info(w, MHZ_TO_KHZ(c->center_freq));

			if (IS_ERR(r)) {
				c->flags |= IEEE80211_CHAN_DISABLED;
				continue;
			}
			if (r->flags & NL80211_RRF_NO_IR)
				c->flags |= IEEE80211_CHAN_NO_IR;
			if (r->flags & NL80211_RRF_DFS)
				c->flags |= IEEE80211_CHAN_RADAR;
			c->max_power = min_t(int, c->max_power, r->power_rule.max_eirp / 100);
		}
	}
}

static struct ieee80211_channel *channel_of(int n)
{
	struct ieee80211_supported_band *s = hw->wiphy->bands[NL80211_BAND_2GHZ];
	int i;

	for (i = 0; s && i < s->n_channels; i++)
		if (s->channels[i].hw_value == n)
			return &s->channels[i];
	return NULL;
}
int smac_channel(int n, int *max_dbm)
{
	struct ieee80211_channel *c = channel_of(n);

	if (!c || (c->flags & IEEE80211_CHAN_DISABLED))
		return -1;
	*max_dbm = c->max_power;
	return 0;
}
const uint8_t *smac_mac(void) { return hw->wiphy->perm_addr; }

static void set_channel(int n)
{
	struct ieee80211_channel *c = channel_of(n);

	if (c)
		hw->conf.chandef.chan = c;
	hw->conf.chandef.width = NL80211_CHAN_WIDTH_20_NOHT;
	hw->conf.power_level = hw->conf.chandef.chan->max_power;
}

/* looking for networks: beacons and probe responses of all of them, the
   radio's periodic calibration held (it would miss them) */
static void set_scanning(bool on)
{
	unsigned total = on ? FIF_BCN_PRBRESP_PROMISC : 0;

	ops->configure_filter(hw, FIF_BCN_PRBRESP_PROMISC, &total, 0);
	if (on == scanning)
		return;
	scanning = on;
	if (on)
		ops->sw_scan_start(hw, &vif, vif.addr);
	else
		ops->sw_scan_complete(hw, &vif);
}

/* the network's side of it: what changed since was (0: everything) */
static void apply_bss(const struct smac_bss *was)
{
	u64 ch = 0;

	if (!was || memcmp(was->bssid, bss.bssid, 6) || strcmp(was->ssid, bss.ssid)) {
		static const u8 zero[6];

		if (memcmp(bss.bssid, zero, 6)) {
			memcpy(sta.addr, bss.bssid, 6);
			ops->sta_add(hw, &vif, &sta);
		}
		ch |= BSS_CHANGED_BSSID | BSS_CHANGED_SSID;
	}
	if (bss.beacon_int && (!was || was->beacon_int != bss.beacon_int))
		ch |= BSS_CHANGED_BEACON_INT;
	if (bss.basic && (!was || was->basic != bss.basic))
		ch |= BSS_CHANGED_BASIC_RATES;
	if (!was || was->short_slot != bss.short_slot)
		ch |= BSS_CHANGED_ERP_SLOT;
	if ((was && was->assoc) != bss.assoc)
		ch |= BSS_CHANGED_ASSOC;
	vif.bss_conf.bssid = bss.bssid;
	vif.bss_conf.beacon_int = bss.beacon_int;
	vif.bss_conf.dtim_period = 1;
	vif.bss_conf.basic_rates = bss.basic;
	vif.bss_conf.use_short_slot = bss.short_slot;
	vif.cfg.ssid_len = strlen(bss.ssid);
	memcpy(vif.cfg.ssid, bss.ssid, vif.cfg.ssid_len);
	vif.cfg.assoc = bss.assoc;
	vif.cfg.aid = bss.aid;
	if (ch & BSS_CHANGED_ASSOC && bss.assoc)
		set_scanning(false);
	if (ch)
		ops->bss_info_changed(hw, &vif, &vif.bss_conf, ch);
	if (ch & BSS_CHANGED_ASSOC && !bss.assoc)
		set_scanning(true);
}

/* mac80211's order: start, the interface, its configuration (ieee80211_do_open;
   ieee80211_set_wmm_default without WMM: one contention setting for all) */
static int start_card(void)
{
	static const struct ieee80211_tx_queue_params edca = { .txop = 0, .cw_min = 15, .cw_max = 1023, .aifs = 2 };
	int err, i;

	set_channel(bss.channel);
	restart = false;
	err = ops->start(hw);
	if (err)
		return err;
	running = true;
	vif.type = NL80211_IFTYPE_STATION;
	err = ops->add_interface(hw, &vif);
	if (err) {
		ops->stop(hw, false);
		running = false;
		return err;
	}
	ops->config(hw, -1, ~0u & ~(IEEE80211_CONF_CHANGE_PS | IEEE80211_CONF_CHANGE_MONITOR));
	scanning = false;
	if (!bss.assoc)
		set_scanning(true);
	for (i = 0; i < IEEE80211_NUM_ACS; i++)
		ops->conf_tx(hw, &vif, 0, i, &edca);
	/* (joined when the card had to start again: the driver takes the
	   network's rates only before it's told so) */
	if (bss.assoc) {
		struct smac_bss was;

		vif.cfg.assoc = false;
		ops->bss_info_changed(hw, &vif, &vif.bss_conf, BSS_CHANGED_ASSOC);
		bss.assoc = 0;
		apply_bss(NULL);
		was = bss;
		bss.assoc = 1;
		apply_bss(&was);
	} else {
		apply_bss(NULL);
	}
	return 0;
}

int smac_attach(const struct smac_pci *p)
{
	int err;

	the_pci = (struct pci_dev) {
		.vendor = p->vendor, .device = p->device, .subsystem_vendor = p->sub_vendor,
		.subsystem_device = p->sub_device, .revision = p->rev, .bus = p->bus, .slot = p->dev, .fn = p->fn,
	};
	err = bcma_host_pci_init();
	if (!err)
		err = lx_module_init();
	if (!err && !registered)
		err = -ENODEV;
	return err;
}
void smac_detach(void)
{
	if (running)
		smac_close();
	if (registered)
		lx_module_exit();
}

int smac_open(const uint8_t *mac, const struct smac_bss *b)
{
	int err;

	bss = *b;
	memcpy(vif.addr, mac, 6);
	fw_missing = NULL;
	err = start_card();
	opened = !err || err == -ERFKILL;
	if (fw_missing) {
		n_nofw++;
		lx_log("no radio without the firmware: C:\\LIB\\FIRMWARE\\BRCM\\%s isn't there\n", fw_missing);
	}
	return err == -ERFKILL ? SMAC_RF_SWITCH : err;
}
void smac_close(void)
{
	opened = false;
	if (!running)
		return;
	running = false;
	ops->remove_interface(hw, &vif);
	ops->stop(hw, false);
}

void smac_config(const struct smac_bss *b)
{
	struct smac_bss was = bss;

	bss = *b;
	if (!running)
		return;
	if (was.channel != bss.channel) {
		set_channel(bss.channel);
		ops->config(hw, -1, IEEE80211_CONF_CHANGE_CHANNEL | IEEE80211_CONF_CHANGE_POWER);
	}
	apply_bss(&was);
}

int smac_tx(const uint8_t *frame, unsigned len, int rate, int fallback, int flags, void *cookie)
{
	const struct ieee80211_hdr *h = (const void *)frame;
	struct ieee80211_tx_control control = { NULL };
	struct ieee80211_tx_info *i;
	struct sk_buff *p;
	int k;
	bool data = ieee80211_is_data(h->frame_control);
	int q = data ? IEEE80211_AC_BE : IEEE80211_AC_VO;

	if (!running)
		return -EIO;
	if (stopped[q]) {
		n_full++;
		return -ENOBUFS;
	}
	/* (a channel where nothing may be sent before an access point is heard) */
	if ((hw->conf.chandef.chan->flags & IEEE80211_CHAN_NO_IR) && is_broadcast_ether_addr(h->addr1))
		return -EPERM;
	p = dev_alloc_skb(hw->extra_tx_headroom + len + 16);
	if (!p)
		return -ENOMEM;
	skb_reserve(p, hw->extra_tx_headroom);
	memcpy(skb_put(p, len), frame, len);
	p->queue_mapping = q;
	p->priority = data ? 0 : 7;
	i = IEEE80211_SKB_CB(p);
	i->band = NL80211_BAND_2GHZ;
	i->flags = IEEE80211_TX_CTL_REQ_TX_STATUS;
	if (!ieee80211_is_data_qos(h->frame_control))
		i->flags |= IEEE80211_TX_CTL_ASSIGN_SEQ | IEEE80211_TX_CTL_FIRST_FRAGMENT;
	for (k = 0; k < IEEE80211_TX_MAX_RATES; k++)
		i->control.rates[k].idx = -1;
	i->control.rates[0].idx = rate;
	i->control.rates[0].count = 4;
	if (fallback >= 0 && fallback != rate) {
		i->control.rates[1].idx = fallback;
		i->control.rates[1].count = 3;
	}
	for (k = 0; k < 2; k++) {
		int r = i->control.rates[k].idx;

		if (r > 0 && r < 4 && (flags & SMAC_TX_SHORT))
			i->control.rates[k].flags |= IEEE80211_TX_RC_USE_SHORT_PREAMBLE;
		if (r >= 4 && (flags & SMAC_TX_CTS))
			i->control.rates[k].flags |= IEEE80211_TX_RC_USE_CTS_PROTECT;
	}
	p->cookie = cookie;
	control.sta = bss.assoc ? &sta : NULL;
	n_tx++;
	ops->tx(hw, &control, p);
	return 0;
}
void ieee80211_tx_status_irqsafe(struct ieee80211_hw *h, struct sk_buff *p)
{
	struct ieee80211_tx_info *i = IEEE80211_SKB_CB(p);
	const struct ieee80211_hdr *f = (const void *)p->data;
	int k, tries = 0;
	bool acked = i->flags & IEEE80211_TX_STAT_ACK;

	for (k = 0; k < IEEE80211_TX_MAX_RATES; k++)
		if (i->status.rates[k].idx >= 0)
			tries += i->status.rates[k].count;
	if (tries > 1)
		n_retries += tries - 1;
	if (acked)
		n_acked++;
	else if (is_multicast_ether_addr(f->addr1))
		acked = true;		/* (nobody answers those) */
	else
		n_noack++;
	tx_report(p, acked, tries);
	lx_free_skb(p);
}
void ieee80211_rx_irqsafe(struct ieee80211_hw *h, struct sk_buff *p)
{
	struct ieee80211_rx_status *s = IEEE80211_SKB_RXCB(p);
	const struct ieee80211_hdr *f = (const void *)p->data;

	if (!(s->flag & (RX_FLAG_FAILED_FCS_CRC | RX_FLAG_FAILED_PLCP_CRC)) && p->len >= 10) {
		n_rx++;
		last_dbm = s->signal;
		if (ieee80211_is_beacon(f->frame_control)) {
			n_beacons++;
			/* (cfg80211's beacon hint: an access point is heard here, so
			   this channel may be used) */
			hw->conf.chandef.chan->beacon_found = true;
			hw->conf.chandef.chan->flags &= ~IEEE80211_CHAN_NO_IR;
		}
		smac_rx(p->data, p->len, s->signal,
			s->encoding == RX_ENC_LEGACY && s->rate_idx < SMAC_RATES ? smac_rates[s->rate_idx] : 0);
	}
	lx_free_skb(p);
}

void smac_poll(void)
{
	int n;

	if (!opened)
		return;
	/* the switch: every second while it's off (or worth watching) */
	if ((!running || rfkill_polled) && *K->ticks - rfkill_time >= 1000) {
		rfkill_time = *K->ticks;
		ops->rfkill_poll(hw);
		if (!running && !rfkill_blocked && start_card() == 0)
			lx_log("radio on, channel %u\n", bss.channel);
	}
	if (!running)
		return;
	/* the driver reset the card: start it again, as ieee80211_reconfig does */
	if (restart && *K->ticks - restart_time >= 1000) {
		restart_time = *K->ticks;
		n_restarts++;
		running = false;
		if (start_card() != 0) {
			lx_log("the card didn't start again\n");
			restart = true;
			running = true;
		}
		return;
	}
	for (n = 0; n < 4; n++) {
		if (irq_fn)
			irq_fn(0, irq_dev);
		if (!the_tasklet || !the_tasklet->set)
			break;
		the_tasklet->set = false;
		the_tasklet->fn(the_tasklet);
	}
	run_works();
}

/* ---- VMMOD brcmsmac */
int smac_status(char *buf, unsigned len)
{
	struct bcma_bus *bus = lx_bus();
	struct brcms_info *wl = hw ? hw->priv : NULL;
	int n = 0;

#define ADD(...) do {								\
		if ((unsigned)n + 1 < len)					\
			n += snprintf(buf + n, len - n, __VA_ARGS__);		\
		if (len && (unsigned)n >= len)					\
			n = len - 1;						\
	} while (0)
	if (!bus || !wl || !wl->wlc)
		return 0;
	ADD("\r\n  BCM%u rev %u, 802.11 core rev %u, board %04x rev %x, SPROM rev %u",
	    bus->chipinfo.id, bus->chipinfo.rev, wl->pub->corerev, bus->boardinfo.type, wl->pub->boardrev,
	    wl->pub->sromrev);
	if (wl->wlc->band)
		ADD("\r\n  PHY type %u rev %u, radio %04x rev %u; antennas: send %x, receive %x",
		    wl->wlc->band->phytype, wl->wlc->band->phyrev, wl->wlc->band->radioid, wl->wlc->band->radiorev,
		    wl->wlc->stf->hw_txchain, wl->wlc->stf->hw_rxchain);
	if (fw_missing)
		ADD("\r\n  firmware missing: C:\\LIB\\FIRMWARE\\BRCM\\%s", fw_missing);
	else if (wl->wlc->ucode_rev)
		ADD("\r\n  firmware %s", hw->wiphy->fw_version);
	if (rfkill_blocked)
		ADD("\r\n  THE WIRELESS SWITCH IS OFF (the laptop's switch or Fn key)");
	if (running) {
		struct bcma_device *c = wl->wlc->hw->d11core;

		ADD("\r\n  radio on, channel %u%s; sent %lu (answered %lu, not %lu, lost %lu), sent again %lu, queue full %lu",
		    bss.channel, scanning ? " (looking for networks)" : "", n_tx, n_acked, n_noack, n_lost, n_retries, n_full);
		ADD("\r\n  received %lu frames, %lu of them beacons, last %d dBm", n_rx, n_beacons, last_dbm);
		ADD("\r\n  MAC control %08x, interrupts %08x (mask %08x), PHY status %04x",
		    (unsigned)bcma_read32(c, D11REGOFFS(maccontrol)), (unsigned)bcma_read32(c, D11REGOFFS(macintstatus)),
		    (unsigned)wl->wlc->macintmask, (unsigned)bcma_read16(c, D11REGOFFS(phyversion)));
		ADD("\r\n  its own counts: good frames %u, bad checksums %u, bad headers %u, bad starts %u, for us %u, receive overflows %u",
		    brcms_b_read_shm(wl->wlc->hw, M_UCODE_MACSTAT + offsetof(struct macstat, rxstrt)),
		    brcms_b_read_shm(wl->wlc->hw, M_UCODE_MACSTAT + offsetof(struct macstat, rxbadfcs)),
		    brcms_b_read_shm(wl->wlc->hw, M_UCODE_MACSTAT + offsetof(struct macstat, rxbadplcp)),
		    brcms_b_read_shm(wl->wlc->hw, M_UCODE_MACSTAT + offsetof(struct macstat, rxcrsglitch)),
		    brcms_b_read_shm(wl->wlc->hw, M_UCODE_MACSTAT + offsetof(struct macstat, rxdfrmucastmbss)),
		    brcms_b_read_shm(wl->wlc->hw, M_UCODE_MACSTAT + offsetof(struct macstat, rxf0ovfl)));
	} else {
		ADD("\r\n  radio off (VMWIFI turns it on)");
	}
	ADD("\r\n  card reset %lu times; warnings %lu; log lines left out %lu", n_restarts, warnings, log_dropped);
	if (last_error[0])
		ADD("; last: %s", last_error);
#undef ADD
	return n;
}
