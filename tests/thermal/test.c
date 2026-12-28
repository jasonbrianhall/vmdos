/* src/thermal.c on made-up CPUs: what it reads, and that it cools one that
   gets too hot and lets go again. An MSR a CPU doesn't have is a failure
   (on a real one, a #GP that stops vmdos). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
struct regs { u32 eax, ebx, ecx, edx, edi, v86_es; };
#define AX(r) (*(u16 *)&(r)->eax)
#define BX(r) (*(u16 *)&(r)->ebx)
#define BL(r) (*(u8 *)&(r)->ebx)
#define CX(r) (*(u16 *)&(r)->ecx)
#define DI(r) (*(u16 *)&(r)->edi)
#define LIN(s, o) (o)
#define EFL_IF 0x200
#define SMP_SLOTS 5
#define THERMAL_TEST
static u8 guest[4096];
#define gptr(x) (guest + (x))
static u32 ticks; static u64 tsc; static const char *cmdline = "";
static int cpu_now, quiet;
static int smp_cpu(void) { return cpu_now; }
static int has_cpuid(void) { return 1; }
static u32 tsc_khz(void) { return 3000000; }
static u64 tsc_read(void) { return tsc; }
static void sti(void) { }
static char osd[64];
static void video_osd(const char *m) { snprintf(osd, sizeof osd, "%s", m); }
static void kprintf(const char *f, ...) { va_list a; va_start(a, f); if (!quiet) { printf("  [%u.%03u] ", ticks / 1000, ticks % 1000); vprintf(f, a); } va_end(a); }
static void tick(void);
static u32 rested;
static void idle_wait(void) { rested++; tick(); }

/* the CPU */
static struct { u32 id[4], sig, ecx1, leaf6a, leaf6c, x7d; const char *name; int tj, zen, k10, core2; u32 htc; } c;
static double temp = 40; static u64 misc, hwcr, aperf, mperf; static u32 cf8, smn;
static u32 tctl(void) { return (u32)((temp + (c.zen ? 49 : 0)) * 8) << 21 | (c.zen ? 1u << 19 : 0); }
static void cpuid_(u32 l, u32 *r)
{
    memset(r, 0, 16);
    if (l == 0) memcpy(r, c.id, 16);
    else if (l == 1) { r[0] = c.sig; r[2] = c.ecx1; }
    else if (l == 6) { r[0] = c.leaf6a; r[2] = c.leaf6c; }
    else if (l == 0x80000000u) r[0] = 0x80000008u;
    else if (l >= 0x80000002u && l <= 0x80000004u) { char b[48] = { 0 }; strncpy(b, c.name, 47); memcpy(r, b + (l - 0x80000002u) * 16, 16); }
    else if (l == 0x80000007u) r[3] = c.x7d;
}
static u64 rdmsr_(u32 m)
{
    if (c.leaf6c && m == 0xE8) return aperf;
    if (c.leaf6c && m == 0xE7) return mperf;
    if (c.tj) switch (m) {
    case 0x19C: { int d = c.tj - (int)temp; return 0x80000000u | (u32)(d < 0 ? 0 : d) << 16; }
    case 0x1B1: if (c.leaf6a & 64) { int d = c.tj - (int)temp; return (u32)(d < 0 ? 0 : d) << 16 | 2; } break;
    case 0x1A2: if (!c.core2) return (u64)c.tj << 16; break;
    case 0x1A0: return misc;
    } else switch (m) {
    case 0xC0010058: return c.zen == 2 ? 0xF0000000u | 1 : 0;
    case 0xC0010015: return hwcr;
    }
    printf("FAILED: %s: RDMSR %x\n", c.name, m); exit(1);
}
static void wrmsr_(u32 m, u64 v)
{
    if (c.tj && m == 0x1A0) { if ((misc ^ v) & ~(1ull << 38)) goto bad; misc = v; return; }
    if (!c.tj && m == 0xC0010015) { if ((hwcr ^ v) & ~(1ull << 25)) goto bad; hwcr = v; return; }
bad: printf("FAILED: %s: WRMSR %x %llx\n", c.name, m, (unsigned long long)v); exit(1);
}
static u32 cfg(int d3, int off)
{
    if (off == 0) return 0x16301022;
    if (d3) return off == 0xA4 ? tctl() : off == 0x64 ? c.htc : 0;
    if (off == 0x60) return smn;
    if (off == 0x64) return smn == 0x59800 && c.zen ? tctl() : 0;
    return 0;
}
static u8 mm0[4096], mm3[4096];
static void *map_mmio64(u64 a, u32 n) { return a == 0xF0000000u ? mm0 : a == 0xF00C3000u ? mm3 : 0; }
static u32 cfg_rd(volatile u8 *p) { return p >= mm3 && p < mm3 + 4096 ? cfg(1, (int)(p - mm3)) : cfg(0, (int)(p - mm0)); }
static void cfg_wr(volatile u8 *p, u32 v) { if (p == mm0 + 0x60) smn = v; else { printf("FAILED: config write\n"); exit(1); } }
static u32 inl(u16 p) { return p == 0xCF8 ? cf8 : cfg((cf8 >> 8 & 0xFF) == 0xC3, (int)(cf8 & 0xFC)); }
static void outl(u16 p, u32 v) { if (p == 0xCF8) cf8 = v; else if ((cf8 & 0xFF) == 0x60) smn = v; }

#include "thermal_body.h"

static double power;                            /* degrees over the room it would settle at, DOS running flat out */
static int nested;
static void tick(void)
{
    int turbo_off = c.tj ? (int)(misc >> 38 & 1) : (int)(hwcr >> 25 & 1), run = !nested && power > 0;
    double heat = run ? power * (turbo_off ? 0.75 : 1) : 5;
    ticks++; tsc += 3000000;
    temp += (25 + heat - temp) / 5000;          /* 5 s to settle */
    if (run) { mperf += 3000000; aperf += turbo_off ? 3000000 : 4500000; }
    nested++; thermal_tick(); nested--;
    if (!nested) { nested++; thermal_rest(); nested--; }
}
static void secs(int s) { for (u32 e = ticks + (u32)s * 1000; (int32_t)(ticks - e) < 0; ) tick(); }
static void show(void)
{
    struct regs r = { .ebx = 0, .ecx = 300 };
    r.edx = 0;
    for (;;) { r.ebx = 0; r.ecx = 300; thermal_api(&r); if (!CX(&r)) break; fwrite(guest, 1, CX(&r), stdout); }
}
static void expect(int ok, const char *what) { if (!ok) { printf("FAILED: %s (temp %.1f, rest %d, turbo_want %d)\n", what, temp, rest_level, turbo_want); show(); exit(1); } printf("  ok: %s\n", what); }

#define INTEL { 0x16, 0x756E6547, 0x6C65746E, 0x49656E69 }
#define AMD { 0x10, 0x68747541, 0x444D4163, 0x69746E65 }
int main(int argc, char **argv)
{
    int k = argc > 1 ? atoi(argv[1]) : -1;
    if (k < 0) {                                /* each on a fresh copy of thermal.c's state */
        for (int i = 0; i < 11; i++) { char b[256]; snprintf(b, sizeof b, "%s %d", argv[0], i); fflush(stdout); if (system(b)) return 1; }
        puts("all passed");
        return 0;
    }
    switch (k) {
    case 0: case 1: case 2: case 8: case 9: case 10:
        c = (typeof(c)){ INTEL, 0x906EA, 0, 0x77, 1, 0x100, "Intel(R) Core(TM) i7-8750H CPU @ 2.20GHz", 100 };
        if (k == 1) cmdline = "cool=off"; else if (k == 2) cmdline = "debug=1 cool=on";
        if (k == 9) cmdline = "cool=75"; else if (k == 10) cmdline = "rest=50 cool=off";
        if (k == 8) misc = 1ull << 38, c.leaf6a = 0x75;
        break;
    case 3: c = (typeof(c)){ INTEL, 0x10676, 0, 1, 1, 0, "Intel(R) Core(TM)2 Duo CPU P8600", 100, .core2 = 1 }; break;
    case 4: c = (typeof(c)){ AMD, 0xA50F00, 0, 4, 1, 0x300, "AMD Ryzen 7 5700G with Radeon Graphics", 0, 2 }; break;
    case 5: c = (typeof(c)){ AMD, 0x800F11, 0, 4, 1, 0x300, "AMD Ryzen 7 1800X Eight-Core Processor", 0, 1 }; break;
    case 6: c = (typeof(c)){ AMD, 0x700F01, 0, 0, 1, 0x200, "AMD Athlon(tm) 5350 APU", 0, 0, 1, .htc = 1 | 76 << 16 }; break;
    case 7: c = (typeof(c)){ INTEL, 0x663, 0x80000000u, 0, 0, 0, "QEMU Virtual CPU version 2.5+" }; break;
    }
    printf("== %s %s\n", c.name, cmdline);
    if (k == 5) temp = 60;                      /* Tctl: 20 more than it is */
    thermal_init();
    if (k == 7) { expect(!sensor && !ready, "nothing touched in a virtual machine"); show(); return 0; }
    if (k == 5) { expect(now_mc == 40000, "the 1800X's 20 C offset taken off"); show(); return 0; }
    expect(now_mc / 1000 == 40, "reads 40 C");
    if (k == 6) expect(limit == 90000, "limit from the northbridge");
    if (k == 9) {
        double top = 0;
        quiet = 1; power = 110; secs(120);
        for (int i = 0; i < 240; i++) { secs(1); if (temp > top) top = temp; }
        quiet = 0; show();
        printf("  at most %.1f C\n", top);
        expect(turbo_want && rested && top < 79 && temp > 65, "cool=75: kept at about 75 C");
        struct regs r = { .ebx = 2, .ecx = 60 };
        thermal_api(&r); quiet = 1; secs(120); quiet = 0;
        expect(temp < 64, "VMTEMP 60");
        r = (struct regs){ .ebx = 1, .ecx = 0 };
        thermal_api(&r); quiet = 1; secs(120); quiet = 0;
        expect(!target && temp > 80, "VMTEMP AUTO: up to the CPU's limit again");
        return 0;
    }
    if (k == 10) {
        u32 t0 = ticks, r0 = rested;
        power = 50; secs(10); show();
        u32 p = (rested - r0) * 100 / (ticks - t0);
        expect(p >= 47 && p <= 53, "rest=50: half of the time");
        struct regs r = { .ebx = 3, .ecx = 0 };
        thermal_api(&r); r0 = rested; secs(5);
        expect(rested == r0, "VMTEMP REST 0");
        return 0;
    }
    power = 50; secs(60);
    expect(turbo_want == (k == 2) && !rest_level, "75 C: left alone");
    double max = 0;
    quiet = 1;
    power = 110; secs(40);
    for (int i = 0; i < 240; i++) { secs(1); if (temp > max) max = temp; }
    quiet = 0;
    show();
    printf("  settled at %.0f..%.0f C, DOS rested %u ms in all; OSD \"%s\"\n", temp, max, rested, osd);
    if (k == 1) { expect(!rested && !(misc >> 38 & 1) && temp > 130, "cool=off: hands off"); return 0; }
    expect(max < limit / 1000 + 1, "kept at or under the limit");
    expect(rested > 1000, "DOS rested");
    if (turbo_msr) { cpu_now = 1; thermal_cpu(); expect(turbo_is[1] == 1, "the helper's turbo is off too"); cpu_now = 0; }
    quiet = 1; power = 20; secs(120); quiet = 0;
    expect(!rest_level && turbo_want == (k == 2), k == 2 ? "cool again: full speed, turbo stays off" : "cool again: full speed, turbo back");
    if (k == 8) expect(turbo_fw_off && misc == 1ull << 38, "a turbo off in the firmware is left off");
    cpu_now = 1; thermal_cpu(); cpu_now = 0;
    struct regs r = { .ebx = 1, .ecx = 2 };
    thermal_api(&r);
    expect(BX(&r) == 0x564D && AX(&r) == now_mc / 1000 && !turbo_want, "VMTEMP OFF");
    return 0;
}
