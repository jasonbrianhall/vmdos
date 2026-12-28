/* The CPU's temperature, how busy it is, and keeping it from overheating
   (VMTEMP.COM, INT 2Fh AX=5654h).

   DOS never rests: a game's main loop, or a program waiting on the timer
   in a loop, keeps a core at its highest turbo clock for as long as it
   runs, and nothing under DOS watches the temperature as Windows or Linux
   would. The CPU protects itself (it throttles at its limit), and its fan is
   the firmware's; what vmdos does is make less heat:

     turbo off    near the limit the CPU's turbo / boost clocks are turned
                  off. DOS doesn't miss them, and the top few hundred MHz
                  cost the most heat.
     rests        still too hot: DOS is halted (HLT) for 20% of the time,
                  then 50%, then 75%, a millisecond at a time. The timer, sound, screen and
                  drivers go on.

   Both are undone as it cools. cool=on: turbo off from the start (VMTEMP
   COOL); cool=off: only the readings (VMTEMP OFF).

   cool=75 (VMTEMP 75): the same, but to stay at about 75 C and not only
   under the CPU's own limit. rest=50 (VMTEMP REST 50): DOS halted half of
   the time whatever the temperature, for a CPU with no sensor known here.

   Sensors: Intel's digital thermal sensor (core and package, Linux's
   coretemp), AMD's Tctl through the northbridge's or SMU's registers
   (Linux's k10temp, family 10h on). Read from the boot CPU's timer tick,
   four times a second. In a virtual machine: nothing (the MSRs may fault).
   The load is MPERF against the TSC: MPERF counts only while the CPU isn't
   halted; the clock is APERF against MPERF.

   tests/thermal runs this file on the build PC. */
#include "kernel.h"

#ifndef THERMAL_TEST
static inline u64 rdmsr_(u32 m) { u32 lo, hi; __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(m)); return (u64)hi << 32 | lo; }
static inline void wrmsr_(u32 m, u64 v) { __asm__ volatile("wrmsr" :: "c"(m), "a"((u32)v), "d"((u32)(v >> 32)) : "memory"); }
static void cpuid_(u32 leaf, u32 *r) { __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(0)); }
/* Configuration space in memory: family 10h only takes it through EAX. */
static inline u32 cfg_rd(volatile u8 *p) { u32 v; __asm__ volatile("movl %1,%0" : "=a"(v) : "m"(*(volatile u32 *)p)); return v; }
static inline void cfg_wr(volatile u8 *p, u32 v) { __asm__ volatile("movl %1,%0" : "=m"(*(volatile u32 *)p) : "a"(v)); }
#endif

enum { S_NONE, S_INTEL, S_K10, S_F15M60, S_ZEN };
enum { COOL_AUTO, COOL_ON, COOL_OFF };

static int sensor, family, model, has_pkg, has_perf, vm;
static int ready;                              /* thermal_init is through */
static int limit;                              /* mC: where the CPU throttles itself, about */
static int limit_known;                        /* the CPU says so (else a usual value) */
static int adjust;                             /* AMD: Tctl reads this much too high on some models */
static int may_act;                            /* the readings are good enough to act on */
static int mode;
static int target;                             /* C, VMTEMP n; 0: near the CPU's limit only */
static volatile int rest_pct;                  /* VMTEMP REST n: DOS halted this much always, in tens */
static char brand[49];

static int now_mc, peak_mc = -1000000;
static u32 peak_at, n_reads;

/* ---------------- turbo ----------------
   Intel: IA32_MISC_ENABLE bit 38 (the package's); AMD: HWCR bit 25, each
   core its own. Each CPU sets its own as it passes by (thermal_cpu). */
static u32 turbo_msr;                          /* 0: no turbo to turn off (or the firmware has) */
static u64 turbo_bit;
static int turbo_fw_off;
static volatile int turbo_want;                /* 1: off */
static int turbo_is[2 + SMP_SLOTS];            /* by smp_cpu(): as each has it now */

/* ---------------- load ---------------- */
#define MINUTE 60
static struct load { u64 a, m, t; u32 at, n; u8 pct[MINUTE]; u16 mhz[MINUTE]; } loads[2];   /* the boot CPU, the helper */

/* The CPU this runs on: turbo as wanted, and (boot CPU, helper) its load,
   once a second. From the boot CPU's tick and the helpers' loops. */
void thermal_cpu(void)
{
    int c = smp_cpu();
    if (!ready) return;
    if (turbo_msr && turbo_is[c] != turbo_want) {
        int off = turbo_want;
        u64 v = rdmsr_(turbo_msr);
        wrmsr_(turbo_msr, off ? v | turbo_bit : v & ~turbo_bit);
        turbo_is[c] = off;
    }
    if (!has_perf || c > 1) return;
    struct load *l = &loads[c];
    if (l->t && ticks - l->at < 1000) return;
    u64 a = rdmsr_(0xE8), m = rdmsr_(0xE7), t = tsc_read();
    if (l->t && a >= l->a && m >= l->m && t > l->t) {
        /* a second's counts, in 1024ths: 32 bits are plenty */
        u32 da = (u32)((a - l->a) >> 10), dm = (u32)((m - l->m) >> 10), dt = (u32)((t - l->t) >> 10);
        u32 p = dt >= 100 ? dm / (dt / 100) : 0;
        l->pct[l->n % MINUTE] = (u8)(p > 100 ? 100 : p);
        l->mhz[l->n % MINUTE] = dm ? (u16)((u64)(tsc_khz() / 1000) * da / dm) : 0;
        l->n++;
    }
    l->a = a; l->m = m; l->t = t; l->at = ticks;
}

/* The average over the last minute (or since the start); mhz while busy. */
static int load_avg(int c, u32 *pct, u32 *mhz)
{
    struct load *l = &loads[c];
    u32 n = l->n < MINUTE ? l->n : MINUTE, p = 0, f = 0;
    if (!n) return 0;
    for (u32 i = 0; i < n; i++) { p += l->pct[i]; f += (u32)l->mhz[i] * l->pct[i]; }
    *pct = p / n;
    *mhz = p ? f / p : 0;
    return 1;
}

/* ---------------- the sensors ---------------- */
static volatile u8 *nb0, *nb3;                 /* AMD's 00:00.0 and 00:18.3, in memory (MMCONFIG); 0: ports CF8h/CFCh */

/* Without MMCONFIG: the ports, from the timer tick, which may have come
   between someone's CF8h and CFCh: the address is put back. */
static u32 nb_rd(int dev3, int off)
{
    volatile u8 *p = dev3 ? nb3 : nb0;
    if (p) return cfg_rd(p + off);
    u32 old = inl(0xCF8);
    outl(0xCF8, (dev3 ? 0x8000C300u : 0x80000000u) | (u32)off);
    u32 v = inl(0xCFC);
    outl(0xCF8, old);
    return v;
}
static void nb_wr(int off, u32 v)
{
    if (nb0) { cfg_wr(nb0 + off, v); return; }
    u32 old = inl(0xCF8);
    outl(0xCF8, 0x80000000u | (u32)off);
    outl(0xCFC, v);
    outl(0xCF8, old);
}
/* A register behind an index / data pair of the root complex; the index is
   put back (the firmware's SMM code uses the pair too). */
static u32 nb_indirect(int ix, u32 reg)
{
    u32 old = nb_rd(0, ix);
    nb_wr(ix, reg);
    u32 v = nb_rd(0, ix + 4);
    nb_wr(ix, old);
    return v;
}

static int amd_temp(u32 r)
{
    int t = (int)(r >> 21) * 125;
    if ((r & (1u << 19)) || (r & (3u << 16)) == (3u << 16)) t -= 49000;   /* the -49..206 C range */
    return t - adjust;
}

static int read_mc(int *t)                     /* 1: a good reading */
{
    u32 r;
    switch (sensor) {
    case S_INTEL: {
        int best = -1000000;
        r = (u32)rdmsr_(0x19C);                                     /* this core: the one DOS runs on */
        if (r & 0x80000000u) best = limit - (int)(r >> 16 & 0x7F) * 1000;
        if (has_pkg) {
            r = (u32)rdmsr_(0x1B1);
            int p = limit - (int)(r >> 16 & 0x7F) * 1000;
            if (p > best) best = p;
        }
        if (best == -1000000) return 0;
        *t = best;
        return 1; }
    case S_ZEN: r = nb_indirect(0x60, 0x00059800); break;
    case S_F15M60: r = nb_indirect(0xB8, 0xD8200CA4); break;
    case S_K10: r = nb_rd(1, 0xA4); break;
    default: return 0;
    }
    if (!r || r == 0xFFFFFFFFu) return 0;
    *t = amd_temp(r);
    return *t > -40000 && *t < 150000;
}

static void amd_init(void)
{
    static const struct { const char *name; int adj; } tctl[] = {   /* Linux k10temp's tctl_offset_table */
        { "Ryzen 5 1600X", 20000 }, { "Ryzen 7 1700X", 20000 }, { "Ryzen 7 1800X", 20000 }, { "Ryzen 7 2700X", 10000 },
        { "Ryzen Threadripper 19", 27000 }, { "Ryzen Threadripper 29", 27000 } };
    if (family < 0x10) return;
    u64 mc = rdmsr_(0xC0010058);                                    /* MMIO configuration base */
    if (mc & 1) {
        u64 base = mc & 0x0000FFFFFFF00000ull;
        nb0 = map_mmio64(base, 4096);
        nb3 = map_mmio64(base + 0xC3000, 4096);
        if (!nb0 || !nb3) nb0 = nb3 = 0;
    }
    if ((nb_rd(0, 0) & 0xFFFF) != 0x1022) return;
    limit = 95000;
    may_act = 1;
    if (family >= 0x17) sensor = S_ZEN;
    else if (family == 0x15 && model >= 0x60 && model < 0x80) sensor = S_F15M60;
    else if ((nb_rd(1, 0) & 0xFFFF) == 0x1022) {
        sensor = S_K10;
        u32 h = nb_rd(1, 0x64);                                     /* hardware thermal control: on, its limit */
        int l = 52000 + (int)(h >> 16 & 0x7F) * 500;
        if ((h & 1) && l >= 65000) { limit = l; limit_known = 1; }
        else limit = 90000;
        if (family == 0x10) may_act = 0;                            /* erratum 319: some of these read nonsense */
    }
    for (unsigned i = 0; i < sizeof tctl / sizeof *tctl; i++) if (family == 0x17 && strstr(brand, tctl[i].name)) adjust = tctl[i].adj;
}

static void intel_init(u32 leaf6)
{
    if (family != 6 || !(leaf6 & 1)) return;                        /* no digital sensor */
    sensor = S_INTEL;
    may_act = 1;
    limit = 100000;
    has_pkg = leaf6 >> 6 & 1;
    /* Nehalem and later say what their limit is; Core 2 and the first Atoms fault on the MSR. */
    if (model >= 0x1A && model != 0x1C && model != 0x1D && model != 0x26 && model != 0x27 && model != 0x35 && model != 0x36) {
        int tj = (int)((u32)rdmsr_(0x1A2) >> 16 & 0xFF);
        if (tj >= 60 && tj <= 125) { limit = tj * 1000; limit_known = 1; }
    }
}

static int dec(const char *s) { int n = 0; while (*s >= '0' && *s <= '9' && n < 1000) n = n * 10 + *s++ - '0'; return n; }
static void set_target(int c) { target = !c ? 0 : c < 40 ? 40 : c > 120 ? 120 : c; }
static void set_rest(int pct) { rest_pct = pct > 90 ? 90 : (pct + 5) / 10 * 10; }

/* Boot CPU, before the helpers start. */
void thermal_init(void)
{
    if (!has_cpuid()) return;
    u32 r[4], maxl, maxx, leaf6[4] = { 0, 0, 0, 0 };
    cpuid_(0, r);
    maxl = r[0];
    int intel = r[1] == 0x756E6547, amd = r[1] == 0x68747541 || r[1] == 0x6F677948;   /* AuthenticAMD, HygonGenuine */
    if (maxl < 1) return;
    cpuid_(1, r);
    family = (int)(r[0] >> 8 & 15); model = (int)(r[0] >> 4 & 15);
    if (family == 6 || family == 15) model |= (int)(r[0] >> 12 & 0xF0);
    if (family == 15) family += (int)(r[0] >> 20 & 0xFF);
    vm = r[2] >> 31;
    cpuid_(0x80000000u, r);
    maxx = r[0] >= 0x80000000u ? r[0] : 0;
    if (maxx >= 0x80000004u) {
        for (u32 i = 0; i < 3; i++) { cpuid_(0x80000002u + i, r); memcpy(brand + i * 16, r, 16); }
        char *s = brand;
        while (*s == ' ') s++;
        memmove(brand, s, strlen(s) + 1);
        for (int n = (int)strlen(brand); n && brand[n - 1] == ' '; ) brand[--n] = 0;
    }
    const char *o = strstr(cmdline, "cool=");
    if (o && o[5] >= '0' && o[5] <= '9') set_target(dec(o + 5));
    else if (o) mode = !strncmp(o + 5, "on", 2) ? COOL_ON : !strncmp(o + 5, "off", 3) ? COOL_OFF : COOL_AUTO;
    o = strstr(cmdline, "rest=");
    if (o) set_rest(dec(o + 5));
    if (vm || (!intel && !amd)) return;
    if (maxl >= 6) cpuid_(6, leaf6);
    has_perf = (leaf6[2] & 1) && tsc_khz();

    if (intel) {
        intel_init(leaf6[0]);
        /* Off already, bit 1 reads 0 */
        if (family == 6 && (leaf6[0] & 2)) { turbo_msr = 0x1A0; turbo_bit = 1ull << 38; }
        else if (family == 6 && (leaf6[0] & 1) && model >= 0x1A && (rdmsr_(0x1A0) >> 38 & 1)) turbo_fw_off = 1;
    } else {
        amd_init();
        if (maxx >= 0x80000007u) cpuid_(0x80000007u, r); else r[3] = 0;
        if (family >= 0x10 && (r[3] & (1u << 9))) {                 /* core performance boost */
            if (rdmsr_(0xC0010015) >> 25 & 1) turbo_fw_off = 1;
            else { turbo_msr = 0xC0010015; turbo_bit = 1u << 25; }
        }
    }
    turbo_want = mode == COOL_ON;
    int t;
    if (sensor && !read_mc(&t)) { kprintf("thermal: the CPU's sensor gives no reading\n"); sensor = S_NONE; }
    if (sensor) {
        now_mc = t;
        kprintf("thermal: CPU at %d C, limit %s%d C%s%s\n", t / 1000, limit_known ? "" : "about ", limit / 1000,
                turbo_msr ? ", turbo on" : turbo_fw_off ? ", turbo off in the firmware" : "",
                mode == COOL_ON ? "; cool=on: turbo off" : mode == COOL_OFF ? "; cool=off" : "");
    } else kprintf("thermal: no temperature sensor vmdos knows (family %x, model %x)\n", family, model);
    ready = 1;
}

/* ---------------- keeping it cool ---------------- */
static const u8 level_pct[] = { 0, 20, 50, 75 };                    /* of the time DOS is halted */
static volatile int rest_level;
static u32 n_turbo_off, n_rests;
static int hot, cool_secs, log_left = 40;

static void act(const char *what)
{
    if (log_left > 0 && log_left--) kprintf("thermal: CPU at %d C (limit %d): %s\n", now_mc / 1000, limit / 1000, what);
}

/* Each reading, four times a second. */
static void govern(void)
{
    static int div;
    if (mode == COOL_OFF || !may_act) {
        rest_level = 0;
        turbo_want = mode == COOL_ON;
        return;
    }
    int room = limit - now_mc;
    if (target && target * 1000 + 4000 < limit) room = target * 1000 + 4000 - now_mc;   /* turbo off 6 C under it, rests at it */
    hot = room <= 10000 ? hot + 1 : 0;                              /* half a second of it, not a spike */
    if (hot >= 2 && !turbo_want && turbo_msr) {
        turbo_want = 1;
        if (!n_turbo_off++) video_osd("CPU hot: turbo off (VMTEMP)");
        act("turbo off");
    }
    if (++div < 4) return;                                          /* the rest once a second: heat is slow */
    div = 0;
    if (room <= 4000 && (turbo_want || !turbo_msr)) {
        if (hot >= 2 && rest_level < 3) {
            rest_level++;
            if (!n_rests++) video_osd("CPU too hot: DOS slowed down (VMTEMP)");
            act(rest_level == 1 ? "DOS rests 20% of the time" : rest_level == 2 ? "DOS rests 50% of the time" : "DOS rests 75% of the time");
        }
    } else if (room >= 9000 && rest_level) {
        rest_level--;
        act(rest_level ? "cooler, DOS rests less" : "cooler, DOS at full speed");
    }
    cool_secs = room >= 20000 && !rest_level ? cool_secs + 1 : 0;
    if (cool_secs >= 30 && turbo_want && mode == COOL_AUTO) {
        turbo_want = 0;
        act("cool again, turbo on");
    }
}

/* Boot CPU, its timer tick (interrupts off). */
void thermal_tick(void)
{
    if (!ready || (ticks & 255) != 100) return;
    int t;
    if (sensor && read_mc(&t)) {
        now_mc = t;
        n_reads++;
        if (t > peak_mc) { peak_mc = t; peak_at = ticks; }
        govern();
    }
    thermal_cpu();
}

/* Boot CPU, about to go back to DOS (v86.c, the end of a tick that came in
   real or protected mode; hv.c, before the VM runs), interrupts off: DOS's
   rest, if it's due one. A millisecond at a time, spread evenly (50%: every
   other one), so a game's frames and sound interrupts stay even. */
int thermal_resting;
void thermal_rest(void)
{
    static u32 last, due;
    u32 pct = level_pct[rest_level];
    if (pct < (u32)rest_pct) pct = (u32)rest_pct;
    if (!pct || ticks == last) return;
    thermal_resting = 1;
    for (due += pct; due >= 100; due += pct) {
        due -= 100;
        for (u32 t0 = ticks; ticks == t0; ) idle_wait();
    }
    thermal_resting = 0;
    last = ticks;
}

/* ---------------- VMTEMP.COM ---------------- */
static char text[1024];
static u32 text_len;
static void add(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(text + text_len, sizeof text - text_len, fmt, ap);
    va_end(ap);
    if (n > 0) text_len += (u32)n;
    if (text_len > sizeof text - 1) text_len = sizeof text - 1;
}

static void report(void)
{
    u32 p, f;
    int t;
    text_len = 0; text[0] = 0;
    if (brand[0]) add("%s\r\n", brand);
    if (vm) {
        add("No readings: this is a virtual machine.\r\n");
        if (rest_pct) add("Rest         DOS halted %d%% of the time (VMTEMP REST)\r\n", rest_pct);
        return;
    }
    if (sensor && read_mc(&t)) {
        now_mc = t;
        if (t > peak_mc) { peak_mc = t; peak_at = ticks; }
    }
    if (sensor) {
        u32 s = peak_at / 1000;
        add("Temperature  %d C (the CPU's limit: %s%d C)\r\n", now_mc / 1000, limit_known ? "" : "about ", limit / 1000);
        add("Highest      %d C, %u:%02u:%02u after vmdos started\r\n", peak_mc / 1000, s / 3600, s / 60 % 60, s % 60);
    } else add("Temperature  no sensor vmdos knows (family %x, model %x)\r\n", family, model);
    if (load_avg(0, &p, &f)) {
        add("Busy         DOS's CPU %u%%", p);
        if (f) add(" at %u MHz", f);
        if (load_avg(1, &p, &f)) add(", the screen's and sound's %u%%", p);
        add(" (last minute)\r\n");
    }
    add("Turbo        %s\r\n", turbo_fw_off ? "off in the PC's firmware setup" : !turbo_msr ? "this CPU has none" :
        !turbo_want ? "on" : mode == COOL_ON ? "off (VMTEMP COOL)" : "off for now, the CPU got hot");
    add("Cooling      %s\r\n", !sensor && mode != COOL_ON ? "none: vmdos can't tell how hot it is" :
        mode == COOL_OFF ? "off (VMTEMP OFF)" : !may_act ? "turbo only, on this CPU" :
        rest_level == 3 ? "DOS slowed to a quarter" : rest_level == 2 ? "DOS slowed to half" : rest_level ? "DOS slowed a little" :
        target ? "automatic" : mode == COOL_ON ? "turbo off, and DOS slowed down when it's still too hot" : "automatic, near the limit");
    if (target && sensor && may_act && mode != COOL_OFF) add("Keep under   about %d C (VMTEMP %d)\r\n", target, target);
    if (rest_pct) add("Rest         DOS halted %d%% of the time (VMTEMP REST)\r\n", rest_pct);
    if (n_turbo_off || n_rests) add("So far       turbo turned off %u time%s, DOS slowed %u time%s (DMESG says when)\r\n",
                                    n_turbo_off, n_turbo_off == 1 ? "" : "s", n_rests, n_rests == 1 ? "" : "s");
    if (sensor == S_INTEL && ((u32)rdmsr_(has_pkg ? 0x1B1 : 0x19C) & 2)) add("The CPU has hit its limit and throttled itself since it was powered on.\r\n");
}

static void set_mode(int m)
{
    mode = m;
    if (m != COOL_ON) { target = 0; rest_pct = 0; }
    hot = cool_secs = 0;
    rest_level = 0;
    turbo_want = mode == COOL_ON;
    thermal_cpu();
}

static void set(int fn, int v)                 /* as BL and CL below */
{
    if (fn == 1 && v <= COOL_OFF) set_mode(v);
    else if (fn == 2) {
        if (mode == COOL_OFF) set_mode(COOL_AUTO);
        set_target(v);
    } else if (fn == 3) set_rest(v);
}

/* vmtemp in the media console (media.c), from the timer tick. */
const char *thermal_text(int fn, int v)
{
    u32 fl;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(fl) :: "memory");
    set(fn, v);
    report();
    if (fl & EFL_IF) sti();
    return text;
}

/* INT 2Fh AX=5654h: BL = 0 the text above: EDX = position (0: made anew),
   CX = size of the buffer at ES:DI; returns CX = bytes, EDX = the next
   position. BL = 1: CL = 0 automatic, 1 turbo off, 2 off. BL = 2: CL = the
   temperature to stay under, C (0: none). BL = 3: CL = percent DOS rests.
   BX = 'VM', AX = the temperature in C (8000h: can't tell). */
void thermal_api(struct regs *r)
{
    u32 pos = r->edx, room = CX(r);
    int fn = BL(r);
    BX(r) = 0x564D;
    u32 fl;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(fl) :: "memory");   /* the tick reads the same registers */
    if (fn >= 1 && fn <= 3) set(fn, (int)(room & 0xFF));
    else {
        if (!pos) report();
        u32 n = pos < text_len ? text_len - pos : 0;
        if (n > room) n = room;
        memcpy(gptr(LIN(r->v86_es, DI(r))), text + pos, n);
        CX(r) = (u16)n;
        r->edx = pos + n;
    }
    AX(r) = sensor ? (u16)(now_mc / 1000) : 0x8000;
    if (fl & EFL_IF) sti();
}
