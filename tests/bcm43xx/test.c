/* See the Makefile: the crypto against published vectors, then loading,
   scanning, joining, sending and what can go wrong, for each protocol
   version the driver speaks. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sys/mman.h>
#include "../../src/vmd.h"

extern const struct vmd_module vmd_module;
extern int sim_proto, sim_dma_idx, sim_errors, sim_ssb, sim_mute, sim_own_rsn, sim_keys_pair, sim_keys_group, sim_echoed, sim_rekey, sim_kick;
void sha1(const void *, unsigned, uint8_t *);
void hmac_sha1(const uint8_t *, unsigned, const void *, unsigned, uint8_t *);
void prf_sha1(const uint8_t *, unsigned, const char *, const void *, unsigned, uint8_t *, unsigned);
void wpa_pmk(const char *, const char *, unsigned, uint8_t *);
void aes_encrypt(const uint8_t *, const uint8_t *, uint8_t *);
void aes_decrypt(const uint8_t *, const uint8_t *, uint8_t *);
int aes_unwrap(const uint8_t *, const uint8_t *, unsigned, uint8_t *);
uint8_t *bcm_nvram(const uint8_t *, uint32_t, unsigned, uint32_t *);
int bcm_identify(char *, unsigned);
void sim_chip_reset(void);
int vmdlib_init(const struct vmd_kapi *, uint32_t);

static int bad;
#define CHECK(c, ...) do { if (c) printf("ok   " __VA_ARGS__); else { bad++; printf("FAIL " __VA_ARGS__); } printf("\n"); } while (0)

static volatile uint32_t ticks = 1000;
static const struct vmd_netdev_ops *ops;
static struct vmd_card card;
static uint8_t *fwimg; static uint32_t fwlen = 626140;
static const char *nvtext;
static int got88b5, got_other, room = 1;
static uint32_t pci_id = 0x20001022;
static int (*ctl)(int, void *, unsigned);

static void k_logv(const char *f, __builtin_va_list a) { vprintf(f, a); }
static void k_log(const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); }
static void *k_alloc(uint32_t n)
{
    void *p = mmap(0, n + 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);   /* (guard pages round it) */
    mprotect(p, 4096, PROT_NONE);
    mprotect((char *)p + 4096 + ((n + 4095) & ~4095u), 4096 - (n & 4095 ? 0 : 0), PROT_NONE);
    return (char *)p + 4096;
}
static void k_free(void *p, uint32_t n) {}
static void k_udelay(uint32_t us) {}
static uint32_t k_read(const struct vmd_pci *d, int off)
{
    if (d->bus || d->dev != 3 || d->fn) return 0xFFFFFFFF;
    return off == 0 ? pci_id : off == 8 ? 0x02800001 : off == 0x2C ? 0x000B1028 : 0;
}
static void k_write(const struct vmd_pci *d, int off, uint32_t v) {}
static volatile void *k_bar(const struct vmd_pci *d, int b, uint32_t l) { return 0; }
static int k_d0(const struct vmd_pci *d) { return 0; }
static int k_reg(const struct vmd_netdev_ops *o)
{
    ops = o;
    if (!o->match(pci_id, 0)) return 0;
    memset(&card, 0, sizeof card);
    card.ops = o; card.pci.dev = 3; card.vendor = pci_id & 0xFFFF; card.device = pci_id >> 16;
    return o->start(&card);
}
static void k_rx(struct vmd_card *c, const uint8_t *f, unsigned len) { if (f[12] == 0x88 && f[13] == 0xB5) got88b5++; else got_other++; }
static int k_room(struct vmd_card *c) { return room; }
static const void *k_fw(const char *name, uint32_t *len)
{
    if (!strcmp(name, "brcm/brcmfmac4350-pcie.bin") && fwimg) { *len = fwlen; return fwimg; }
    if (!strcmp(name, "brcm/brcmfmac4350-pcie.txt") && nvtext) { *len = strlen(nvtext); return nvtext; }
    if (!strcmp(name, "brcm/brcmfmac4350-pcie.clm_blob")) { if (len) *len = 5000; return fwimg; }
    return 0;
}
static int k_ctl(int (*f)(int, void *, unsigned)) { ctl = f; return 0; }
static struct vmd_kapi kapi = {
    .size = sizeof(struct vmd_kapi), .abi = VMD_ABI, .log = k_log, .logv = k_logv, .page_alloc = k_alloc, .page_free = k_free, .udelay = k_udelay,
    .ticks = &ticks, .pci_read = k_read, .pci_write = k_write, .map_bar = k_bar, .pci_d0 = k_d0, .register_netdev = k_reg, .rx = k_rx,
    .rx_room = k_room, .firmware = k_fw, .set_control = k_ctl,
};

static void run(int ms) { while (ms--) { ticks++; ops->tick(&card); ops->poll(&card); } }
static struct vmd_wifi_status st;
static int state(void) { memset(&st, 0, sizeof st); ops->wifi->status(&card, &st); return st.state; }
static int until(int want, int ms) { while (ms-- > 0 && state() != want) run(1); return state() == want; }
static void hex(const char *h, uint8_t *o) { unsigned v; for (; *h; h += 2) { sscanf(h, "%2x", &v); *o++ = (uint8_t)v; } }
static int is(const uint8_t *p, const char *h) { uint8_t t[128]; hex(h, t); return !memcmp(p, t, strlen(h) / 2); }

static void crypto(void)
{
    uint8_t o[128], k[64], d[64];
    sha1("abc", 3, o);
    CHECK(is(o, "a9993e364706816aba3e25717850c26c9cd0d89d"), "SHA-1 \"abc\" (FIPS 180)");
    sha1("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, o);
    CHECK(is(o, "84983e441c3bd26ebaae4aa1f95129e5e54670f1"), "SHA-1, two blocks");
    hmac_sha1((const uint8_t *)"Jefe", 4, "what do ya want for nothing?", 28, o);
    CHECK(is(o, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79"), "HMAC-SHA1 (RFC 2202)");
    wpa_pmk("password", "IEEE", 4, o);
    CHECK(is(o, "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e"), "passphrase to PMK (802.11i H.4, 1)");
    wpa_pmk("ThisIsAPassword", "ThisIsASSID", 11, o);
    CHECK(is(o, "0dc0d6eb90555ed6419756b9a15ec3e3209b63df707dd508d14581f8982721af"), "passphrase to PMK (802.11i H.4, 2)");
    memset(k, 0x0b, 20);
    prf_sha1(k, 20, "prefix", "Hi There", 8, o, 64);
    CHECK(is(o, "bcd4c650b30b9684951829e0d75f9d54b862175ed9f00606e17d8da35402ffee75df78c3d31e0f889f012120c0862beb67753e7439ae242edb8373698356cf5a"),
          "PRF (802.11i H.3)");
    hex("000102030405060708090a0b0c0d0e0f", k); hex("00112233445566778899aabbccddeeff", d);
    aes_encrypt(k, d, o);
    CHECK(is(o, "69c4e0d86a7b0430d8cdb78070b4c55a"), "AES-128 encrypt (FIPS 197)");
    aes_decrypt(k, o, o);
    CHECK(!memcmp(o, d, 16), "AES-128 decrypt");
    hex("1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5", d);
    CHECK(!aes_unwrap(k, d, 24, o) && is(o, "00112233445566778899aabbccddeeff"), "key unwrap (RFC 3394)");
    d[9] ^= 1;
    CHECK(aes_unwrap(k, d, 24, o), "key unwrap refuses a changed one");
}

static void nvram(void)
{
    uint32_t n; uint8_t *p;
    static const char a[] = "# a comment\r\nboardtype=0x1234\r\n\r\nRAW1=80 12\r\nboardrev=0x11 # why\r\nmacaddr=00:90:4c:c5:12:38\r\n";
    p = bcm_nvram((const uint8_t *)a, sizeof a - 1, 1, &n);
    CHECK(p && !memcmp(p, "boardtype=0x1234\0boardrev=0x11 \0macaddr=00:90:4c:c5:12:38\0", 59) && !(n & 3) &&
          ((*(uint32_t *)(p + n - 4) ^ *(uint32_t *)(p + n - 4) >> 16) & 0xFFFF) == 0xFFFF && (*(uint32_t *)(p + n - 4) & 0xFFFF) == n / 4 - 1,
          "NVRAM: lines, comments, length word");
    static const char v1[] = "devpath0=pcie/1/1\ndevpath1=pcie/1/4\n0:x=a\n1:x=b\n1:boardrev=0x2\n";
    p = bcm_nvram((const uint8_t *)v1, sizeof v1 - 1, 4, &n);
    CHECK(p && !memcmp(p, "x=b\0boardrev=0x2\0\0", 18), "NVRAM: several cards, short form");
    static const char v2[] = "pcie/1/1/x=a\npcie/1/4/x=b\n";
    p = bcm_nvram((const uint8_t *)v2, sizeof v2 - 1, 4, &n);
    CHECK(p && !memcmp(p, "x=b\0boardrev=0xff\0\0", 19), "NVRAM: several cards, long form");
}

static void send88b5(void)
{
    uint8_t f[60];
    memset(f, 0, sizeof f); memset(f, 0xFF, 6); memcpy(f + 6, "\1\2\3\4\5\6", 6); f[12] = 0x88; f[13] = 0xB5; strcpy((char *)f + 14, "hello");
    CHECK(ops->send(&card, f, 60) == 1, "  a frame is taken");
}

static void whole(int proto, int idx)
{
    struct vmd_wifi_net n[48];
    char buf[2048];
    int k, seen = 0, p, g;
    printf("---- protocol %d, indices %s\n", proto, idx ? idx == 2 ? "in our memory (2 bytes)" : "in our memory (4 bytes)" : "in the chip's");
    sim_errors = 0;
    CHECK(!memcmp(card.mac, "\0\x10\x18\x43\x50\1", 6), "its address: %02x:%02x:%02x", card.mac[3], card.mac[4], card.mac[5]);
    CHECK(state() == VMD_WIFI_OFF && !ops->link(&card), "radio off at first");

    CHECK(ops->wifi->scan_start(&card) == 0 && ops->wifi->scan_results(&card, n, 48) == -VMD_CTL_PENDING, "scan begins");
    for (k = 0; k < 3000 && ops->wifi->scan_results(&card, n, 48) == -VMD_CTL_PENDING; k++) run(1);
    k = ops->wifi->scan_results(&card, n, 48);
    CHECK(k == 7, "scan: %d networks", k);
    for (int i = 0; i < k; i++) {
        printf("     %-11s ch %3d %4d dBm security %d\n", n[i].ssid, n[i].channel, n[i].signal, n[i].security);
        if (!strcmp(n[i].ssid, "vmdos-wpa")) seen |= (n[i].channel == 36 && n[i].signal == -45 && n[i].security == VMD_WIFI_WPA2);
        if (!strcmp(n[i].ssid, "vmdos-ent")) seen |= (n[i].security == VMD_WIFI_ENTERPRISE) << 1;
        if (!strcmp(n[i].ssid, "vmdos-wep")) seen |= (n[i].security == VMD_WIFI_WEP) << 2;
        if (!strcmp(n[i].ssid, "vmdos-sim")) seen |= (n[i].security == VMD_WIFI_OPEN) << 3;
    }
    CHECK(seen == 15, "  the right ones (%x)", seen);

    ops->wifi->connect(&card, "vmdos-sim", "");
    CHECK(until(VMD_WIFI_JOINED, 3000) && ops->link(&card), "joins an open network");
    got88b5 = 0; send88b5(); run(5);
    CHECK(got88b5 == 1, "  and the answer comes back");

    ops->wifi->connect(&card, "vmdos-wpa", "vmdospass1");
    CHECK(until(VMD_WIFI_JOINED, 3000), "joins a WPA2 one: %s", st.error_text);
    CHECK(st.channel == 36 && st.signal == -45 && sim_keys_pair == 1 && sim_keys_group == 1, "  the stronger access point (channel %d), one key each (%d, %d)",
          st.channel, sim_keys_pair, sim_keys_group);
    got88b5 = 0; send88b5(); run(5);
    CHECK(got88b5 == 1, "  and the answer comes back");
    p = sim_keys_pair; g = sim_keys_group; sim_rekey = 1; run(20);
    CHECK(sim_keys_pair == p && sim_keys_group == g + 1 && state() == VMD_WIFI_JOINED, "  a new group key");
    ops->wifi->scan_start(&card); run(400);
    CHECK(ops->wifi->scan_results(&card, n, 48) == 7 && state() == VMD_WIFI_JOINED, "  scans while joined");
    for (k = got88b5 = 0; k < 3000 && state() == VMD_WIFI_JOINED; k++) { uint8_t f[1514]; memset(f, 0, 1514); memset(f, 0xFF, 6); f[12] = 0x88; f[13] = 0xB5; for (int w = 0; w < 100 && !ops->send(&card, f, 60 + k % 1455); w++) run(1); if (k % 40 == 39) run(1); }
    run(20);
    CHECK(got88b5 == 3000, "  3000 frames there and back (%d)", got88b5);
    ops->set_mac(&card, (const uint8_t *)"\2\1\2\3\4\5");
    CHECK(until(VMD_WIFI_JOINED, 3000) && !memcmp(card.mac, "\2\1\2\3\4\5", 6), "takes DOS's address and joins again");
    got88b5 = 0; send88b5(); run(5);
    CHECK(got88b5 == 1, "  and the answer comes back");
    sim_kick = 1; run(3);
    CHECK(state() == VMD_WIFI_FAILED && !ops->link(&card), "sent away: %s", st.error_text);
    CHECK(until(VMD_WIFI_JOINED, 9000), "  joins again by itself");

    ops->wifi->connect(&card, "vmdos-mix", "vmdospass1");
    CHECK(until(VMD_WIFI_JOINED, 3000), "joins WPA2 with a TKIP group key: %s", st.error_text);
    ops->wifi->connect(&card, "vmdos-hid", "vmdospass1");
    CHECK(until(VMD_WIFI_JOINED, 3000), "joins a hidden network: %s", st.error_text);
    sim_own_rsn = 1;
    ops->wifi->connect(&card, "vmdos-wpa", "vmdospass1");
    CHECK(until(VMD_WIFI_JOINED, 3000), "joins when the firmware changes the RSN element: %s", st.error_text);
    sim_own_rsn = 0;

    ops->wifi->connect(&card, "vmdos-wpa", "wrongpass1");
    CHECK(until(VMD_WIFI_FAILED, 9000) && strstr(st.error_text, "passphrase?"), "wrong passphrase: %s", st.error_text);
    ops->wifi->connect(&card, "nowhere", "vmdospass1");
    CHECK(until(VMD_WIFI_FAILED, 3000) && strstr(st.error_text, "not found"), "no such network: %s", st.error_text);
    ops->wifi->connect(&card, "vmdos-wpa", "");
    CHECK(until(VMD_WIFI_FAILED, 3000) && strstr(st.error_text, "needs a"), "no passphrase: %s", st.error_text);
    ops->wifi->connect(&card, "vmdos-wpa3", "vmdospass1");
    CHECK(until(VMD_WIFI_FAILED, 3000) && strstr(st.error_text, "WPA3"), "WPA3: %s", st.error_text);
    ops->wifi->connect(&card, "vmdos-ent", "vmdospass1");
    CHECK(until(VMD_WIFI_FAILED, 3000) && strstr(st.error_text, "enterprise"), "802.1X: %s", st.error_text);
    CHECK(ops->control(&card, VMD_CTL_STATUS, buf, sizeof buf) == 0, "status:\n%s", buf);
    strcpy(buf, "console");
    CHECK(ops->control(&card, VMD_CTL_SET, buf, sizeof buf) == 0 && strstr(buf, "RTE"), "console: %s", buf);
    CHECK(ops->wifi->disconnect(&card) == 0 && state() == VMD_WIFI_OFF, "disconnects");
    run(50);

    ops->wifi->connect(&card, "vmdos-wpa", "vmdospass1");
    until(VMD_WIFI_JOINED, 3000);
    sim_mute = 2;
    ticks += 2000; state();
    CHECK(state() == VMD_WIFI_FAILED, "the firmware hangs: %s", st.error_text);
    sim_mute = 0;
    ops->wifi->connect(&card, "vmdos-wpa", "vmdospass1");
    CHECK(until(VMD_WIFI_JOINED, 3000), "  a new join starts it again: %s", st.error_text);
    ops->wifi->disconnect(&card);
    CHECK(sim_errors == 0, "nothing the chip objected to (%d)", sim_errors);
    bad += sim_errors;
}

int main(int argc, char **argv)
{
    char text[1024];
    setvbuf(stdout, 0, _IOLBF, 0);
    vmdlib_init(&kapi, 256 << 10);
    crypto();
    nvram();
    if (argc > 2) { sim_proto = atoi(argv[1]); sim_dma_idx = atoi(argv[2]); }
    if (argc > 3) { FILE *f = fopen(argv[3], "rb"); fseek(f, 0, SEEK_END); fwlen = ftell(f); rewind(f); fwimg = malloc(fwlen); if (fread(fwimg, 1, fwlen, f) != fwlen) return 2; fclose(f); }
    else { fwimg = malloc(fwlen); for (uint32_t i = 0; i < fwlen; i++) fwimg[i] = (uint8_t)(i * 7 + (i >> 8)); }

    printf("---- loading\n");
    { uint8_t *keep = fwimg; fwimg = 0;
      CHECK(vmd_module.init(&kapi) == 0 && ctl && ctl(VMD_CTL_STATUS, text, sizeof text) == 0 && strstr(text, "brcmfmac4350-pcie.bin"), "no firmware file: %s", text);
      fwimg = keep; }
    sim_mute = 1;
    CHECK(vmd_module.init(&kapi) == 0 && ctl(VMD_CTL_STATUS, text, sizeof text) == 0, "firmware that doesn't start: %s", text);
    sim_mute = 0;
    nvtext = "boardtype=0x700\nmacaddr=00:90:4c:c5:12:38\n";
    ops = 0;
    CHECK(vmd_module.init(&kapi) == 0 && card.priv, "loads: %s", card.name);
    ops->wifi->disconnect(&card);
    printf("(errors so far: %d)\n", sim_errors);
    bad += sim_errors;
    whole(sim_proto, sim_dma_idx);

    printf("---- another kind of card\n");
    pci_id = 0x431514E4; sim_ssb = 1;
    CHECK(bcm_identify(text, sizeof text) == 1 && strstr(text, "LP-PHY") && strstr(text, "b43"), "named:\n%s", text);
    pci_id = 0x472714E4; sim_ssb = 0; sim_errors = 0; sim_chip_reset();
    CHECK(bcm_identify(text, sizeof text) == 1 && strstr(text, "core rev 42, AC-PHY rev 1") && strstr(text, "VMMOD LOAD BRCMSMAC") && !sim_errors, "named:\n%s", text);
    printf("%s: %d failed\n", bad ? "FAIL" : "PASS", bad);
    return bad != 0;
}
