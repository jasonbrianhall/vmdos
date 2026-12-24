/* src/battery.c and uACPI on the build PC: laptop.dsl's tables, and an
   embedded controller behind ports 62h/66h that takes its time. */
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
#define TICK_HZ 1000
#define EFL_IF 0x200
struct regs { u32 edi, ebx, edx, ecx, eax, v86_es; };
#define AX(r) (*(u16 *)&(r)->eax)
#define BX(r) (*(u16 *)&(r)->ebx)
#define CX(r) (*(u16 *)&(r)->ecx)
#define DI(r) (*(u16 *)&(r)->edi)
#define BH(r) (((u8 *)&(r)->ebx)[1])
#define LIN(seg, off) ((((u32)(seg)) << 4) + (u16)(off))
static u8 guest[0x110000];
static u8 *gptr(u32 a) { return guest + a; }
static char cmdline[64];
static u64 us = 5000000;                                      /* the clock */
#define ticks ((u32)(us / 1000))
static void kdelay_us(u32 n) { us += n; }
static void idle_wait(void) { us += 1000; }
#define cli() ((void)0)                               /* (battery.c's own cli is in its asm: see the Makefile) */
#define sti() ((void)0)
static void kprintf(const char *f, ...) { va_list a; va_start(a, f); printf("    log: "); vprintf(f, a); va_end(a); }
static long allocated;
static u32 phys_spare(void) { return 64u << 20; }
static void *phys_try_alloc(u32 n) { n = (n + 4095) & ~4095u; allocated += n; return aligned_alloc(4096, n); }
static void phys_release(void *p, u32 n) { allocated -= (n + 4095) & ~4095u; free(p); }
static void *map_acpi(u64 p, u32 n) { return (void *)(uintptr_t)p; }

static u8 ram[256], cmd, addr;                        /* the EC */
static int ibf_lag, stage, out = -1, dead, deaf, reads;
static u8 inb(u16 p)
{
    us++;
    if (dead == 2) return 0xFF;
    if (p == 0x66) { int s = 0; if (ibf_lag) { ibf_lag--; s |= 2; } else if (out >= 0) s |= 1; return (u8)s; }
    if (p == 0x62) { u8 v = (u8)out; out = -1; reads++; return v; }
    abort();
}
static void outb(u16 p, u8 v)
{
    if (ibf_lag) { printf("FAIL: wrote %x to %x with IBF set\n", v, p); exit(1); }
    ibf_lag = 3;
    if (p == 0x66) { cmd = v; stage = 1; return; }
    if (p != 0x62) abort();
    if (stage == 1) { addr = v; stage = cmd == 0x81 ? 2 : 0; if (cmd == 0x80 && !dead) { if (deaf) deaf--; else out = ram[addr]; } }
    else if (stage == 2) { ram[addr] = v; stage = 0; }
}
static u16 inw(u16 p) { abort(); } static void outw(u16 p, u16 v) { abort(); }
static u32 cf8;
static u32 inl(u16 p) { return p == 0xCFC ? 0x12378086 : 0xFFFFFFFF; }
static void outl(u16 p, u32 v) { if (p == 0xCF8) cf8 = v; else abort(); }

static u32 facs[16];
static int gbl_rls;
static volatile u32 *acpi_glock(void) { return facs + 4; }
static void acpi_gbl_rls(void) { gbl_rls++; }
static u8 rsdp[36] __attribute__((aligned(4096))), xsdt[44] __attribute__((aligned(4096))), fadt[276] __attribute__((aligned(4096)));
static int no_acpi;
static u32 acpi_rsdp(void) { return no_acpi ? 0 : (u32)(uintptr_t)rsdp; }
static const u8 *acpi_find(const char *s) { return 0; }
#include "battery_body.h"

static void sum(u8 *t, u32 n, int at) { u8 s = 0; t[at] = 0; for (u32 i = 0; i < n; i++) s += t[i]; t[at] = (u8)-s; }
static void hdr(u8 *t, const char *sig, u32 n, u8 rev) { memcpy(t, sig, 4); *(u32 *)(t + 4) = n; t[8] = rev; memcpy(t + 10, "VMDOS LAPTOP  ", 14); }
static void tables(const char *f)
{
    FILE *fp = fopen(f, "rb");
    u8 *d = aligned_alloc(4096, 65536);
    if (!fp || !fread(d, 1, 65536, fp)) { printf("no %s\n", f); exit(1); }
    hdr(fadt, "FACP", 276, 6);
    *(u32 *)(fadt + 40) = (u32)(uintptr_t)d; *(u64 *)(fadt + 140) = (uintptr_t)d;
    sum(fadt, 276, 9);
    hdr(xsdt, "XSDT", 44, 1); *(u64 *)(xsdt + 36) = (uintptr_t)fadt; sum(xsdt, 44, 9);
    memcpy(rsdp, "RSD PTR ", 8); memcpy(rsdp + 9, "VMDOS ", 6); rsdp[15] = 2; *(u32 *)(rsdp + 20) = 36; *(u64 *)(rsdp + 24) = (uintptr_t)xsdt;
    sum(rsdp, 20, 8); sum(rsdp, 36, 32);
}

static char got[8192];
static int vmpower(int verbose, u32 room)             /* as VMPOWER.COM calls it */
{
    struct regs r = { 0 };
    u32 n = 0;
    int rc = -1;
    for (r.edx = 0;;) {
        r.eax = 0x5655; r.ebx = (u32)verbose << 8; r.ecx = room; r.v86_es = 0x2000; r.edi = 0x100;
        battery_api(&r);
        if (BX(&r) != 0x564D) { printf("FAIL: BX\n"); exit(1); }
        if (rc < 0) rc = AX(&r);
        if (!CX(&r)) break;
        memcpy(got + n, guest + 0x20100, CX(&r)); n += CX(&r);
    }
    got[n] = 0;
    printf("%s", got);
    return rc;
}
static int fails;
static void want(const char *s) { if (!strstr(got, s)) { printf("FAIL: no \"%s\"\n", s); fails++; } }
static void wantnot(const char *s) { if (strstr(got, s)) { printf("FAIL: \"%s\"\n", s); fails++; } }
static void is(int a, int b, const char *s) { if (a != b) { printf("FAIL: %s: %d, not %d\n", s, a, b); fails++; } }
static void w(int a, int v) { ram[a] = (u8)v; ram[a + 1] = (u8)(v >> 8); }
static void bat0(int st, int rate, int left) { ram[0x31] = (u8)st; w(0x32, rate); w(0x34, left); w(0x36, 4750); w(0x38, 5700); w(0x3A, 11912); w(0x3C, 312); }
static void bat1(int st, int rate, int left) { ram[0x50] = (u8)st; w(0x51, rate); w(0x53, left); w(0x55, 3000); w(0x57, 3200); w(0x59, 7600); }

int main(int argc, char **argv)
{
    const char *mode = argc > 2 ? argv[2] : "";
    setvbuf(stdout, 0, _IONBF, 0);
    tables(argv[1]);
    ram[0x30] = 2;                                    /* on battery, BAT0 in */
    bat0(1, 1230, 4133);
    if (!strcmp(mode, "off")) { strcpy(cmdline, "acpi=off"); is(vmpower(0, 1024), 0, "read"); want("acpi=off"); return fails; }
    if (!strcmp(mode, "none")) { no_acpi = 1; is(vmpower(0, 1024), 0, "read"); want("no ACPI tables"); return fails; }
    if (!strcmp(mode, "noec")) { dead = 2; is(vmpower(0, 1024), 0, "read"); want("controller, which knows the battery, doesn't answer"); return fails; }

    is(vmpower(0, 1024), 1, "read");
    want("BAT0: 87%, discharging, about 3 h 21 min left"); want("AC adapter: not plugged in"); wantnot("BAT1"); wantnot("BAT2");
    if (*(volatile u32 *)(facs + 4) & 3) { printf("FAIL: global lock kept\n"); fails++; }
    is(vmpower(1, 7), 1, "read");                     /* a small buffer */
    want("SMP DELL 1VX1H88  LION"); want("41.3 Wh of 47.5 Wh"); want("57.0 Wh (holds 83% of that now)"); want("12.3 W"); want("11.91 V");
    want("Cycles       312"); want("BAT1: no battery in it"); wantnot("BAT2");

    ram[0x30] = 7; bat0(2, 3000, 2000); bat1(1, 65536 - 1500, 1500);   /* plugged in; a second one, its current negative */
    is(vmpower(1, 1024), 2, "read");
    want("BAT0: 42%, charging, about 55 min to full"); want("BAT1: 50%, discharging, about 1 h 00 min left"); want("1500 mAh of 3000 mAh"); want("1500 mA\r");
    want("AC adapter: plugged in"); wantnot("Together");

    ram[0x30] = 3; bat0(0, 0, 4760); vmpower(0, 1024); want("BAT0: 100%, full");   /* over its full charge */
    bat0(0, 0, 3800); vmpower(0, 1024); want("BAT0: 80%, not charging");           /* a charge limit */
    ram[0x30] = 2; bat0(5, 1000, 100); vmpower(0, 1024); want("2%, discharging, about 6 min left (CRITICAL)");
    ram[0x30] = 1; is(vmpower(0, 1024), 0, "read"); want("The battery is out.");
    ram[0x30] = 2; bat0(1, 0, 4133); vmpower(0, 1024); want("BAT0: 87%, discharging\r");   /* no rate */

    facs[4] = 2; u64 t = us; vmpower(0, 1024); want("87%"); facs[4] = 0;             /* the lock stuck with the firmware */
    printf("    (lock stuck: %u ms)\n", (u32)(us - t) / 1000);
    if (us - t > 500000) { printf("FAIL: too long\n"); fails++; }
    deaf = 1; vmpower(0, 1024); want("87%");                                         /* one lost read */
    dead = 1; t = us; vmpower(0, 1024); wantnot("87%"); wantnot("No battery"); want("doesn't answer");
    if (us - t > 8000000) { printf("FAIL: dead EC took %u ms\n", (u32)(us - t) / 1000); fails++; }
    dead = 0; stage = 0; out = -1; vmpower(0, 1024); want("87%");                     /* and back */

    long a = allocated; u8 *c = chunk_at;
    for (int i = 0; i < 2000; i++) { freopen("/dev/null", "w", stdout); vmpower(1, 1024); }
    freopen("/dev/tty", "a", stdout);
    if (allocated != a || (chunk_at != c && chunk_at - c > 4096)) { fprintf(stderr, "FAIL: leaks: %ld bytes, chunk %d\n", allocated - a, (int)(chunk_at - c)); fails++; }
    fprintf(stderr, "    %ld KiB used, %d reads of the EC\n", allocated >> 10, reads);
    return fails;
}
