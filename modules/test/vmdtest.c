/* VMDTEST.VMD: exercises the module loader (not a real driver). It claims
   an AMD PCnet (1022:2000, QEMU's -device pcnet), with vmdos's own driver
   off: pcnet=off), as a card that never links: VMNIC lists it, VMMOD vmdtest talks to it. */
#include "../vmdlib.h"

static const char *const fw[] = { "vmdtest/hello.bin", 0 };
int common_counter;                         /* a COMMON symbol */
static uint64_t big = 0x123456789ULL;       /* libgcc: 64-bit division */
static unsigned ticks_seen;

static int t_match(uint32_t id, uint32_t sub) { (void)sub; return id == 0x20001022; }
static int t_start(struct vmd_card *c)
{
    static const uint8_t mac[6] = { 0x02, 0x56, 0x4D, 0x44, 0x00, 0x01 };
    memcpy(c->mac, mac, 6);
    snprintf(c->name, sizeof c->name, "vmdtest PCnet");
    c->priv = zalloc(64);
    return c->priv != 0;
}
static int t_link(struct vmd_card *c) { (void)c; return 0; }
static int t_send(struct vmd_card *c, const uint8_t *f, unsigned len) { (void)c; (void)f; (void)len; return 1; }
static void t_tick(struct vmd_card *c) { (void)c; ticks_seen++; common_counter++; }
static int t_control(struct vmd_card *c, int op, void *buf, unsigned len)
{
    if (op == VMD_CTL_STATUS) {
        uint32_t fl = 0;
        const char *f = K->firmware("vmdtest/hello.bin", &fl);
        snprintf(buf, len, "vmdtest: %u ticks, big/7=%llu, firmware %s (%u bytes)%s%.*s",
                 ticks_seen, (unsigned long long)(big / 7), f ? "loaded" : "missing", (unsigned)fl,
                 f ? ": " : "", f ? (int)(fl > 40 ? 40 : fl) : 0, f ? f : "");
        return 0;
    }
    if (op == VMD_CTL_SCAN) { snprintf(buf, len, "vmdtest: nothing to scan"); return 0; }
    printf("vmdtest: set \"%s\"\n", (char *)buf);
    return strncmp(buf, "ok", 2) ? 1 : 0;
}

static const struct vmd_netdev_ops ops = { t_match, t_start, t_link, 0, 0, 0, t_send, t_tick, t_control };

static int t_init(const struct vmd_kapi *k)
{
    if (vmdlib_init(k, 64 << 10)) return 1;
    printf("vmdtest: hello from a module, kapi %u bytes\n", (unsigned)k->size);
    k->register_netdev(&ops);
    return 0;
}

const struct vmd_module vmd_module = { VMD_MAGIC, VMD_ABI, "vmdtest", "loader test (claims a PCnet)", fw, t_init };
