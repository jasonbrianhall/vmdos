/* VMPOWER.COM: how much battery a laptop has left (INT 2Fh AX=5655h).

   A PC has no fixed place to read that from: the firmware's ACPI tables
   hold code (AML) that knows where this laptop keeps it, nearly always in
   its embedded controller. uACPI (third_party/uacpi) runs that code; this
   file is its host (uacpi_kernel_*), the embedded controller's driver, and
   the battery (PNP0C0A) and AC adapter (ACPI0003) on top.

   All of it starts at the first VMPOWER, not at boot: a PC whose firmware
   trips it up still boots, and one without a battery pays nothing. The
   firmware stays in legacy mode as in acpi.c (UACPI_REDUCED_HARDWARE: no
   SCI, no GPEs, no SMI_CMD): everything here is polled.

   It runs in the guest's INT 2Fh with interrupts on, like INT 15h AH=86h's
   wait: the timer tick goes on (sound, USB, the network), DOS waits.
   "acpi=off": none of it. tests/battery runs this file on the build PC. */
#include "kernel.h"
#include <uacpi/uacpi.h>
#include <uacpi/context.h>
#include <uacpi/kernel_api.h>
#include <uacpi/namespace.h>
#include <uacpi/opregion.h>
#include <uacpi/resources.h>
#include <uacpi/utilities.h>

static inline u32 irq_save(void)
{
    u32 fl;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(fl) :: "memory");
    return fl;
}
static inline void irq_restore(u32 fl) { if (fl & EFL_IF) sti(); }

/* ---------------- uACPI's host: memory ----------------
   Blocks up to 2 KiB come from 64 KiB chunks, a free list a size; bigger
   ones straight from the page heap. The namespace stays for good. */
static const u16 cls_size[] = { 16, 32, 48, 64, 96, 128, 192, 256, 384, 512, 768, 1024, 1536, 2048 };
#define NCLS (sizeof cls_size / sizeof cls_size[0])
#define CHUNK 65536u
static void *cls_free[NCLS];
static u8 *chunk_at;
static u32 chunk_left, mem_used;

static void *pages(u32 n)
{
    void *p = n && n < phys_spare() ? phys_try_alloc(n) : 0;
    if (p) mem_used += (n + 4095) & ~4095u;
    return p;
}

static unsigned cls_of(u32 n) { unsigned c = 0; while (c < NCLS && cls_size[c] < n) c++; return c; }

void *uacpi_kernel_alloc(uacpi_size n)
{
    u32 fl = irq_save();                              /* USB's hot-plug may allocate from the tick */
    unsigned c = cls_of((u32)n);
    void *p;
    if (c == NCLS) p = pages((u32)n);
    else if ((p = cls_free[c])) cls_free[c] = *(void **)p;
    else {
        u32 sz = cls_size[c];
        if (chunk_left < sz) {                        /* (the old chunk's end is lost: under 2 KiB) */
            chunk_at = pages(CHUNK);
            chunk_left = chunk_at ? CHUNK : 0;
        }
        if (chunk_left) { p = chunk_at; chunk_at += sz; chunk_left -= sz; }
    }
    irq_restore(fl);
    return p;
}

void uacpi_kernel_free(void *p, uacpi_size n)
{
    if (!p) return;
    u32 fl = irq_save();
    unsigned c = cls_of((u32)n);
    if (c == NCLS) { phys_release(p, (u32)n); mem_used -= ((u32)n + 4095) & ~4095u; }
    else { *(void **)p = cls_free[c]; cls_free[c] = p; }
    irq_restore(fl);
}

/* AML maps the same tables and regions again and again, and linear space
   isn't given back (cpu.c): what was mapped once is kept and found here. */
static struct { u64 phys; u32 len; u8 *lin; } maps[128];
static int nmaps;

void *uacpi_kernel_map(uacpi_phys_addr phys, uacpi_size len)
{
    for (int i = 0; i < nmaps; i++)
        if (phys >= maps[i].phys && phys + len <= maps[i].phys + maps[i].len) return maps[i].lin + (u32)(phys - maps[i].phys);
    u32 off = (u32)phys & 0xFFF, n = ((u32)len + off + 4095) & ~4095u;
    u32 fl = irq_save();
    u8 *p = nmaps < (int)(sizeof maps / sizeof maps[0]) && len < 0x40000000u ? map_acpi(phys - off, n) : 0;
    irq_restore(fl);
    if (!p) {
        kprintf("battery: can't map %x%08x, %u bytes\n", (u32)(phys >> 32), (u32)phys, (u32)len);
        return UACPI_MAP_FAILED;
    }
    maps[nmaps].phys = phys - off; maps[nmaps].len = n; maps[nmaps++].lin = p;
    return p + off;
}
void uacpi_kernel_unmap(void *p, uacpi_size len) { }

/* ---------------- uACPI's host: ports, PCI, time, the log ---------------- */
uacpi_status uacpi_kernel_get_rsdp(uacpi_phys_addr *out)
{
    *out = acpi_rsdp();
    return *out ? UACPI_STATUS_OK : UACPI_STATUS_NOT_FOUND;
}

uacpi_status uacpi_kernel_io_map(uacpi_io_addr base, uacpi_size len, uacpi_handle *h)
{
    if (base + len > 0x10000) return UACPI_STATUS_INVALID_ARGUMENT;
    *h = (uacpi_handle)(uintptr_t)base;
    return UACPI_STATUS_OK;
}
void uacpi_kernel_io_unmap(uacpi_handle h) { }
#define PORT(h, o) ((u16)((uintptr_t)(h) + (o)))
uacpi_status uacpi_kernel_io_read8(uacpi_handle h, uacpi_size o, uacpi_u8 *v) { *v = inb(PORT(h, o)); return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_io_read16(uacpi_handle h, uacpi_size o, uacpi_u16 *v) { *v = inw(PORT(h, o)); return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_io_read32(uacpi_handle h, uacpi_size o, uacpi_u32 *v) { *v = inl(PORT(h, o)); return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_io_write8(uacpi_handle h, uacpi_size o, uacpi_u8 v) { outb(PORT(h, o), v); return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_io_write16(uacpi_handle h, uacpi_size o, uacpi_u16 v) { outw(PORT(h, o), v); return UACPI_STATUS_OK; }
uacpi_status uacpi_kernel_io_write32(uacpi_handle h, uacpi_size o, uacpi_u32 v) { outl(PORT(h, o), v); return UACPI_STATUS_OK; }

/* The first 256 bytes, through CF8h/CFCh; the handle is the CF8h address.
   The tick's drivers use those ports too: interrupts off across the pair. */
uacpi_status uacpi_kernel_pci_device_open(uacpi_pci_address a, uacpi_handle *h)
{
    if (a.segment) return UACPI_STATUS_NOT_FOUND;
    u32 cf = 0x80000000u | (u32)a.bus << 16 | (u32)a.device << 11 | (u32)a.function << 8;
    u32 fl = irq_save();
    outl(0xCF8, cf);
    u32 id = inl(0xCFC);
    irq_restore(fl);
    if ((id & 0xFFFF) == 0xFFFF) return UACPI_STATUS_NOT_FOUND;
    *h = (uacpi_handle)(uintptr_t)cf;
    return UACPI_STATUS_OK;
}
void uacpi_kernel_pci_device_close(uacpi_handle h) { }
#define PCI_RW(bits, in, out) \
uacpi_status uacpi_kernel_pci_read##bits(uacpi_handle h, uacpi_size o, uacpi_u##bits *v) \
{ \
    *v = (uacpi_u##bits)~0u; \
    if (o > 255) return UACPI_STATUS_OK; \
    u32 fl = irq_save(); \
    outl(0xCF8, (u32)(uintptr_t)h | ((u32)o & 0xFC)); \
    *v = in((u16)(0xCFC + (o & 3))); \
    irq_restore(fl); \
    return UACPI_STATUS_OK; \
} \
uacpi_status uacpi_kernel_pci_write##bits(uacpi_handle h, uacpi_size o, uacpi_u##bits v) \
{ \
    if (o > 255) return UACPI_STATUS_OK; \
    u32 fl = irq_save(); \
    outl(0xCF8, (u32)(uintptr_t)h | ((u32)o & 0xFC)); \
    out((u16)(0xCFC + (o & 3)), v); \
    irq_restore(fl); \
    return UACPI_STATUS_OK; \
}
PCI_RW(8, inb, outb)
PCI_RW(16, inw, outw)
PCI_RW(32, inl, outl)

uacpi_u64 uacpi_kernel_get_nanoseconds_since_boot(void) { return (u64)ticks * (1000000000u / TICK_HZ); }
void uacpi_kernel_stall(uacpi_u8 us) { kdelay_us(us); }
void uacpi_kernel_sleep(uacpi_u64 ms)
{
    if (ms > 2000) ms = 2000;                         /* AML's Sleep: a few to a few hundred */
    u32 t0 = ticks;
    while (ticks - t0 <= (u32)ms * TICK_HZ / 1000) idle_wait();
    sti();
}

static int log_left;                                  /* lines a VMPOWER may add to vmdos's log */
void uacpi_kernel_log(uacpi_log_level lvl, const uacpi_char *s)
{
    if (log_left > 0 && --log_left >= 0) kprintf("battery: %s", s);
}

/* One thread: a lock is always free, and an event AML waits for could only
   come from an interrupt, which there are none of: timed out at once. */
uacpi_handle uacpi_kernel_create_semaphore(uacpi_u32 n)
{
    u32 *s = uacpi_kernel_alloc(sizeof *s);
    if (s) *s = n;
    return s;
}
void uacpi_kernel_free_semaphore(uacpi_handle h) { uacpi_kernel_free(h, sizeof(u32)); }
uacpi_status uacpi_kernel_wait_for_semaphore(uacpi_handle h, uacpi_u16 ms)
{
    u32 *s = h;
    if (!*s) return UACPI_STATUS_TIMEOUT;
    --*s;
    return UACPI_STATUS_OK;
}
void uacpi_kernel_signal_semaphore(uacpi_handle h) { ++*(u32 *)h; }
uacpi_thread_id uacpi_kernel_get_thread_id(void) { return (uacpi_thread_id)1; }
uacpi_handle uacpi_kernel_create_spinlock(void) { return (uacpi_handle)1; }
void uacpi_kernel_free_spinlock(uacpi_handle h) { }
uacpi_cpu_flags uacpi_kernel_lock_spinlock(uacpi_handle h) { return irq_save(); }
void uacpi_kernel_unlock_spinlock(uacpi_handle h, uacpi_cpu_flags fl) { irq_restore((u32)fl); }
uacpi_interrupt_state uacpi_kernel_disable_interrupts(void) { return irq_save(); }
void uacpi_kernel_restore_interrupts(uacpi_interrupt_state fl) { irq_restore((u32)fl); }

uacpi_status uacpi_kernel_handle_firmware_request(uacpi_firmware_request *q)
{
    if (q->type == UACPI_FIRMWARE_REQUEST_TYPE_FATAL) kprintf("battery: the firmware's code reports a fatal error (ignored)\n");
    return UACPI_STATUS_OK;
}
uacpi_status uacpi_kernel_install_interrupt_handler(uacpi_u32 irq, uacpi_interrupt_handler f, uacpi_handle ctx, uacpi_handle *out)
{
    return UACPI_STATUS_UNIMPLEMENTED;
}
uacpi_status uacpi_kernel_uninstall_interrupt_handler(uacpi_interrupt_handler f, uacpi_handle h) { return UACPI_STATUS_UNIMPLEMENTED; }
uacpi_handle uacpi_kernel_create_work_item(void) { return (uacpi_handle)1; }
void uacpi_kernel_free_work_item(uacpi_handle h) { }
void uacpi_kernel_schedule_work(uacpi_work_type t, uacpi_handle item, uacpi_work_handler f, uacpi_handle ctx) { f(ctx); }
uacpi_status uacpi_kernel_wait_for_work_completion(void) { return UACPI_STATUS_OK; }

/* ---------------- the embedded controller ----------------
   ACPI 6.5 ch. 12: a command port (66h) and a data port (62h), polled.
   AML reads its 256 bytes as an operation region. */
#define EC_OBF 1                                      /* a byte to read */
#define EC_IBF 2                                      /* our last byte not taken yet */
static u16 ec_data, ec_cmd;                           /* ec_cmd 0: none that answers */
static int ec_fails;                                  /* time-outs in a row: 4, and it's left alone till the next VMPOWER */
static int glock_stuck;                               /* not had this time: not waited for again till the next VMPOWER */
static volatile u32 *ec_glock;                        /* the FACS's Global Lock, if the EC is shared with the firmware's SMM code */

static int ec_wait(u8 mask, u8 want)
{
    for (u32 us = 0; us < 500000; us += 10) {
        if ((inb(ec_cmd) & mask) == want) return 1;
        kdelay_us(10);
    }
    return 0;
}

static int ec_xfer(u8 cmd, u8 addr, u8 *v)
{
    if (!ec_wait(EC_IBF, 0)) return 0;
    if (inb(ec_cmd) & EC_OBF) inb(ec_data);           /* a stale byte */
    outb(ec_cmd, cmd);
    if (!ec_wait(EC_IBF, 0)) return 0;
    outb(ec_data, addr);
    if (cmd == 0x80) {
        if (!ec_wait(EC_OBF, EC_OBF)) return 0;
        *v = inb(ec_data);
        return 1;
    }
    if (!ec_wait(EC_IBF, 0)) return 0;
    outb(ec_data, *v);
    return ec_wait(EC_IBF, 0);
}

/* The Global Lock (ACPI 5.2.10.1): bit 1 owned, bit 0 someone waits.
   Without the SCI there's no telling us it's free: ask again. */
static int glock_take(void)
{
    if (!ec_glock || glock_stuck) return 0;
    for (int i = 0; i < 2000; i++) {
        u32 old = *ec_glock;
        if (!(old & 2) && __sync_bool_compare_and_swap(ec_glock, old, old | 2)) return 1;
        kdelay_us(50);
    }
    kprintf("battery: the firmware keeps the ACPI Global Lock: going on without\n");
    glock_stuck = 1;                                  /* 100 ms */
    return 0;
}
static void glock_drop(void)
{
    u32 old = __sync_fetch_and_and(ec_glock, ~3u);
    if (old & 1) acpi_gbl_rls();                      /* the firmware waits for it */
}

static uacpi_status ec_region(uacpi_region_op op, uacpi_handle data)
{
    uacpi_region_rw_data *d = data;
    if (op == UACPI_REGION_OP_ATTACH || op == UACPI_REGION_OP_DETACH) return UACPI_STATUS_OK;
    if (op != UACPI_REGION_OP_READ && op != UACPI_REGION_OP_WRITE) return UACPI_STATUS_INVALID_ARGUMENT;
    if (d->offset + d->byte_width > 256) return UACPI_STATUS_INVALID_ARGUMENT;
    if (ec_fails >= 4) return UACPI_STATUS_HARDWARE_TIMEOUT;
    int rd = op == UACPI_REGION_OP_READ, ok = 1, locked = glock_take();
    u64 v = rd ? 0 : d->value;
    for (int i = 0; i < d->byte_width && ok; i++) {
        u8 b = (u8)(v >> (8 * i));
        ok = ec_xfer(rd ? 0x80 : 0x81, (u8)(d->offset + i), &b);
        if (!ok) ok = ec_xfer(rd ? 0x80 : 0x81, (u8)(d->offset + i), &b);   /* the firmware's SMM code cut in? once more */
        if (rd && ok) v |= (u64)b << (8 * i);
    }
    if (locked) glock_drop();
    if (!ok) {
        if (++ec_fails == 1) kprintf("battery: the embedded controller (%x/%x) doesn't answer: offset %x\n", ec_data, ec_cmd, (u32)d->offset);
        return UACPI_STATUS_HARDWARE_TIMEOUT;
    }
    ec_fails = 0;
    if (rd) d->value = v;
    return UACPI_STATUS_OK;
}

/* ---------------- finding things ---------------- */
#define MAX_BAT 4
#define MAX_AC 2
static uacpi_namespace_node *bat[MAX_BAT], *ac[MAX_AC], *ec_node;
static int nbat, nac;

static uacpi_iteration_decision ec_ports(void *user, uacpi_resource *r)
{
    u16 p;
    if (r->type == UACPI_RESOURCE_TYPE_IO) p = r->io.minimum;
    else if (r->type == UACPI_RESOURCE_TYPE_FIXED_IO) p = r->fixed_io.address;
    else return UACPI_ITERATION_DECISION_CONTINUE;
    if (!ec_data) { ec_data = p; return UACPI_ITERATION_DECISION_CONTINUE; }
    ec_cmd = p;
    return UACPI_ITERATION_DECISION_BREAK;
}

static uacpi_iteration_decision found_dev(void *user, uacpi_namespace_node *n, uacpi_u32 depth)
{
    static const char *const id_bat[] = { "PNP0C0A", 0 }, *const id_ac[] = { "ACPI0003", 0 }, *const id_ec[] = { "PNP0C09", 0 };
    if (user) {                                       /* the first pass: the EC, before anything runs that reads it */
        u32 sta;
        if (!uacpi_device_matches_pnp_id(n, id_ec)) return UACPI_ITERATION_DECISION_CONTINUE;
        if (uacpi_eval_sta(n, &sta) != UACPI_STATUS_OK || !(sta & 1)) return UACPI_ITERATION_DECISION_CONTINUE;
        ec_node = n;
        return UACPI_ITERATION_DECISION_BREAK;
    }
    if (nbat < MAX_BAT && uacpi_device_matches_pnp_id(n, id_bat)) bat[nbat++] = n;
    else if (nac < MAX_AC && uacpi_device_matches_pnp_id(n, id_ac)) ac[nac++] = n;
    return UACPI_ITERATION_DECISION_CONTINUE;
}

static void devices(int ec)
{
    uacpi_namespace_for_each_child(uacpi_namespace_root(), found_dev, 0, UACPI_OBJECT_DEVICE_BIT, UACPI_MAX_DEPTH_ANY, ec ? (void *)1 : 0);
}

static void ec_start(void)
{
    devices(1);
    if (ec_node) {
        uacpi_for_each_device_resource(ec_node, "_CRS", ec_ports, 0);
        if (!ec_cmd) { ec_data = 0x62; ec_cmd = 0x66; }
    } else {                                          /* the ECDT: the same, for before the tables' code runs */
        const u8 *t = acpi_find("ECDT");
        if (!t || t[36] != 1 || t[48] != 1) return;   /* both in I/O space */
        ec_cmd = (u16)*(const u32 *)(t + 40);
        ec_data = (u16)*(const u32 *)(t + 52);
    }
    if (inb(ec_cmd) == 0xFF) { kprintf("battery: no embedded controller at %x/%x\n", ec_data, ec_cmd); ec_cmd = 0; return; }
    u64 shared = 0;
    if (ec_node) uacpi_eval_simple_integer(ec_node, "_GLK", &shared);
    if (shared) ec_glock = acpi_glock();
    uacpi_install_address_space_handler(uacpi_namespace_root(), UACPI_ADDRESS_SPACE_EMBEDDED_CONTROLLER, ec_region, 0);
}

static int started;                                   /* 1 ready, -1 can't */
static const char *why;                               /* ... because */
static void start(void)
{
    started = -1;
    if (strstr(cmdline, "acpi=off")) { why = "vmdos was started with acpi=off"; return; }
    if (!acpi_rsdp()) { why = "this PC's firmware has no ACPI tables (or didn't pass them on)"; return; }
    u32 t0 = ticks;
    uacpi_context_set_log_level(UACPI_LOG_WARN);
    const char *step = "tables";
    uacpi_status s = uacpi_initialize(0);
    if (s == UACPI_STATUS_OK) { step = "code"; uacpi_context_set_loop_timeout(3); s = uacpi_namespace_load(); }
    if (s == UACPI_STATUS_OK) { step = "devices"; ec_start(); s = uacpi_namespace_initialize(); }
    if (s != UACPI_STATUS_OK) {
        kprintf("battery: the firmware's ACPI %s: %s\n", step, uacpi_status_to_string(s));
        why = s == UACPI_STATUS_OUT_OF_MEMORY ? "not enough free memory to run the firmware's ACPI code"
                                              : "the firmware's ACPI code doesn't run here (DMESG says more)";
        return;
    }
    devices(0);
    started = 1;
    kprintf("battery: %d batter%s, %d AC adapter%s, embedded controller %x/%x%s; %u ms, %u KiB\n", nbat, nbat == 1 ? "y" : "ies",
            nac, nac == 1 ? "" : "s", ec_cmd ? ec_data : 0, ec_cmd, ec_glock ? " (shared)" : "", ticks - t0, mem_used >> 10);
}

/* ---------------- a battery's figures ---------------- */
#define UNKNOWN 0xFFFFFFFFu
struct battery {
    u32 ma;                                           /* capacities in mAh (and mA), else mWh (and mW) */
    u32 design, full, design_mv, cycles;
    u32 state, rate, left, mv;                        /* state: 1 discharging, 2 charging, 4 critical */
    char model[32], oem[32], type[16];
};

static const uacpi_object_array *pkg(uacpi_object *o, uacpi_object_array *a)
{
    return o && uacpi_object_get_package(o, a) == UACPI_STATUS_OK ? a : 0;
}
static u32 num(const uacpi_object_array *a, u32 i)
{
    uacpi_u64 v;
    uacpi_object *o;
    if (i >= a->count) return UNKNOWN;
    if (uacpi_object_get_integer(a->objects[i], &v) == UACPI_STATUS_OK) return (u32)v;
    if (uacpi_object_get_dereferenced(a->objects[i], &o) != UACPI_STATUS_OK) return UNKNOWN;   /* a name in the package */
    if (uacpi_object_get_integer(o, &v) != UACPI_STATUS_OK) v = UNKNOWN;
    uacpi_object_unref(o);
    return (u32)v;
}
static void str(const uacpi_object_array *a, u32 i, char *out, u32 max)
{
    uacpi_data_view v;
    u32 n = 0;
    out[0] = 0;
    if (i >= a->count || uacpi_object_get_string_or_buffer(a->objects[i], &v) != UACPI_STATUS_OK) return;
    for (u32 k = 0; k < v.length && v.bytes[k] && n < max - 1; k++)
        if (v.bytes[k] > ' ' ? v.bytes[k] < 0x7F : n && v.bytes[k] == ' ') out[n++] = (char)v.bytes[k];
    while (n && out[n - 1] == ' ') n--;
    out[n] = 0;
}

static uacpi_status battery_read(uacpi_namespace_node *n, struct battery *b)
{
    uacpi_object *o = 0;
    uacpi_object_array a;
    memset(b, 0, sizeof *b);
    b->cycles = UNKNOWN;
    /* _BIX is _BIF with a revision in front and, after the warning levels, the cycle count and six more */
    int x = 1;
    uacpi_status s = uacpi_eval_simple_package(n, "_BIX", &o);
    if (s != UACPI_STATUS_OK || !pkg(o, &a) || a.count < 20) {
        if (s == UACPI_STATUS_OK) uacpi_object_unref(o);
        x = 0;
        s = uacpi_eval_simple_package(n, "_BIF", &o);
        if (s != UACPI_STATUS_OK) return s;
        if (!pkg(o, &a) || a.count < 5) { uacpi_object_unref(o); return UACPI_STATUS_AML_BAD_ENCODING; }
    }
    b->ma = num(&a, x) == 1;
    b->design = num(&a, x + 1);
    b->full = num(&a, x + 2);
    b->design_mv = num(&a, x + 4);
    if (x) b->cycles = num(&a, 8);
    str(&a, x ? 16 : 9, b->model, sizeof b->model);
    str(&a, x ? 18 : 11, b->type, sizeof b->type);
    str(&a, x ? 19 : 12, b->oem, sizeof b->oem);
    uacpi_object_unref(o);

    s = uacpi_eval_simple_package(n, "_BST", &o);
    if (s != UACPI_STATUS_OK) return s;
    if (!pkg(o, &a) || a.count < 4) { uacpi_object_unref(o); return UACPI_STATUS_AML_BAD_ENCODING; }
    b->state = num(&a, 0); b->rate = num(&a, 1); b->left = num(&a, 2); b->mv = num(&a, 3);
    uacpi_object_unref(o);
    if (b->state == UNKNOWN) b->state = 0;
    /* a discharge current as a negative 16-bit number: some firmware */
    if (b->rate != UNKNOWN && b->ma && b->rate >= 0x8000 && b->rate <= 0xFFFF) b->rate = 0x10000 - b->rate;
    if (!b->full || b->full == UNKNOWN) b->full = b->design;
    if (b->full == UNKNOWN) b->full = 0;
    return UACPI_STATUS_OK;
}

/* ---------------- the text ---------------- */
static char text[3072];
static u32 text_len;
static void add(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    if (text_len < sizeof text - 1) {
        vsnprintf(text + text_len, sizeof text - text_len, fmt, ap);
        text_len += (u32)strlen(text + text_len);
    }
    va_end(ap);
}

static void add_time(u32 amount, u32 rate, const char *what)
{
    u32 min = (u32)((u64)amount * 60 / rate);
    if (min > 100 * 60) return;                       /* a rate next to nothing: no telling */
    if (min >= 60) add(", about %u h %02u min %s", min / 60, min % 60, what);
    else add(", about %u min %s", min, what);
}
static void add_cap(u32 v, int ma) { if (ma) add("%u mAh", v); else add("%u.%u Wh", v / 1000, v % 1000 / 100); }

static u32 percent(u32 left, u32 full)
{
    u32 p = (u32)(((u64)left * 100 + full / 2) / full);
    return p > 100 ? 100 : p;
}

static void show(const char *name, const struct battery *b, int verbose)
{
    int dis = b->state & 1, chg = !dis && b->state & 2;
    int known = b->full && b->left != UNKNOWN, rate = b->rate != UNKNOWN && b->rate;
    if (known) {
        u32 left = b->left > b->full ? b->full : b->left, p = percent(left, b->full);
        add("%s: %u%%, %s", name, p, dis ? "discharging" : chg ? "charging" : p >= 100 ? "full" : "not charging");
        if (dis && rate) add_time(left, b->rate, "left");
        if (chg && rate) add_time(b->full - left, b->rate, "to full");
    } else add("%s: charge not known, %s", name, dis ? "discharging" : chg ? "charging" : "not charging");
    if (b->state & 4) add(" (CRITICAL)");
    add("\r\n");
    if (!verbose) return;
    if (b->model[0] || b->oem[0] || b->type[0])
        add("  Battery      %s%s%s%s%s\r\n", b->oem, b->oem[0] && b->model[0] ? " " : "", b->model, b->type[0] ? "  " : "", b->type);
    if (known) {
        add("  Charge       "); add_cap(b->left, b->ma); add(" of "); add_cap(b->full, b->ma); add("\r\n");
    }
    if (b->design && b->design != UNKNOWN && b->full) {
        add("  When new     "); add_cap(b->design, b->ma); add(" (holds %u%% of that now)\r\n", percent(b->full, b->design));
    }
    if (rate) {
        if (b->ma) add("  Current      %u mA\r\n", b->rate);
        else add("  Power        %u.%u W\r\n", b->rate / 1000, b->rate % 1000 / 100);
    }
    if (b->mv && b->mv != UNKNOWN) add("  Voltage      %u.%02u V\r\n", b->mv / 1000, b->mv % 1000 / 10);
    if (b->cycles && b->cycles != UNKNOWN) add("  Cycles       %u\r\n", b->cycles);
}

static int report(int verbose)                        /* the batteries it could read */
{
    int shown = 0, empty = 0, bad = 0, any_dis = 0;
    text_len = 0; text[0] = 0;
    log_left = 40; ec_fails = 0; glock_stuck = 0;
    if (!started) start();
    if (started < 0) { add("Can't tell: %s.\r\n", why); return 0; }

    struct battery b;
    u32 left = 0, full = 0, ma = 0;
    int sum = 1;
    for (int i = 0; i < nbat; i++) {
        char name[5];
        u32 sta;
        uacpi_object_name nm = uacpi_namespace_node_name(bat[i]);
        memcpy(name, nm.text, 4);
        name[4] = 0;
        for (int k = 3; k > 0 && name[k] == '_'; k--) name[k] = 0;
        uacpi_status s = uacpi_eval_sta(bat[i], &sta);
        if (s != UACPI_STATUS_OK) { bad++; add("%s: can't be read (%s)\r\n", name, uacpi_status_to_string(s)); continue; }
        if (!(sta & 1)) continue;                     /* a device this model doesn't have */
        if (!(sta & 0x10)) { empty++; if (verbose) add("%s: no battery in it\r\n", name); continue; }
        s = battery_read(bat[i], &b);
        if (s != UACPI_STATUS_OK) { bad++; add("%s: can't be read (%s)\r\n", name, uacpi_status_to_string(s)); continue; }
        show(name, &b, verbose);
        any_dis |= b.state & 1;
        if (!b.full || b.left == UNKNOWN || (shown && b.ma != ma)) sum = 0;
        else { left += b.left > b.full ? b.full : b.left; full += b.full; ma = b.ma; }
        shown++;
    }
    if (shown > 1 && sum && full) add("Together: %u%%\r\n", percent(left, full));
    if (!shown && (ec_fails || (ec_node && !ec_cmd)))  /* ... so whatever its code said means nothing */
        add("The embedded controller, which knows the battery, doesn't answer (DMESG says more).\r\n");
    else if (!shown && !bad) add(empty ? "The battery is out.\r\n" : "No battery: the firmware lists none in this PC.\r\n");

    int on = -1;
    for (int i = 0; i < nac; i++) {
        uacpi_u64 v;
        if (uacpi_eval_simple_integer(ac[i], "_PSR", &v) == UACPI_STATUS_OK) on = on > 0 || v == 1;
    }
    if (on >= 0) add("AC adapter: %s\r\n", on ? "plugged in" : "not plugged in");
    else if (any_dis) add("Running on the battery.\r\n");
    return shown;
}

/* The batteries read now, with interrupts on. */
static int busy, found;
static void read_now(int verbose)
{
    u32 fl = irq_save();
    busy = 1;
    sti();
    found = report(verbose);
    cli();
    busy = 0;
    irq_restore(fl);
}

/* vmpower in the media console (media.c), from the timer tick: 0 when the
   tick came in the middle of VMPOWER.COM's. */
const char *battery_text(int verbose)
{
    if (busy) return 0;
    read_now(verbose);
    return text;
}

/* INT 2Fh AX=5655h (VMPOWER.COM), as LSPCI's 5649h: BH = bit 0 the details,
   EDX = position (0: read the batteries now), CX = size of the buffer at
   ES:DI. Returns CX = bytes, EDX = the next position, BX = 'VM', AX = the
   batteries read (0: none, the text says why). */
void battery_api(struct regs *r)
{
    u32 pos = r->edx, room = CX(r);
    int verbose = BH(r) & 1;
    BX(r) = 0x564D;
    if (busy) { CX(r) = 0; AX(r) = 0; return; }
    if (!pos) read_now(verbose);
    u32 n = pos < text_len ? text_len - pos : 0;
    if (n > room) n = room;
    memcpy(gptr(LIN(r->v86_es, DI(r))), text + pos, n);
    CX(r) = (u16)n;
    r->edx = pos + n;
    AX(r) = (u16)found;
}
