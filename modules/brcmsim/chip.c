/* A pretend BCM43225 for testing BRCMSMAC.VMD without the card
   (BRCMSIM.VMD: the same driver with its register accesses sent here,
   and WIFISIM's access points in the air).

   What it does as the chip does: the PCI windows onto its bus, the list of
   cores, ChipCommon with its SPROM, core resets (a core in reset, or
   without its clock, reads as all ones), the microcode's memory and start,
   the MAC's suspend and interrupts, the DMA rings, address filters, frames
   out with the descriptor header checked, and transmit statuses. The PHY
   and radio are only memory: registers read back what was written, so the
   calibrations measure nothing. Nor is the microcode run.

   What the driver does wrong is counted in sim_errors and logged. */
#include "linux.h"
#include "../../src/vmd.h"
#include "bcma_private.h"
#include "types.h"
#include "d11.h"
#include "dma.h"
#include "aiutils.h"
#undef udelay

/* (the DMA engine's bits, private to dma.c) */
#define D64_XC_XE 1u
#define D64_XC_SE 2u
#define D64_XS0_XS_DISABLED 0u
#define D64_XS0_XS_ACTIVE 0x10000000u
#define D64_XS0_XS_IDLE 0x20000000u
#define D64_RC_RE 1u
#define D64_RS0_RS_ACTIVE 0x10000000u
#define D64_CTRL1_EOT (1u << 28)
#define D64_CTRL1_EOF (1u << 30)
#define D64_CTRL1_SOF (1u << 31)
#define D64_CTRL2_BC_MASK 0x7fffu
struct dma64desc { u32 ctrl1, ctrl2, addrlow, addrhigh; };

extern const struct vmd_kapi *K;
extern void *zalloc(size_t n);
extern void free(void *p);
extern int ap_tx(const u8 *f, unsigned len, int channel);		/* 1: it's for one of ours (ACK) */

int sim_errors, sim_phyrev = 8, sim_radiorev = 8, sim_rfkill, sim_corrupt, sim_ipa = 1, sim_crash;
unsigned long sim_tx, sim_rx, sim_ucode_words;
#define BAD(...) do { if (sim_errors++ < 60) K->log("brcmsim: DRIVER ERROR: " __VA_ARGS__); } while (0)
#define LOG(...) K->log("brcmsim: " __VA_ARGS__)

#define CC 0x18000000u
#define D11 0x18001000u
#define PCIE 0x18002000u
#define WRAP 0x100000u
#define EROM 0x18109000u
#define R(a, o) (*(u32 *)((u8 *)(a) + (o)))

static u32 win, win2, irqmask, cmd = 0x0006;
static u32 cc[0x400], pcie[0x400], d11[0x400], wrap[3][0x400], pmu_reg[3][32], erom[40];
static u16 phy[0x1000], radio[0x10000], sprom[SSB_SPROMSIZE_WORDS_R4];
static u16 shm[0x2000], scr[0x100], ihr[0x1000], rcm[32];
static u32 ucode[0x4000];
static u16 *tbl[64];
static u16 tbl_hi;
static int txcur[6], rxcur;
static u32 txs[64][2];
static unsigned txs_r, txs_w;
static u32 mactx_seq;
static bool ready;

static u8 crc8(u8 c, u8 d)
{
	int i;

	c ^= d;
	for (i = 0; i < 8; i++)
		c = c & 1 ? (c >> 1) ^ 0xab : c >> 1;
	return c;
}
static void make_sprom(void)
{
	static const u8 mac[6] = { 0x00, 0x26, 0x5e, 0x12, 0x34, 0x56 };
	int i, n = SSB_SPROMSIZE_WORDS_R4;
	u8 c = 0xff;

#define SP(o) sprom[(o) / 2]
	SP(4) = 0x04da; SP(6) = 0x14e4;
	SP(SSB_SPROM8_BOARDREV) = 0x1300;
	SP(SSB_SPROM8_BFLLO) = 0x0200; SP(SSB_SPROM8_BFLHI) = 0;
	SP(SSB_SPROM8_BFL2LO) = 0x0400;
	for (i = 0; i < 3; i++)
		sprom[SSB_SPROM8_IL0MAC / 2 + i] = mac[2 * i] << 8 | mac[2 * i + 1];
	SP(SSB_SPROM8_CCODE) = 'X' << 8 | '2';
	SP(SSB_SPROM8_ANTAVAIL) = 0x0003;
	SP(SSB_SPROM8_AGAIN01) = 0x0202;
	SP(SSB_SPROM8_TXRXC) = 0x0033;
	SP(SSB_SPROM8_FEM2G) = 0x0210 | (sim_ipa ? 2 : 0) << SSB_SROM8_FEM_EXTPA_GAIN_SHIFT;
	for (i = 0; i < 2; i++) {
		int o = i ? SSB_SROM8_PWR_INFO_CORE1 : SSB_SROM8_PWR_INFO_CORE0;

		SP(o) = 0x2048;
		SP(o + 2) = 0xfe9e; SP(o + 4) = 0x168b; SP(o + 6) = 0xfabf;
	}
	SP(SSB_SPROM8_OFDM2GPO) = 0x2222; SP(SSB_SPROM8_OFDM2GPO + 2) = 0x4422;
	for (i = 0; i < 8; i++)
		sprom[SSB_SPROM8_2G_MCSPO / 2 + i] = i & 1 ? 0x6644 : 0x4422;
	sprom[n - 1] = 8;
	for (i = 0; i < n - 1; i++) {
		c = crc8(c, sprom[i]);
		c = crc8(c, sprom[i] >> 8);
	}
	c = crc8(c, sprom[n - 1]);
	sprom[n - 1] |= (u16)((c ^ 0xff) & 0xff) << 8;
}
static void setup(void)
{
	static const struct { u16 id; u8 rev; u32 base; } core[] = {
		{ BCMA_CORE_CHIPCOMMON, 35, CC }, { BCMA_CORE_80211, 23, D11 }, { BCMA_CORE_PCIE, 14, PCIE },
	};
	int i, n = 0;

	if (ready)
		return;
	ready = true;
	make_sprom();
	for (i = 0; i < 3; i++) {
		erom[n++] = 0x4bf00001 | core[i].id << 8;
		erom[n++] = core[i].rev << 24 | 1 << 14 | 1 << 9 | 1 << 4 | 1;
		erom[n++] = 0x00000003;
		erom[n++] = core[i].base | 5;
		erom[n++] = (core[i].base + WRAP) | 3 << 6 | 5;
	}
	erom[n++] = 0xf;
	win = CC;
	win2 = CC + WRAP;
	for (i = 0; i < 3; i++)
		R(wrap[i], BCMA_IOCTL) = 1;
	R(wrap[1], BCMA_IOCTL) = 0;
	R(wrap[1], BCMA_RESET_CTL) = 1;
}

/* ---- PCI configuration space (what linux.c asks for) */
u32 sim_pci_read(int off)
{
	setup();
	switch (off & ~3) {
	case 0x00: return 0x435714e4;
	case 0x04: return cmd;
	case 0x08: return 0x02800001;
	case 0x2c: return 0x04da14e4;
	case 0x80: return win;
	case 0x94: return irqmask;
	case 0xac: return win2;
	}
	return 0;
}
void sim_pci_write(int off, u32 v)
{
	switch (off) {
	case 0x04: cmd = v; if (!(v & 0x400)) BAD("the interrupt line isn't off\n"); break;
	case 0x80: win = v; break;
	case 0x94: irqmask = v; if (v & 0xff00) BAD("interrupts routed to the PC (%x)\n", v); break;
	case 0xac: win2 = v; break;
	default: break;
	}
}

/* ---- the 802.11 core */
#define O(f) ((unsigned)offsetof(struct d11regs, f))
#define TXR(q, f) (O(fifo64regs[0].dmaxmt) + 0x40 * (q) + (unsigned)offsetof(struct dma64regs, f))
#define RXR(f) (O(fifo64regs[0].dmarcv) + (unsigned)offsetof(struct dma64regs, f))

static bool d11_on(void) { return !(R(wrap[1], BCMA_RESET_CTL) & 1) && (R(wrap[1], BCMA_IOCTL) & 1); }
static bool mac_on(void) { return (R(d11, O(maccontrol)) & (MCTL_EN_MAC | MCTL_PSM_RUN)) == (MCTL_EN_MAC | MCTL_PSM_RUN); }
int sim_channel(void) { return mac_on() ? shm[0xa0 / 2] & 0xff : 0; }

static struct dma64desc *desc(u32 lo, u32 hi, int i)
{
	if (hi != 0x80000000)
		BAD("ring address above 4 GB: %x:%x\n", hi, lo);
	return (struct dma64desc *)(uintptr_t)(lo & ~15u) + i;
}

static int plcp_rate(const u8 *p, bool ofdm)
{
	static const u8 r[16] = { [0xb] = 12, [0xf] = 18, [0xa] = 24, [0xe] = 36, [0x9] = 48, [0xd] = 72, [0x8] = 96, [0xc] = 108 };

	return ofdm ? r[p[0] & 15] : p[0] / 5;		/* 500 kbps units */
}
static void one_frame(int q, const u8 *b, unsigned len)
{
	const struct d11txh *h = (const void *)b;
	const u8 *plcp = b + sizeof(*h), *f = plcp + 6;
	unsigned mpdu = len - sizeof(*h) - 6, plen;
	bool ofdm = (h->PhyTxControlWord & 3) == 1;
	int rate = plcp_rate(plcp, ofdm), acked, tries;
	bool ucast = !(f[4] & 1);

	if (len < sizeof(*h) + 6 + 10) {
		BAD("frame of %u bytes, header included\n", len);
		return;
	}
	if ((h->TxFrameID & 7) != q)
		BAD("frame ID %04x on queue %d\n", h->TxFrameID, q);
	if ((h->PhyTxControlWord & 3) > 1)
		BAD("frame type %d (HT) sent\n", h->PhyTxControlWord & 3);
	if (!rate)
		BAD("rate unknown: PLCP %02x %02x\n", plcp[0], plcp[1]);
	if (ofdm)
		plen = (plcp[0] | plcp[1] << 8 | plcp[2] << 16) >> 5 & 0xfff;
	else {				/* (microseconds; 11 Mbps: with an extension bit) */
		unsigned us = plcp[2] | plcp[3] << 8;

		plen = us * (rate ? rate : 1) / 16;
		if (rate == 22 && (plcp[1] & 0x80))
			plen--;
	}
	if (plen != mpdu + 4)
		BAD("PLCP says %u bytes, frame and checksum are %u (rate %d)\n", plen, mpdu + 4, rate);
	if (ucast != !!(h->MacTxControlLow & 1))
		BAD("answer wanted: %d, for %s\n", h->MacTxControlLow & 1, ucast ? "one station" : "a group");
	if (memcmp(h->TxFrameRA, f + 4, 6))
		BAD("receiver's address not in the header\n");
	if (ucast && !(f[2] | f[3]))
		BAD("no duration in a frame that wants an answer\n");
	sim_tx++;
	acked = ap_tx(f, mpdu, sim_channel());
	tries = ucast && !acked ? 7 : 1;
	if (txs_w - txs_r == 64) {
		BAD("transmit statuses not read\n");
		return;
	}
	txs[txs_w % 64][0] = TXS_V | (acked && ucast ? TX_STATUS_ACK_RCV : 0) | tries << TX_STATUS_FRM_RTX_SHIFT | h->TxFrameID << 16;
	txs[txs_w % 64][1] = ++mactx_seq & 0xffff;
	txs_w++;
	R(d11, O(macintstatus)) |= MI_TFS;
}
static void run_tx(void)
{
	static u8 buf[4096];
	int q;

	if (!mac_on())
		return;
	for (q = 0; q < 6; q++) {
		u32 ctl = R(d11, TXR(q, control)), lo = R(d11, TXR(q, addrlow));
		unsigned end = (R(d11, TXR(q, ptr)) & 0x1fff) / 16, n = 0;

		if (!(ctl & D64_XC_XE) || (ctl & D64_XC_SE))
			continue;
		while (txcur[q] != (int)end) {
			struct dma64desc *d = desc(lo, R(d11, TXR(q, addrhigh)), txcur[q]);
			unsigned l = d->ctrl2 & D64_CTRL2_BC_MASK;

			if (d->addrhigh != 0x80000000)
				BAD("buffer address %x:%x\n", d->addrhigh, d->addrlow);
			if (!n != !!(d->ctrl1 & D64_CTRL1_SOF))
				BAD("start-of-frame bit wrong\n");
			if (n + l > sizeof(buf)) {
				BAD("frame too long\n");
				l = 0;
			}
			memcpy(buf + n, (void *)(uintptr_t)d->addrlow, l);
			n += l;
			txcur[q] = d->ctrl1 & D64_CTRL1_EOT ? 0 : txcur[q] + 1;
			if (d->ctrl1 & D64_CTRL1_EOF) {
				one_frame(q, buf, n);
				n = 0;
			}
		}
	}
}

/* a frame from the air (the access points) */
void chip_air(const u8 *f, unsigned len, int dbm)
{
	u32 mc = R(d11, O(maccontrol));
	const u8 *mac = (u8 *)&rcm[0], *bssid = (u8 *)&rcm[3];
	u16 fc = f[0] | f[1] << 8;
	const u8 *from = (fc & 0x0300) == 0x0200 ? f + 10 : f + 16;
	struct dma64desc *d;
	struct d11rxhdr *h;
	u8 *b;
	unsigned n = 6 + len + 4;

	if (!d11_on() || !mac_on() || !(R(d11, RXR(control)) & D64_RC_RE))
		return;
	if (f[4] & 1) {
		if (memcmp(from, bssid, 6) && !(mc & MCTL_PROMISC) &&
		    !((mc & MCTL_BCNS_PROMISC) && ((fc & 0xfc) == 0x80 || (fc & 0xfc) == 0x50)))
			return;
	} else if (memcmp(f + 4, mac, 6)) {
		return;
	}
	if ((R(d11, RXR(ptr)) & 0x1fff) / 16 == (unsigned)rxcur) {
		BAD("no receive buffers\n");
		return;
	}
	d = desc(R(d11, RXR(addrlow)), R(d11, RXR(addrhigh)), rxcur);
	if (d->addrhigh != 0x80000000 || (d->ctrl2 & D64_CTRL2_BC_MASK) < 38 + n) {
		BAD("receive buffer %x:%x, %u bytes\n", d->addrhigh, d->addrlow, d->ctrl2 & D64_CTRL2_BC_MASK);
		return;
	}
	b = (u8 *)(uintptr_t)d->addrlow;
	memset(b, 0, 38 + 6);
	h = (void *)b;
	h->RxFrameSize = n;
	h->PhyRxStatus_0 = 1;			/* OFDM */
	h->PhyRxStatus_1 = (u8)dbm | (u8)(dbm - 3) << 8;
	h->RxStatus2 = 1 << 8;
	h->RxChan = (shm[0xa0 / 2] & 0xff) << 3 | PHY_TYPE_N;
	h->RxTSFTime = *K->ticks * 1000;
	b[38] = 0xb | (len + 4) << 5;		/* PLCP: 6 Mbps */
	b[39] = (len + 4) >> 3;
	b[40] = (len + 4) >> 11;
	memcpy(b + 44, f, len);
	memset(b + 44 + len, 0xcc, 4);
	if (sim_corrupt && sim_rx % sim_corrupt == 1)
		h->RxStatus1 |= 1;		/* checksum wrong */
	sim_rx++;
	rxcur = d->ctrl1 & D64_CTRL1_EOT ? 0 : rxcur + 1;
	R(d11, O(intctrlregs[0].intstatus)) |= 1 << 16;
}

static u16 phy_read(unsigned a)
{
	unsigned t, o;

	if (!(R(wrap[1], BCMA_IOCTL) & 4))
		BAD("PHY register %x read without its clock\n", a);
	if (a == 0x73 || a == 0x74) {
		if (a == 0x74)
			return tbl_hi;
		t = phy[0x72] >> 10; o = phy[0x72] & 0x3ff;
		phy[0x72]++;
		if (!tbl[t])
			return 0;
		tbl_hi = tbl[t][2 * o + 1];
		return tbl[t][2 * o];
	}
	if (a == 0x78)				/* (commands: done at once) */
		return phy[a] & ~3;
	if (a == 0xc0)
		return phy[a] & ~0xc000;
	if (a == 0x129)
		return phy[a] & ~1;
	if (a == 0x2be)
		return 0;
	return phy[a & 0xfff];
}
static void phy_write(unsigned a, u16 v)
{
	if (!(R(wrap[1], BCMA_IOCTL) & 4))
		BAD("PHY register %x written without its clock\n", a);
	if (a == 0x74)
		tbl_hi = v;
	if (a == 0x73) {
		unsigned t = phy[0x72] >> 10, o = phy[0x72] & 0x3ff;

		phy[0x72]++;
		if (!tbl[t])
			tbl[t] = zalloc(0x400 * 4);
		if (tbl[t]) {
			tbl[t][2 * o] = v;
			tbl[t][2 * o + 1] = tbl_hi;
		}
		return;
	}
	phy[a & 0xfff] = v;
}
static u16 radio_read(unsigned a)
{
	a &= sim_phyrev >= 7 ? ~0x200 : ~0x100;		/* (the "read" bit) */
	if (sim_phyrev >= 7 && (a == 0x15e || a == 0x163))
		return radio[a] | 0x03;		/* (calibration done bits) */
	return radio[a];
}

static u16 *obj16(bool hi)
{
	u32 a = R(d11, O(objaddr)), i = a & 0xffff;

	switch (a & OBJADDR_SEL_MASK) {
	case OBJADDR_SHM_SEL: return &shm[(2 * i + hi) & 0x1fff];
	case OBJADDR_SCR_SEL: return hi ? NULL : &scr[i & 0xff];
	case OBJADDR_IHR_SEL: return hi ? NULL : &ihr[i & 0xfff];
	case OBJADDR_UCM_SEL: return (u16 *)&ucode[i & 0x3fff] + hi;
	}
	return NULL;
}

static u32 d11_read(unsigned o, int size)
{
	u32 v;

	if (!d11_on()) {
		BAD("802.11 core register %x read while it's off\n", o);
		return ~0u;
	}
	if (o == O(macintstatus))
		run_tx();
	switch (o) {
	case O(objdata): case O(objdata) + 2:
		if (size == 2) {
			u16 *p = obj16(o & 2);
			return p ? *p : 0;
		} else {
			u16 *a = obj16(0), *b = obj16(1);
			v = (a ? *a : 0) | (b ? *b : 0) << 16;
			if (R(d11, O(objaddr)) & OBJADDR_RINC)
				R(d11, O(objaddr))++;
			return v;
		}
	case O(macintstatus):
		v = R(d11, o);
		if (R(d11, O(intctrlregs[0].intstatus)) & R(d11, O(intctrlregs[0].intmask)))
			v |= MI_DMAINT;
		if (txs_r != txs_w)
			v |= MI_TFS;
		if (sim_crash) {		/* (the microcode's watchdog) */
			sim_crash = 0;
			v |= MI_GP0;
		}
		return v;
	case O(frmtxstatus): return txs_r == txs_w ? 0 : txs[txs_r % 64][0];
	case O(frmtxstatus2):
		return txs_r == txs_w ? 0 : txs[txs_r++ % 64][1];
	case O(phydebug): return sim_rfkill ? 1 << 16 : 0;
	case O(clk_ctl_st):
		v = R(d11, o) & 0xffff;
		return v | CCS_ALPAVAIL | CCS_HTAVAIL | (v & 0x700) << 16;
	case O(tsf_timerlow): return *K->ticks * 1000;
	case O(tsf_timerhigh): return 0;
	case O(phyversion): return 0x9000 | PHY_TYPE_N << 8 | sim_phyrev;
	case O(phyregdata): return phy_read(((u16 *)d11)[O(phyregaddr) / 2]);
	case O(phy4wdatalo): case O(phy4wdatahi): {
		unsigned a = ((u16 *)d11)[O(phy4waddr) / 2];
		u32 id = (sim_phyrev >= 7 ? 0x02057000 : 0x02056000) | (u32)sim_radiorev << 28;

		if (a == 1)
			return o == O(phy4wdatalo) ? id & 0xffff : id >> 16;
		return o == O(phy4wdatalo) ? radio_read(a) : 0;
	}
	}
	if (o >= O(fifo64regs[0]) && o < O(fifo64regs[0]) + 6 * 0x40) {
		unsigned q = (o - O(fifo64regs[0])) / 0x40, r = (o - O(fifo64regs[0])) % 0x40;

		if (r == 0x10) {		/* transmit status 0 */
			u32 c = R(d11, TXR(q, control));
			run_tx();
			return txcur[q] * 16 | (!(c & 1) ? D64_XS0_XS_DISABLED : (c & 2) ? D64_XS0_XS_IDLE :
				txcur[q] == (int)(R(d11, TXR(q, ptr)) & 0x1fff) / 16 ? D64_XS0_XS_IDLE : D64_XS0_XS_ACTIVE);
		}
		if (r == 0x14)
			return txcur[q] * 16;
		if (r == 0x30)
			return q ? 0 : rxcur * 16 | (R(d11, RXR(control)) & 1 ? D64_RS0_RS_ACTIVE : 0);
		if (r == 0x34)
			return q ? 0 : rxcur * 16;
	}
	if (size == 2)
		return ((u16 *)d11)[o / 2];
	return R(d11, o & ~3u);
}
static void d11_write(unsigned o, u32 v, int size)
{
	u32 was;

	if (!d11_on()) {
		BAD("802.11 core register %x written (%x) while it's off\n", o, v);
		return;
	}
	switch (o) {
	case O(objdata): case O(objdata) + 2:
		if ((R(d11, O(objaddr)) & OBJADDR_SEL_MASK) == OBJADDR_UCM_SEL)
			sim_ucode_words++;
		if (size == 2) {
			u16 *p = obj16(o & 2);
			if (p)
				*p = v;
		} else {
			u16 *a = obj16(0), *b = obj16(1);
			if (a)
				*a = v;
			if (b)
				*b = v >> 16;
			if (R(d11, O(objaddr)) & OBJADDR_WINC)
				R(d11, O(objaddr))++;
		}
		return;
	case O(macintstatus): R(d11, o) &= ~v; return;
	case O(intctrlregs[0].intstatus): R(d11, o) &= ~v; return;
	case O(maccontrol):
		was = R(d11, o);
		R(d11, o) = v;
		if ((v & MCTL_PSM_RUN) && !(was & MCTL_PSM_RUN)) {
			if (!ucode[0] || sim_ucode_words < 1000)
				BAD("the microcode was started, but only %lu words were loaded\n", sim_ucode_words);
			LOG("microcode running (%lu words, first %08x)\n", sim_ucode_words, ucode[0]);
			memset(shm, 0, sizeof(shm));
			shm[0] = 610; shm[1] = 812;
			R(d11, O(macintstatus)) |= MI_MACSSPNDD;
		}
		if ((was & MCTL_EN_MAC) && !(v & MCTL_EN_MAC) && (v & MCTL_PSM_RUN))
			R(d11, O(macintstatus)) |= MI_MACSSPNDD;
		return;
	case O(phyregdata): phy_write(((u16 *)d11)[O(phyregaddr) / 2], v); return;
	case O(phyregaddr):
		((u16 *)d11)[o / 2] = v;
		if (size == 4)			/* (address and data in one) */
			phy_write(v & 0xffff, v >> 16);
		return;
	case O(phy4wdatalo): radio[((u16 *)d11)[O(phy4waddr) / 2]] = v; return;
	case O(rcm_mat_data): {
		u16 *c = &((u16 *)d11)[O(rcm_ctl) / 2];
		rcm[*c & 31] = v;
		(*c)++;
		return;
	}
	}
	if (o >= O(fifo64regs[0]) && o < O(fifo64regs[0]) + 6 * 0x40) {
		unsigned q = (o - O(fifo64regs[0])) / 0x40, r = (o - O(fifo64regs[0])) % 0x40;

		if (r == 0x08 || r == 0x28)
			v &= ~0xfffu;		/* (rings start on 4 KB: the driver looks) */
		if (r == 0x00 && !(v & 1))
			txcur[q] = 0;
		if (r == 0x20 && !(v & 1) && !q)
			rxcur = 0;
		R(d11, o & ~3u) = v;
		if (r == 0x04 || r == 0x00)
			run_tx();
		return;
	}
	if (size == 2)
		((u16 *)d11)[o / 2] = v;
	else if (size == 1)
		((u8 *)d11)[o] = v;
	else
		R(d11, o & ~3u) = v;
}

/* ---- the rest of the bus */
static u32 pmu(unsigned o, u32 v, bool wr)
{
	static const unsigned at[3] = { 0x650, 0x658, 0x660 };
	int k = (o - 0x650) / 8;

	if (wr)
		pmu_reg[k][R(cc, at[k]) & 31] = v;
	return pmu_reg[k][R(cc, at[k]) & 31];
}
static u32 bus(u32 a, u32 v, int size, bool wr)
{
	unsigned o = a & 0xfff, c = (a >> 12) & 0xf;

	if (a >= EROM && a < EROM + sizeof(erom))
		return erom[o / 4];
	if (a >= CC + WRAP && a < CC + WRAP + 0x3000) {
		if (wr) {
			if (c == 1 && o == BCMA_RESET_CTL && (v & 1)) {
				memset(d11, 0, sizeof(d11));
				memset(txcur, 0, sizeof(txcur));
				rxcur = 0;
				txs_r = txs_w;
			}
			R(wrap[c], o) = v;
			return 0;
		}
		return o == BCMA_IOST ? (c == 1 ? SISF_2G_PHY | SISF_FCLKA : 0) : o == BCMA_RESET_ST ? 0 : R(wrap[c], o);
	}
	if (a >= D11 && a < D11 + 0x1000) {
		if (!wr)
			return d11_read(o, size);
		d11_write(o, v, size);
		return 0;
	}
	if (a >= PCIE && a < PCIE + 0x1000) {
		u16 *h = (u16 *)pcie + o / 2;

		if (wr) {
			if (size == 2)
				*h = v;
			else
				R(pcie, o) = v;
			return 0;
		}
		return size == 2 ? *h : o == 0x128 ? R(pcie, o) | 0x100 : R(pcie, o);
	}
	if (a >= CC && a < CC + 0x1000) {
		if (o >= 0x800 && o < 0x800 + sizeof(sprom) && !wr)
			return size == 2 ? sprom[(o - 0x800) / 2] : 0xffffffff;
		if (o >= 0x650 && o < 0x668 && (o & 4))
			return pmu(o, v, wr);
		if (wr) {
			R(cc, o) = v;
			return 0;
		}
		switch (o) {
		case 0x00: return 43225 | 1 << 16 | 1 << 28;
		case 0x04: return BCMA_CC_CAP_PMU | BCMA_CC_CAP_SPROM | 5 << 19;
		case 0xfc: return EROM;
		case 0x190: return 1;
		case 0x1e0: return R(cc, o) | CCS_ALPAVAIL | CCS_HTAVAIL;
		case 0x604: return 0x0a08 | 10;
		}
		return R(cc, o);
	}
	BAD("bus address %08x %s\n", a, wr ? "written" : "read");
	return ~0u;
}

/* BAR 0: 4 KB windows: the core in register 80h, the one in ACh, PCIe, ChipCommon */
#define BAR 0x70000000u
void *sim_bar(void) { return (void *)BAR; }
static u32 where(u32 p)
{
	unsigned o = p - BAR;

	switch (o >> 12) {
	case 0: return win + (o & 0xfff);
	case 1: return win2 + (o & 0xfff);
	case 2: return PCIE + (o & 0xfff);
	case 3: return CC + (o & 0xfff);
	}
	return 0;
}
u32 sim_read(const volatile void *p, int size)
{
	return bus(where((u32)(uintptr_t)p), 0, size, false);
}
void sim_write(volatile void *p, u32 v, int size)
{
	bus(where((u32)(uintptr_t)p), v, size, true);
}
