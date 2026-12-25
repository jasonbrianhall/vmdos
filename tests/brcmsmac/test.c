/* BRCMSIM.VMD on the PC that builds it (see the Makefile): the whole module,
   linked as the kernel links it, on a stand-in kernel. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sys/mman.h>
#include "../../src/vmd.h"

extern const struct vmd_module vmd_module;
extern int sim_errors, sim_phyrev, sim_radiorev, sim_rfkill, sim_corrupt, sim_ipa, sim_crash;
extern unsigned long sim_tx, sim_rx;

static int bad, quiet;
#define CHECK(c, ...) do { if (c) printf("ok   " __VA_ARGS__); else { bad++; printf("FAIL " __VA_ARGS__); } printf("\n"); } while (0)

static volatile uint32_t ticks = 5000;
static const struct vmd_netdev_ops *ops;
static struct vmd_card card;
static uint8_t *fw[2]; static uint32_t fwlen[2];
static int no_fw, warned;
static unsigned long long us;
static int pong, bcst, other;

static void k_logv(const char *f, __builtin_va_list a)
{
	char b[512];

	vsnprintf(b, sizeof(b), f, a);
	if (strstr(b, "warning at"))
		warned++;
	if (!quiet)
		fputs(b, stdout);
}
static void k_log(const char *f, ...) { va_list a; va_start(a, f); k_logv(f, a); va_end(a); }
static void *k_alloc(uint32_t n)
{
	/* (below 2 GB, guard pages round it) */
	char *p = mmap(0, n + 12288, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	mprotect(p, 4096, PROT_NONE);
	mprotect(p + 4096 + ((n + 4095) & ~4095u), 4096, PROT_NONE);
	return p + 4096;
}
static void k_free(void *p, uint32_t n) {}
static void k_udelay(uint32_t n) { us += n; }
static uint32_t k_read(const struct vmd_pci *d, int off)
{
	return off == 0 ? 0x20001022 : off == 8 ? 0x02000010 : off == 0x2c ? 0x04da14e4 : 0;
}
static void k_write(const struct vmd_pci *d, int off, uint32_t v) {}
static volatile void *k_bar(const struct vmd_pci *d, int b, uint32_t l) { return 0; }
static int k_d0(const struct vmd_pci *d) { return 0; }
static int k_reg(const struct vmd_netdev_ops *o)
{
	ops = o;
	if (!o->match(0x20001022, 0))
		return 0;
	card.ops = o;
	card.pci.dev = 3;
	card.vendor = 0x1022;
	card.device = 0x2000;
	return o->start(&card);
}
static void k_rx(struct vmd_card *c, const uint8_t *f, unsigned len)
{
	if (len > 18 && f[12] == 0x88 && f[13] == 0xb5) {
		if (!memcmp(f + 14, "pong", 4))
			pong++;
		else if (!memcmp(f + 14, "bcst", 4))
			bcst++;
	} else {
		other++;
	}
}
static int k_room(struct vmd_card *c) { return 1; }
static const void *k_fw(const char *n, uint32_t *len)
{
	int i = !strcmp(n, "brcm/bcm43xx-0.fw") ? 0 : !strcmp(n, "brcm/bcm43xx_hdr-0.fw") ? 1 : -1;

	if (i < 0 || no_fw)
		return 0;
	*len = fwlen[i];
	return fw[i];
}
static struct vmd_kapi kapi = {
	.size = sizeof(kapi), .abi = VMD_ABI, .log = k_log, .logv = k_logv, .page_alloc = k_alloc, .page_free = k_free,
	.udelay = k_udelay, .ticks = &ticks, .pci_read = k_read, .pci_write = k_write, .map_bar = k_bar, .pci_d0 = k_d0,
	.register_netdev = k_reg, .rx = k_rx, .rx_room = k_room, .firmware = k_fw,
};

static unsigned long long worst;
static void run(int ms)
{
	while (ms--) {
		unsigned long long t = us;

		ticks++;
		ops->tick(&card);
		if (us - t > worst)
			worst = us - t;
	}
}
static void status(void)
{
	char b[4096];

	b[0] = 0;
	ops->control(&card, VMD_CTL_STATUS, b, sizeof(b));
	printf("%s\n", b);
}
static int join(const char *ssid, const char *key, int secs)
{
	struct vmd_wifi_status s;
	int i;

	ops->wifi->connect(&card, ssid, key);
	for (i = 0; i < secs * 10; i++) {
		run(100);
		memset(&s, 0, sizeof(s));
		ops->wifi->status(&card, &s);
		if (s.state == VMD_WIFI_JOINED || s.state == VMD_WIFI_FAILED)
			break;
	}
	printf("     state %d, channel %d, signal %d, \"%s\" after %d.%d s\n", s.state, s.channel, s.signal, s.error_text, i / 10, i % 10);
	return s.state;
}
static int echo(int n)
{
	uint8_t f[600];
	int i;

	pong = bcst = 0;
	for (i = 0; i < n; i++) {
		memset(f, i, sizeof(f));
		memset(f, 0xff, 6);
		memcpy(f + 6, card.mac, 6);
		f[12] = 0x88;
		f[13] = 0xb5;
		memcpy(f + 14, "ping", 4);
		ops->send(&card, f, 100 + (i * 37) % 500);
		run(20);
	}
	run(200);
	printf("     %d sent, %d answers, %d as broadcasts\n", n, pong, bcst);
	return pong >= n && bcst >= n;
}
static void load(const char *dir, const char *n, int i)
{
	char p[512];
	FILE *f;

	snprintf(p, sizeof(p), "%s/%s", dir, n);
	f = fopen(p, "rb");
	if (!f) {
		printf("no %s\n", p);
		exit(2);
	}
	fw[i] = malloc(1 << 20);
	fwlen[i] = fread(fw[i], 1, 1 << 20, f);
	fclose(f);
}

int main(int argc, char **argv)
{
	struct vmd_wifi_net nets[20];
	int i, n, open = 0, wpa = 0, rc;
	const char *what = argc > 4 ? argv[4] : "";

	setvbuf(stdout, 0, _IONBF, 0);
	load(argv[1], "bcm43xx-0.fw", 0);
	load(argv[1], "bcm43xx_hdr-0.fw", 1);
	sim_phyrev = atoi(argv[2]);
	sim_radiorev = atoi(argv[3]);
	no_fw = !strcmp(what, "nofw");
	sim_rfkill = !strcmp(what, "rfkill");
	sim_corrupt = !strcmp(what, "corrupt") ? 5 : 0;
	sim_ipa = strcmp(what, "epa");
	printf("==== PHY rev %d, radio rev %d %s\n", sim_phyrev, sim_radiorev, what);

	rc = vmd_module.init(&kapi);
	CHECK(rc == 0, "the module loads (%d)", rc);
	if (rc)
		return 1;
	CHECK(card.mac[0] == 0 && card.mac[1] == 0x26 && card.mac[5] == 0x56, "MAC address from the SPROM");
	ops->wifi->scan_start(&card);
	for (i = 0; i < 200 && (n = ops->wifi->scan_results(&card, nets, 20)) < 0; i++)
		run(100);
	for (i = 0; i < n; i++) {
		printf("     \"%s\" channel %d, %d dBm, security %d\n", nets[i].ssid, nets[i].channel, nets[i].signal, nets[i].security);
		open |= !strcmp(nets[i].ssid, "vmdos-sim") && nets[i].channel == 6;
		wpa |= !strcmp(nets[i].ssid, "vmdos-wpa") && nets[i].channel == 11 && nets[i].security == VMD_WIFI_WPA2;
	}
	if (no_fw) {
		CHECK(!open && !wpa, "no firmware: nothing found, no crash");
		status();
		goto out;
	}
	if (sim_rfkill) {
		CHECK(!open && !wpa, "the switch off: nothing found");
		status();
		sim_rfkill = 0;
		run(3000);
		CHECK(join("vmdos-wpa", "vmdospass1", 30) == VMD_WIFI_JOINED, "joined once the switch is on");
		goto out;
	}
	CHECK(open && wpa, "scan: both networks");
	CHECK(join("vmdos-sim", "", 20) == VMD_WIFI_JOINED, "joined the open network");
	CHECK(sim_corrupt || echo(20), "data there and back");
	CHECK(join("vmdos-wpa", "wrongpass9", 30) == VMD_WIFI_FAILED, "a wrong passphrase is refused");
	CHECK(join("vmdos-wpa", "vmdospass1", 30) == VMD_WIFI_JOINED, "joined the WPA2 network");
	CHECK(sim_corrupt || echo(60), "encrypted data there and back");
	quiet = 1;
	run(60000);			/* (the watchdog, periodic calibrations) */
	quiet = 0;
	CHECK(sim_corrupt || echo(20), "data after a minute");
	sim_crash = 1;
	run(3000);
	CHECK(sim_crash == 0 && (sim_corrupt || echo(20)), "the microcode crashed: the card starts again, still joined");
	status();
	ops->wifi->disconnect(&card);
	run(500);
	CHECK(join("vmdos-wpa", "vmdospass1", 30) == VMD_WIFI_JOINED, "radio off, on, and joined again");
	CHECK(sim_corrupt || echo(20), "data again");
	ops->wifi->disconnect(&card);
	run(100);
 out:
	CHECK(sim_errors == 0, "the pretend chip saw %d driver errors", sim_errors);
	printf("     driver warnings: %d; longest tick %llu us; sent %lu, received %lu\n", warned, worst, sim_tx, sim_rx);
	printf("%s\n", bad ? "FAILED" : "PASSED");
	return bad != 0;
}
