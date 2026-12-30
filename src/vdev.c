/* Virtual hardware the DOS guest sees through trapped I/O ports:
   8259 PICs, 8254 PIT, 8042 keyboard controller, port 61h, A20, CMOS. */
#include "kernel.h"

/* ---------------- 8259 ---------------- */
struct pic { u8 irr, isr, imr, base, init, icw4, read_isr; };
int mouse_log(void);
static int mlog_n;                                   /* mouselog: the interrupt path, the first 200 events */
#define MLOG(...) do { if (mouse_log() && mlog_n < 200) { mlog_n++; kprintf(__VA_ARGS__); } } while (0)
static struct pic pm = { 0, 0, 0xF8, 0x08, 0, 0, 0 };
static struct pic ps = { 0, 0, 0xFF, 0x70, 0, 0, 0 };
static int chosen_irq = -1;

/* Back to how the BIOS leaves them (a restart into a floppy, floppy.c). */
void vpic_reset(void)
{
    struct pic m = { 0, 0, 0xF8, 0x08, 0, 0, 0 }, s = { 0, 0, 0xFF, 0x70, 0, 0, 0 };
    pm = m; ps = s;
    chosen_irq = -1;
}

void vpic_raise(int irq)
{
    if (irq < 8) pm.irr |= 1 << irq;
    else ps.irr |= 1 << (irq - 8);
}

static int pic_best(struct pic *p, u8 extra)
{
    u8 pend = (p->irr & ~p->imr) | extra;
    for (int i = 0; i < 8; i++) {
        if (p->isr & (1 << i)) return -1;
        if (pend & (1 << i)) return i;
    }
    return -1;
}

int vpic_base0(void) { return pm.base; }
int vpic_masked(int irq) { return irq < 8 ? (pm.imr >> irq) & 1 : ((ps.imr >> (irq - 8)) & 1) | ((pm.imr >> 2) & 1); }
void vpic_lower(int irq) { if (irq < 8) pm.irr &= (u8)~(1 << irq); else ps.irr &= (u8)~(1 << (irq - 8)); }
int chosen_irq_of(int vec)                     /* the IRQ behind a vector the PICs deliver, -1: none */
{
    if (vec >= pm.base && vec < pm.base + 8) return vec - pm.base;
    if (vec >= ps.base && vec < ps.base + 8) return 8 + vec - ps.base;
    return -1;
}
int vpic_pending(void)
{
    int s = pic_best(&ps, 0);
    int m = pic_best(&pm, (s >= 0 && !(pm.imr & 4)) ? 4 : 0);
    if (m < 0) return -1;
    if (m == 2 && s >= 0) { chosen_irq = 8 + s; return ps.base + s; }
    if (m == 2) return -1;
    chosen_irq = m;
    return pm.base + m;
}

void vpic_ack(int vec)
{
    (void)vec;
    int irq = chosen_irq;
    if (irq < 0) return;
    if (irq < 8) { pm.isr |= 1 << irq; pm.irr &= ~(1 << irq); }
    else { ps.isr |= 1 << (irq - 8); ps.irr &= ~(1 << (irq - 8)); pm.isr |= 4; }
    chosen_irq = -1;
}

static int vpic_in_service(int irq)
{
    return irq < 8 ? (pm.isr >> irq) & 1 : (ps.isr >> (irq - 8)) & 1;
}

/* IRQ 0s that came while the monitor had DOS halted to cool the CPU
   (thermal_rest) and the one before was still waiting. A 8259 would drop
   them, and a game's music (a timer of 100 Hz and up) would play slow; here
   each follows as soon as DOS is done with the one before. */
static u32 irq0_owed;
static void irq0_repay(void)
{
    if (!irq0_owed || (pm.irr & 1) || (pm.isr & 1)) return;
    irq0_owed--;
    vpic_raise(0);
}

static void pic_eoi(struct pic *p)
{
    for (int i = 0; i < 8; i++)
        if (p->isr & (1 << i)) { p->isr &= ~(1 << i); break; }
    if (p == &pm) irq0_repay();
}
void vpic_eoi_master(void) { pic_eoi(&pm); }
void vpic_eoi_irq(int irq)
{
    if (irq < 8) pm.isr &= ~(1 << irq);
    else { ps.isr &= ~(1 << (irq - 8)); if (!ps.isr) pm.isr &= ~4; }
    irq0_repay();
}

int vpic_busy(int irq)
{
    struct pic *p = irq < 8 ? &pm : &ps;
    return ((p->isr | p->irr) >> (irq & 7)) & 1;
}

static void pic_out(struct pic *p, int a0, u8 v)
{
    if (!a0) {
        if (v & 0x10) { p->init = 1; p->icw4 = v & 1; p->imr = 0; p->isr = 0; p->irr = 0; serial_guest_eoi(); return; }
        if (v & 0x08) { if ((v & 3) == 2) p->read_isr = 0; else if ((v & 3) == 3) p->read_isr = 1; return; }
        if ((v & 0xE0) == 0x20) pic_eoi(p);                          /* non-specific EOI */
        else if ((v & 0xE0) == 0x60) { p->isr &= ~(1 << (v & 7)); if (p == &pm) irq0_repay(); }   /* specific EOI */
        serial_guest_eoi();                                          /* serial=dos: a level-triggered UART's line */
        return;
    }
    switch (p->init) {
    case 1: p->base = v & 0xF8; p->init = 2; return;
    case 2: p->init = p->icw4 ? 3 : 0; return;
    case 3: p->init = 0; return;
    }
    if (mouse_log() && (p->base == 0x70 || p == &ps)) MLOG("mouse: guest writes slave PIC mask %02x (IRQ 12 %s)\n", v, v & 0x10 ? "masked" : "open");
    p->imr = v;
}

static u8 pic_in(struct pic *p, int a0)
{
    if (a0) return p->imr;
    return p->read_isr ? p->isr : p->irr;
}

/* ---------------- 8254 ---------------- */
struct pitch { u32 reload, start; u16 latch; u8 mode, access, latched, rflip, wflip, wlo, wait; };
static struct pitch pit[3];
static u32 next_irq0;
static u8 port61;

u32 vpit_clock(void) { return pit_clock(); }

static u32 reload_of(struct pitch *c) { return c->reload ? c->reload : 65536; }

static u16 pit_count(int n)
{
    struct pitch *c = &pit[n];
    u32 rl = reload_of(c), e = pit_clock() - c->start;
    if (n == 2 && !(port61 & 1)) return (u16)rl;
    u32 v;
    if ((c->mode & 3) == 3) { v = rl - ((e * 2) % rl); v &= ~1u; }
    else v = rl - (e % rl);
    return (u16)v;
}

/* PC speaker: what channel 2's OUT and port 61h make of the speaker, as a
   snapshot taken at each change (a write to 42h, 43h for channel 2, or
   61h bits 0-1). The speaker sounds while 61h bit 1 is set and OUT2 is
   high. wait: a control word written, the count not yet (mode 0: OUT low
   meanwhile), or mode 1 not yet triggered by the gate. per: the PWM
   period (PIT clocks) when counts come at a steady rate, else 0. */
struct spk { u32 t, start, rl, per; u8 mode, p61, wait; };

/* High PIT clocks of a mode 3 square wave, period rl, in [0, x) */
static inline u32 sq_high(u32 x, u32 rl)
{
    u32 h = (rl + 1) / 2;
    return x / rl * h + (x % rl < h ? x % rl : h);
}

/* How many PIT clocks of [a, a + n) the speaker is driven (OUT2 high, 61h bit 1 set) */
static u32 spk_high(const struct spk *s, u32 a, u32 n)
{
    if (!(s->p61 & 2) || !n) return 0;
    if (s->wait) return s->mode == 0 ? 0 : n;
    if (!(s->p61 & 1)) return n;                     /* gate low: OUT2 high (counting held) */
    u32 rl = s->rl;
    switch (s->mode) {
    case 0: case 1: {                                /* low for rl clocks after the start, then high */
        u32 e = a - s->start;
        if (e >= rl) return n;
        u32 low = rl - e;
        return n > low ? n - low : 0; }
    case 3: case 7: {
        u32 ph = (a - s->start) % rl;
        return sq_high(ph + n, rl) - sq_high(ph, rl); }
    default: return n;                               /* 2, 4, 5: high but for one clock */
    }
}

static u32 spk_per, spk_lastw;

/* A count written to channel 2: PWM when they come at a steady rate. From
   a fast IRQ 0 (Silent Service II's ISOUND.SS: 7850 Hz) the period is the
   guest's channel 0 reload exactly; else the time since the last one. */
static void spk_count_written(u32 t)
{
    u32 d = t - spk_lastw, r0 = reload_of(&pit[0]), per = 0;
    spk_lastw = t;
    if (pit[2].mode != 0) { spk_per = 0; return; }
    if (r0 < PIT_PER_TICK && d >= r0 / 2 && d <= r0 * 3 / 2) per = r0;
    else if (d >= 40 && d <= 2400) per = spk_per && d + d / 8 >= spk_per && d <= spk_per + spk_per / 8 ? spk_per : d;
    static u32 said;                              /* logged once a rate holds for two counts */
    if (per && per == spk_per && per != said) { said = per; kprintf("speaker: PWM sound, %u Hz\n", PIT_HZ / per); }
    spk_per = per;
}

static struct spk spk_now(u32 t)
{
    struct spk s = { t, pit[2].start, reload_of(&pit[2]), spk_per, pit[2].mode, port61, pit[2].wait };
    return s;
}

static int pit_out2(void)
{
    struct spk s = spk_now(pit_clock());
    s.p61 |= 2;
    return spk_high(&s, s.t, 1) != 0;
}

/* The changes, timed, for speaker_mix to play at the time they were made:
   PWM speech (a timer IRQ writing a count to channel 2 in mode 0 at 6-16
   kHz, or 61h bit 1 toggled from a timed loop) changes the speaker many
   times within one 48 kHz output sample. */
#define SPK_Q 4096
static struct spk spkq[SPK_Q], spk_cur;
static u32 spk_head, spk_tail;

static void spk_event(u32 t)
{
    rlock_take(&sound_lock);
    u32 next = (spk_tail + 1) % SPK_Q;
    if (next == spk_head) { spk_cur = spkq[spk_head]; spk_head = (spk_head + 1) % SPK_Q; }   /* nobody rendering */
    spkq[spk_tail] = spk_now(t);
    spk_tail = next;
    rlock_drop(&sound_lock);
}

static void fast_pit_arm(u32 now);

/* The real PC speaker as the sound output (Ctrl+Shift+F2 to "PC speaker",
   audio=speaker, or no card): the guest's channel 2 writes and 61h bits
   0-1 go straight to the real 8254 and 61h, so the real chip makes the
   tones, and PWM, itself. audio.cpp asks (from either CPU); the boot CPU
   applies it at its next tick (vdev_tick), muted being off. The emulated
   channel 2 goes on as before: the guest reads it (61h bit 5, 42h). */
int audio_is_muted(void);
static volatile int spk_real_want;
static int spk_real_on;
void speaker_real(int on) { spk_real_want = on; }

static void real61(u8 v) { outb(0x61, (inb(0x61) & 0x0C) | (v & 3)); }   /* keep the NMI bits */

static void spk_real_sync(void)
{
    struct pitch *c = &pit[2];
    u8 acc = c->access ? c->access : 3;
    outb(0x43, 0x80 | acc << 4 | c->mode << 1);
    if (!c->wait || c->mode == 1) {                  /* a count written: the same again */
        if (acc & 1) outb(0x42, (u8)c->reload);
        if (acc & 2) outb(0x42, (u8)(c->reload >> 8));
    }
    real61(port61);
}

static void spk_real_tick(void)
{
    int want = spk_real_want && !audio_is_muted();
    if (want == spk_real_on) return;
    spk_real_on = want;
    if (want) spk_real_sync(); else real61(0);
}

static void pit_write(int n, u8 v)
{
    struct pitch *c = &pit[n];
    u32 old_rl = reload_of(c);
    if (n == 2 && spk_real_on) outb(0x42, v);
    int done = 0;
    switch (c->access) {
    case 1: c->reload = v; done = 1; break;
    case 2: c->reload = (u32)v << 8; done = 1; break;
    default:
        if (!c->wflip) { c->wlo = v; c->wflip = 1; }
        else { c->reload = c->wlo | (u32)v << 8; c->wflip = 0; done = 1; }
    }
    if (done) {
        u32 now = pit_clock();
        if (n == 2 && !c->wait && (c->mode & 3) >= 2) {
            /* Channel 2 running a square/rate wave, a new count with no control
               word: the 8254 takes it at the end of the current cycle, the wave
               goes on without a break. Music drivers (Caveman Ugh-Lympics,
               Dynamix's) rewrite the count every timer IRQ, the same note too:
               restarting the wave each time is a click per IRQ, a buzz. The same
               count: nothing changes. A new one: the same point of the cycle. */
            if (old_rl == reload_of(c)) return;
            u32 ph = (now - c->start) % old_rl;
            c->start = now - ph * reload_of(c) / old_rl;      /* < 2^32: ph < 65536 */
            spk_count_written(now);
            spk_event(now);
            return;
        }
        c->start = now;
        c->wait = c->mode == 1;                   /* mode 1 counts from the gate's next rising edge */
        if (n == 2) { spk_count_written(c->start); spk_event(c->start); }
        if (n == 0) {
            if (reload_of(c) != old_rl) irq0_owed = 0;
            next_irq0 = c->start + reload_of(c);
            fast_pit_arm(c->start);
            static u32 last_rl;
            if (reload_of(c) != last_rl) { last_rl = reload_of(c); dbg(2, "guest PIT ch0: reload %u (%u Hz), mode %u\n", last_rl, 1193182u / last_rl, c->mode); }
            if (reload_of(c) == 65536) video_vgalog_giveup();          /* vgalog: Windows putting the timer back as it quits */
        }
    }
}

static u8 pit_read(int n)
{
    struct pitch *c = &pit[n];
    u16 v;
    if (c->latched) v = c->latch; else v = pit_count(n);
    u8 r;
    switch (c->access) {
    case 1: r = (u8)v; c->latched = 0; break;
    case 2: r = v >> 8; c->latched = 0; break;
    default:
        if (!c->rflip) { r = (u8)v; c->rflip = 1; }
        else { r = v >> 8; c->rflip = 0; c->latched = 0; }
    }
    return r;
}

static void pit_control(u8 v)
{
    int n = v >> 6;
    if (n == 3) return;                       /* read-back: not supported */
    struct pitch *c = &pit[n];
    if (((v >> 4) & 3) == 0) {
        if (!c->latched) { c->latch = pit_count(n); c->latched = 1; c->rflip = 0; }
        return;
    }
    c->access = (v >> 4) & 3;
    c->mode = (v >> 1) & 7;
    c->rflip = c->wflip = 0;
    c->latched = 0;
    if (n == 2) { c->wait = 1; spk_per = 0; spk_event(pit_clock()); if (spk_real_on) outb(0x43, v); }   /* mode 0: OUT low until the count */
}

/* Channel 0 faster than the host's 1 kHz tick: the APIC timer (smp.c)
   interrupts at the next IRQ 0's time, so DOS gets its 8 kHz (Parrot's
   VOICE.DRV) and its samples come when they should. Not below 40 PIT
   clocks (~30 kHz): a tiny reload must not take the CPU from DOS. */
#define FAST_PIT_MIN 40
static void fast_pit_arm(u32 now)
{
    if (reload_of(&pit[0]) >= PIT_PER_TICK) { fast_timer_arm(0); return; }
    int32_t left = (int32_t)(next_irq0 - now);
    fast_timer_arm(left < FAST_PIT_MIN ? FAST_PIT_MIN : (u32)left);
}

static void irq0_check(void)
{
    u32 now = pit_clock(), per = reload_of(&pit[0]);
    if ((int32_t)(now - next_irq0) >= 0) {
        extern u32 stat_irq0;
        stat_irq0++;
        if ((pm.irr & 1) && !(pm.imr & 1) && (pit[0].mode & 3) >= 2 && (thermal_resting || irq0_owed)) {
            if (irq0_owed <= 20 * PIT_PER_TICK / (per < FAST_PIT_MIN ? FAST_PIT_MIN : per)) irq0_owed++;   /* 20 ms of them */
        } else vpic_raise(0);
        next_irq0 += per < FAST_PIT_MIN ? FAST_PIT_MIN : per;
        /* Fell behind: drop the backlog. A fast timer (a sample player)
           catches up a few ms instead, an IRQ each time DOS can take one,
           so it doesn't come out slow after a long host tick. */
        if ((int32_t)(now - next_irq0) >= (per < PIT_PER_TICK ? 4 * (int32_t)PIT_PER_TICK : 0))
            next_irq0 = now + per;
    }
    if (per < PIT_PER_TICK) fast_pit_arm(now);
}

void vdev_tick(void) { fast_timer_tick(); irq0_check(); spk_real_tick(); }   /* the host's tick */
void vdev_fast_tick(void) { irq0_check(); }        /* the APIC timer */

/* PC speaker, PIT time [t0, t1) into frames of 48 kHz. The speaker's
   driven time is integrated exactly (C, in PIT clocks, from the states
   above in force at each moment); each frame is its share over the last
   PWM period when there is one (the average over exactly one carrier
   period: the 7-16 kHz carrier and its harmonics cancel, the duty cycle,
   the voice, remains), else over the frame itself (a beep's square wave,
   61h toggled by hand). Then two low-pass stages (~5 kHz, the cone's
   inertia) and a DC block (a speaker left on, or PWM's mean, is silence). */
#define SPK_AMP 12000
#define SPK_H 128
static struct { u32 t, c; struct spk s; } spk_hist[SPK_H];   /* the states from t on, C at t */
static u32 spk_hn;                                            /* entries made; the newest is spk_hn - 1 */

/* C at time x; 0 if x is before the history kept */
static int spk_c_at(u32 x, u32 *c)
{
    for (u32 k = 0; k < SPK_H && k < spk_hn; k++) {
        u32 j = (spk_hn - 1 - k) % SPK_H;
        if ((int32_t)(x - spk_hist[j].t) >= 0) {
            *c = spk_hist[j].c + spk_high(&spk_hist[j].s, spk_hist[j].t, x - spk_hist[j].t);
            return 1;
        }
    }
    return 0;
}

static void spk_hist_add(u32 t, u32 c, const struct spk *s)
{
    u32 j = spk_hn++ % SPK_H;
    spk_hist[j].t = t; spk_hist[j].c = c; spk_hist[j].s = *s;
}

void speaker_mix(int32_t *lr, int frames, u32 t0, u32 t1)
{
    static int32_t lp1, lp2, dc_x, dc_y;
    static u32 ca;                                   /* C at the frame's start */
    u32 len = t1 - t0;
    if (!spk_hn || (int32_t)(t0 - spk_hist[(spk_hn - 1) % SPK_H].t) < 0) {
        spk_hn = 0;                                  /* first, or time went back: start over */
        spk_hist_add(t0, 0, &spk_cur);
        ca = 0;
    }
    for (int i = 0; i < frames; i++) {
        u32 a = t0 + (u32)i * len / (u32)frames, b = t0 + (u32)(i + 1) * len / (u32)frames;   /* < 2^32: frames, len small */
        while (spk_head != spk_tail && (int32_t)(spkq[spk_head].t - b) < 0) {
            u32 te = spkq[spk_head].t, c;
            if ((int32_t)(te - a) < 0) te = a;       /* late: from here */
            if (!spk_c_at(te, &c)) c = ca;
            spk_cur = spkq[spk_head];
            spk_head = (spk_head + 1) % SPK_Q;
            spk_hist_add(te, c, &spk_cur);
        }
        u32 cb = ca, cp;
        spk_c_at(b, &cb);
        u32 per = spk_cur.per;
        int32_t v;
        if (per && spk_c_at(b - per, &cp)) v = (int32_t)((cb - cp) * SPK_AMP / per);
        else v = b != a ? (int32_t)((cb - ca) * SPK_AMP / (b - a)) : 0;
        ca = cb;
        lp1 += (v - lp1) >> 1;
        lp2 += (lp1 - lp2) >> 1;
        int32_t y = lp2 - dc_x + (int32_t)(((int64_t)dc_y * 65400) >> 16);
        dc_x = lp2; dc_y = y;
        lr[2 * i] += y;
        lr[2 * i + 1] += y;
    }
    /* A long-idle state: fold it into a new entry now and then, so spk_high's spans stay short */
    u32 n = (spk_hn - 1) % SPK_H;
    if (t1 - spk_hist[n].t > 0x10000000u) {
        struct spk st = spk_hist[n].s;
        u32 c = ca;
        spk_c_at(t1, &c);
        if (st.mode <= 1 && !st.wait) st.mode = 4;   /* a one-shot long over: high */
        spk_hist_add(t1, c, &st);
        if (spk_cur.t == st.t) spk_cur = st;
    }
}

/* ---------------- keyboard controller ---------------- */
static u8 kq[64];
static u8 kq_head, kq_tail;
static u8 kbd_obuf, kbd_full, kbd_cmd;
static u8 kbd_aux;                    /* the byte in the output buffer is from the mouse */
static u8 ccb = 0x47;                 /* command byte: kbd + aux IRQs, system flag, translate */

/* The PS/2 mouse port (aux device), for programs with their own mouse code:
   commands through D4h, 3-byte packets on IRQ 12 made from the real mouse's
   motion (the INT 33h driver in mouse.c gets the same motion). */
static u8 mq[64];
static u8 mq_head, mq_tail;
static u8 aux_stream, aux_param;      /* reporting on; command waiting for its parameter */
static int aux_dx, aux_dy, aux_b, aux_moved;
static u32 aux_since;                 /* when the unread mouse byte arrived */

u32 vaux_drops;                       /* bios.c's packet assembly starts over after one */
static u8 mq_cont[64];                /* 1: the 2nd or 3rd byte of a movement packet */
static void mq_put_t(u8 v, u8 cont)
{
    u8 n = (mq_tail + 1) % sizeof mq;
    if (n == mq_head) return;
    mq[mq_tail] = v;
    mq_cont[mq_tail] = cont;
    mq_tail = n;
}
static void mq_put(u8 v) { mq_put_t(v, 0); }

/* From mouse_input(): motion in counts (dy positive = down) and buttons. */
void vaux_motion(int dx, int dy, int b)
{
    if (!aux_stream) return;
    aux_dx += dx; aux_dy += dy; aux_b = b & 7;
    aux_moved = 1;
}

static void aux_packet(void)
{
    int dx = aux_dx, dy = -aux_dy;                  /* PS/2: y up */
    if (dx > 255) dx = 255;
    if (dx < -256) dx = -256;
    if (dy > 255) dy = 255;
    if (dy < -256) dy = -256;
    aux_dx -= dx; aux_dy += dy;
    mq_put((u8)(0x08 | aux_b | (dx < 0 ? 0x10 : 0) | (dy < 0 ? 0x20 : 0)));
    mq_put_t((u8)dx, 1);
    mq_put_t((u8)dy, 1);
    if (!aux_dx && !aux_dy) aux_moved = 0;
}

static void aux_data(u8 v)
{
    if (mouse_log()) kprintf("mouse: PS/2 mouse port command %02x%s\n", v, aux_param ? " (parameter)" : "");
    if (aux_param) { aux_param = 0; mq_put(0xFA); return; }    /* sample rate / resolution value */
    mq_put(0xFA);
    switch (v) {
    case 0xFF: aux_stream = 0; mq_put(0xAA); mq_put(0x00); break;      /* reset: self-test passed, ID 0 */
    case 0xF6: case 0xF5: aux_stream = 0; break;                         /* defaults / disable */
    case 0xF4: aux_stream = 1; aux_dx = aux_dy = 0; break;               /* enable reporting */
    case 0xF3: case 0xE8: aux_param = 1; break;                          /* rate / resolution follow */
    case 0xF2: mq_put(0x00); break;                                      /* ID: standard mouse */
    case 0xE9: mq_put((u8)(aux_stream ? 0x20 : 0)); mq_put(2); mq_put(100); break;   /* status */
    case 0xEB: aux_packet(); break;                                      /* read data */
    }
}

/* INT 15h C2xx (BIOS PS/2 mouse services, bios.c) drive the same port, the
   way a BIOS talks to its 8042; bytes are taken from the output buffer by
   the BIOS IRQ 12 handler (trap 74h). */
void vaux_bios_enable(int on)
{
    aux_stream = (u8)on;
    aux_dx = aux_dy = 0; aux_moved = 0;
    if (on) { ccb |= 0x02; ccb &= ~0x20; ps.imr &= ~0x10; pm.imr &= ~0x04; }
}

void vaux_bios_reset(void)
{
    aux_stream = 0; aux_param = 0;
    mq_head = mq_tail = 0;
    if (kbd_full && kbd_aux) kbd_full = 0;
}

int vaux_bios_byte(void)
{
    if (!kbd_full || !kbd_aux) return -1;
    return vkbd_read_data();
}

static void kq_put(u8 v)
{
    u8 n = (kq_tail + 1) % sizeof kq;
    if (n == kq_head) return;
    kq[kq_tail] = v;
    kq_tail = n;
}

/* ---------------- slowdown, like MoSlo ----------------
   Old games time themselves by the CPU. After each 1 ms timer tick the
   monitor waits, so the guest runs only a slice of every millisecond:
   speed= on the command line (percent of full speed, to 0.001%: speed=5,
   speed=0.3, speed=0.05, speed=0.002), Ctrl+Shift+F11 slower and
   Ctrl+Shift+F12 faster, or VMSPEED.COM (INT 2Fh AX=5653h; BX = permille,
   0 to ask, AX = permille back; with CX = 'HP', BX and AX in hundredths of
   a percent; with CX = 'TP', EBX and EAX in thousandths).
   Below 0.01% a slice that thin is all switching overhead, so the guest
   gets a 0.01% slice only every Nth tick and none in between (0.002%:
   one tick in 5). */
static const u32 speed_steps[] = { 1, 2, 5, 10, 20, 30, 50, 70, 100, 150, 200, 300, 500, 700,
                                   1000, 1500, 2000, 3000, 5000, 7000, 10000, 15000, 20000,
                                   30000, 50000, 70000 };   /* thousandths of a percent; then full */
#define N_SPEED (sizeof speed_steps / sizeof speed_steps[0])
#define SPEED_FULL 100000u
#define SPEED_SLICE 10u                      /* below this, skip ticks instead of thinning the slice */
static u32 speed_m = SPEED_FULL;             /* thousandths of a percent */

/* ---- the speed as a PC of its time ----
   How often a second each ran the loop in speed_measure (thousands), from
   the makers' cycle counts: 8088 ~60 clocks, 286 21, 386 19, 486 7, Pentium
   4, Pentium II and III about 2. The loop is run here at boot, so a percent
   can be said as the PC it comes close to. Only a guide: a real program's
   mix of code, its memory and its video card make it more or less. */
static const struct { const char *id, *alias, *name; u32 k; } pcs[] = {
    { "XT",    "8088",    "IBM PC/XT (4.77 MHz)", 80 },
    { "AT",    "286-8",   "IBM AT (8 MHz 286)",   380 },
    { "286",   "286-12",  "286 at 12 MHz",        570 },
    { "386SX", "386SX-16","386SX-16",             840 },
    { "386",   "386DX",   "386DX-33",             1740 },
    { "486",   "486DX",   "486DX-33",             4710 },
    { "DX2",   "486DX2",  "486DX2-66",            9430 },
    { "DX4",   "486DX4",  "486DX4-100",           14300 },
    { "P90",   "PENTIUM", "Pentium 90",           22500 },
    { "P133",  "P5-133",  "Pentium 133",          33300 },
    { "P200",  "MMX",     "Pentium 200",          50000 },
    { "PII",   "P2",      "Pentium II 300",       150000 },
    { "PIII",  "P3",      "Pentium III 1000",     500000 },
};
#define N_PCS (sizeof pcs / sizeof pcs[0])
static u32 full_k;                           /* this PC at full speed; 0: not measured (no TSC) */

static void speed_measure(void)              /* at boot, ~5 ms */
{
    static volatile u32 a = 1, b;
    u32 khz = tsc_khz(), fl;
    if (!khz) return;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(fl) :: "memory");
    for (int s = 0; s < 5; s++) {            /* the best of five: an SMI, a clock still going up */
        u64 t0 = tsc_read(), t;
        u32 n = 0;
        do {
            u32 c = 1000, d = 0, v;
            __asm__ volatile("1: movl %3,%2; addl %2,%1; movl %1,%4; decl %0; jnz 1b"
                             : "+r"(c), "+r"(d), "=&r"(v) : "m"(a), "m"(b) : "memory", "cc");
            n++;
            t = tsc_read() - t0;
        } while (t < khz);                   /* 1 ms */
        u32 k = (u32)((u64)n * 1000 * khz / t);
        if (k > full_k) full_k = k;
    }
    if (fl & EFL_IF) sti();
}

static u32 pc_speed(unsigned i)              /* thousandths of a percent of this PC */
{
    u64 m = ((u64)pcs[i].k * SPEED_FULL + full_k / 2) / full_k;
    return m < 1 ? 1 : m > SPEED_FULL ? SPEED_FULL : (u32)m;
}

/* " 0.2% ..." is about which PC, into s ("" when it can't be said). */
static void pc_like(u32 m, char *s, int max)
{
    s[0] = 0;
    if (!full_k) return;
    u32 k = (u32)((u64)full_k * m / SPEED_FULL);
    if (k > pcs[N_PCS - 1].k / 2 * 3) { snprintf(s, max, "faster than a %s", pcs[N_PCS - 1].name); return; }
    if (k < pcs[0].k / 2) { snprintf(s, max, "slower than an %s", pcs[0].name); return; }
    unsigned i = 0;                          /* the nearest by ratio */
    while (i + 1 < N_PCS && (u64)k * k > (u64)pcs[i].k * pcs[i + 1].k) i++;
    snprintf(s, max, "about a%s %s", pcs[i].name[0] == 'I' ? "n" : "", pcs[i].name);
}

static int word_is(const char *w, int n, const char *name)
{
    for (int i = 0; i < n; i++) if ((w[i] >= 'a' && w[i] <= 'z' ? w[i] - 32 : w[i]) != name[i] || !name[i]) return 0;
    return !name[n];
}

/* A speed in words or numbers: 386, DX2, FULL, or a percent (2, 0.05, 5%).
   Thousandths of a percent; 0: not one. */
static u32 speed_parse(const char *w, int n)
{
    if (word_is(w, n, "FULL") || word_is(w, n, "MAX")) return SPEED_FULL;
    if (full_k)
        for (unsigned i = 0; i < N_PCS; i++) if (word_is(w, n, pcs[i].id) || word_is(w, n, pcs[i].alias)) return pc_speed(i);
    u32 v = 0, frac = 0, scale = 100;
    int i = 0;
    for (; i < n && w[i] >= '0' && w[i] <= '9'; i++) if (v < 1000) v = v * 10 + (u32)(w[i] - '0');
    if (i < n && w[i] == '.') for (i++; i < n && w[i] >= '0' && w[i] <= '9'; i++, scale /= 10) frac += (u32)(w[i] - '0') * scale;
    if (i < n && w[i] == '%') i++;
    if (i < n || v > 100) return 0;
    v = v * 1000 + frac;
    return v > SPEED_FULL ? SPEED_FULL : v;
}

static int percent_str(u32 m, char *s, int max)     /* 5, 0.2, 0.039: no zeros at the end */
{
    int n = snprintf(s, max, "%u.%u%u%u", m / 1000, m / 100 % 10, m / 10 % 10, m % 10);
    while (s[n - 1] == '0') s[--n] = 0;
    if (s[n - 1] == '.') s[--n] = 0;
    return n;
}

static void speed_set(u32 m, const char *why)
{
    if (m < 1) m = 1;
    if (m > SPEED_FULL) m = SPEED_FULL;
    speed_m = m;
    char pct[12], like[48], msg[80];
    percent_str(m, pct, sizeof pct);
    pc_like(m, like, sizeof like);
    if (m >= SPEED_FULL) { snprintf(msg, sizeof msg, "Full speed"); like[0] = 0; }
    else snprintf(msg, sizeof msg, "Speed %s%%%s%s", pct, like[0] ? ": " : "", like);
    kprintf("speed: %s%% of full%s%s (%s)\n", pct, like[0] ? ", " : "", like, why);
    video_osd(msg);
}

/* INT 2Fh AX=5653h: v = speed to set (0: just ask); returns the current.
   unit 0: permille, 1: hundredths of a percent ('HP'), 2: thousandths ('TP'). */
u32 speed_api(u32 v, int unit)
{
    static const u32 mul[3] = { 100, 10, 1 };
    if (unit < 0 || unit > 2) unit = 0;
    if (v) speed_set(v * mul[unit], "VMSPEED");
    u32 r = speed_m / mul[unit];
    return r ? r : 1;
}

/* VMSPEED.COM (INT 2Fh AX=5653h, CX = 'PC'): its command line, cmd, done;
   what to print into out. 1: not understood (out says what is). */
int speed_text(const char *cmd, char *out, int max)
{
    char pct[12], like[48];
    int n = 0;
    while (*cmd == ' ' || *cmd == 9) cmd++;
    while (cmd[n] > ' ') n++;
    if (n) {
        u32 m = speed_parse(cmd, n);
        if (!m) {
            int o = snprintf(out, max, "VMSPEED [speed]   how fast DOS runs, for games that run too fast:\r\n"
                                       "  FULL   this PC as it is\r\n  5      percent of that (down to 0.001)\r\n");
            if (!full_k) return 1;
            o += snprintf(out + o, max - o, "or about as fast as one of these (on this PC, percent):\r\n");
            for (unsigned i = N_PCS; i-- && o < max - 1; ) {
                percent_str(pc_speed(i), pct, sizeof pct);
                o += snprintf(out + o, max - o, "  %s%s%s", pcs[i].id, &"       "[strlen(pcs[i].id)], pcs[i].name);
                for (int k = (int)strlen(pcs[i].name); k < 24 && o < max - 1; k++) out[o++] = ' ';
                o += snprintf(out + o, max - o, "%s%%\r\n", pct);
            }
            return 1;
        }
        speed_set(m, "VMSPEED");
    }
    percent_str(speed_m, pct, sizeof pct);
    pc_like(speed_m, like, sizeof like);
    if (speed_m >= SPEED_FULL) snprintf(out, max, "DOS runs at full speed. Too fast? VMSPEED 386, for one (VMSPEED /? lists more).\r\n");
    else snprintf(out, max, "DOS runs at %s%% of this PC's speed%s%s.\r\n"
                            "Ctrl+Shift+F11 slower, +F12 faster; VMSPEED FULL: full speed again.\r\n",
                  pct, like[0] ? ", " : "", like);
    return 0;
}

void speed_init(void)
{
    speed_measure();
    char *p = strstr(cmdline, "speed=");
    if (!p) return;
    int n = 0;
    for (p += 6; p[n] > ' '; ) n++;
    u32 m = speed_parse(p, n);
    if (m) speed_set(m, "command line");
    else kprintf("speed: speed= isn't a percent or a PC vmdos knows (VMSPEED /? lists them)\n");
}

static void speed_step(int dir)
{
    unsigned i = 0;
    if (speed_m >= SPEED_FULL) i = N_SPEED;                      /* full: one past the table */
    else while (i < N_SPEED - 1 && speed_steps[i] < speed_m) i++; /* nearest step at or above */
    if (dir > 0) {
        if (i < N_SPEED && speed_steps[i] == speed_m) i++;
    } else if (i > 0) i--;
    speed_set(i >= N_SPEED ? SPEED_FULL : speed_steps[i], dir > 0 ? "faster" : "slower");
}

/* The TSC, for waits finer than the PIT's 0.84 us: at 0.1% the guest's
   share of a tick is under a microsecond, at 0.01% a tenth of one. Measured against the PIT the
   first time it's needed; without one (a 386 or 486), the PIT. */
static int tsc_state;                        /* 0: not yet measured, 1: tsc_per_k set, -1: none */
static u32 tsc_per_k;                        /* TSC counts per 1024 PIT clocks */

static u64 rdtsc64(void)
{
    u32 lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (u64)hi << 32 | lo;
}

/* nap on the command line: speed_throttle's wait asleep, where the TSC goes
   on at one rate, halted or not (CPUID 80000007h). Less heat; the slices
   are as exact as the CPU's waking up is, so it has to be asked for (in
   QEMU, where a wake-up can take long, they come out uneven). */
static int nap_ok(void)
{
    static int ok = -1;
    if (ok >= 0) return ok;
    ok = 0;
    if (!has_cpuid() || !strstr(cmdline, " nap")) return 0;
    u32 a = 0x80000000u, b, c, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    if (a < 0x80000007u) return 0;
    a = 0x80000007u;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    int steady = d >> 8 & 1;
    a = 1;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    ok = steady || c >> 31;
    return ok;
}

static void tsc_measure(void)                /* interrupts off, just after a tick */
{
    u32 a, b;
    tsc_state = -1;
    __asm__ volatile("pushfl; pop %0; mov %0,%1; xor $0x200000,%0; push %0; popfl; pushfl; pop %0; push %1; popfl"
                     : "=&r"(a), "=&r"(b));
    if (!((a ^ b) & 0x200000)) return;       /* no CPUID */
    u32 eax = 1, ebx, ecx, edx;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if (!(edx & (1u << 4))) return;          /* no TSC */
    u64 t0 = rdtsc64(), t1;
    u32 p0 = pit_clock(), p1;
    do { t1 = rdtsc64(); p1 = pit_clock(); } while (p1 - p0 < 600);   /* half a tick: one wrap at most */
    u32 d = (u32)(t1 - t0), n = p1 - p0;   /* no 64-bit division here: no libgcc */
    tsc_per_k = d / n * 1024 + d % n * 1024 / n;
    tsc_state = tsc_per_k ? 1 : -1;
    kprintf("speed: TSC %u kHz\n", (u32)((u64)tsc_per_k * (PIT_HZ / 1000) >> 10));
}

/* tsc_per_k from one half-tick measurement can be off by a percent, and
   over a whole tick that error is the guest's: ~10 us a millisecond, a
   floor of ~1% that no lower setting gets under. So it's refined as the
   throttle runs, over ~110 ms between two (TSC, PIT) readings: a PIT
   clock's error in 131072 of them. A TSC that changes speed is followed. */
static u64 cal_tsc;
static u32 cal_pit;
static int cal_set;

static void tsc_refine(u64 t, u32 p)
{
    if (!cal_set) { cal_tsc = t; cal_pit = p; cal_set = 1; return; }
    u32 n = p - cal_pit;
    if (n < 131072) return;
    u64 d64 = t - cal_tsc;
    cal_tsc = t; cal_pit = p;
    if (n > 4 * 131072 || d64 >> 32) return;   /* a long gap (full speed meanwhile): start over */
    u32 d = (u32)d64;                          /* no 64-bit division: no libgcc */
    u32 k = d / n * 1024 + d % n * 1024 / n;
    if (k) tsc_per_k = k;
}

/* Called at the very end of a timer tick that interrupted the guest. The
   guest gets its share of every 1 ms tick, at the end of it: the monitor
   waits (interrupts on, so keyboard and sound go on) until that share
   before the next tick, then lets it run until the tick takes it back.
   So even at 0.01% it runs a little every millisecond, not in bursts:
   a millisecond of a modern CPU is seconds of an 8088's work. Below
   0.01% the monitor keeps the CPU through whole ticks (they come in
   during the wait and do their work as usual) and gives the guest a
   0.01% slice only at the end of every Nth: whatever the guest gets
   beyond its slice each time is divided by N too. */
void speed_throttle(void)
{
    if (speed_m >= SPEED_FULL) return;
    if (!tsc_state) tsc_measure();
    u32 share = speed_m;                     /* the slice, thousandths of a percent */
    if (speed_m < SPEED_SLICE) {
        u32 every = (SPEED_SLICE + speed_m / 2) / speed_m;
        share = SPEED_SLICE;
        if (every > 1) {                     /* sit out every - 1 whole ticks */
            u32 until = ticks + every - 1;
            sti();
            while ((int32_t)(ticks - until) < 0) { idle_wait(); sti(); }   /* halted, not in a loop: less heat */
            __asm__ volatile("cli");
        }
    }
    u32 next = (ticks + 1) * PIT_PER_TICK;   /* the next tick, on pit_clock's scale */
    u64 t0 = tsc_state > 0 ? rdtsc64() : 0;
    u32 now = pit_clock();
    if (tsc_state > 0) tsc_refine(t0, now);
    int32_t left = (int32_t)(next - now);    /* PIT clocks to the next tick */
    if (left > (int32_t)PIT_PER_TICK) return;
    /* The tick's own work ran past the next tick (USB, video, a disk): don't
       hand the guest the whole of the following one, throttle against it
       instead (the pending tick comes in during the wait). Twice at most. */
    int late = 0;
    while (left <= 0 && late < 2) { left += PIT_PER_TICK; next += PIT_PER_TICK; late++; }
    if (left <= 0) return;
    sti();
    if (tsc_state > 0) {
        u32 tick = (u32)((u64)tsc_per_k * PIT_PER_TICK >> 10);
        u32 run = tick / 1000 * share / 100;     /* the guest's share, in TSC counts (no 64-bit division: no libgcc) */
        u32 gap = (u32)((u64)(u32)left * tsc_per_k >> 10);
        u64 end = t0 + gap - (run < gap ? run : gap);
        /* nap: most of it asleep (a slowed-down game keeps the CPU as busy, and
           hot, as one at full speed), the last 20 us or so in the loop, so the
           slice starts on time. Not while the guest's PIT needs the APIC timer. */
        if (nap_ok() && reload_of(&pit[0]) >= PIT_PER_TICK) {
            u64 now2 = rdtsc64();
            if (now2 < end) fast_timer_nap((u32)((end - now2) * 1024 / tsc_per_k));
        }
        while (rdtsc64() < end) __asm__ volatile("pause");
    } else {
        u32 target = next - PIT_PER_TICK * share / SPEED_FULL;
        while ((int32_t)(pit_clock() - target) < 0) __asm__ volatile("pause");
    }
    __asm__ volatile("cli");
}

/* Real keyboard bytes (PS/2 IRQ and USB): Ctrl+Shift+F11/F12/F2 stay here. */
/* For the "vmdos stopped" screen: the next queued keyboard byte, or -1. */
int vkbd_take(void)
{
    if (kq_head == kq_tail) return -1;
    u8 v = kq[kq_head];
    kq_head = (kq_head + 1) % sizeof kq;
    return v;
}

static int ctrl, alt, lshift, rshift, e0;               /* the real keyboard's modifiers */

/* After the log viewer had the keyboard: no modifier is down any more,
   for us or the guest (it saw them go down, not up). */
/* The modifiers the guest has seen go down (bit 0 Ctrl, 1 left Shift,
   2 right Shift, 3 Alt). Taken when the Ctrl+Shift+F10 log opens: the
   releases come while the log has the keyboard (and a USB keyboard's go
   through here then too, clearing these), so afterwards the guest is
   given the releases of what was down when it lost the keyboard. */
int vkbd_mods(void) { return (ctrl ? 1 : 0) | (lshift ? 2 : 0) | (rshift ? 4 : 0) | (alt ? 8 : 0); }
void vkbd_release_mods(int m)
{
    if (m & 1) kq_put(0x9D);
    if (m & 2) kq_put(0xAA);
    if (m & 4) kq_put(0xB6);
    if (m & 8) kq_put(0xB8);
    ctrl = alt = lshift = rshift = e0 = 0;
}

void vkbd_inject(u8 sc) { kq_put(sc); }       /* hv.c: keys typed for the guest */
int vkbd_free(void) { return (int)((kq_head + sizeof kq - kq_tail - 1) % sizeof kq); }   /* room in the key queue */

void vkbd_real_scancode(u8 sc)
{
    u8 k = sc & 0x7F;
    int up = sc & 0x80;
    /* An E0 prefix waits for its key: if vmdos keeps the key (Ctrl+Shift+PgUp
       for the scrollback, the selection's arrows), the prefix goes too. Passed
       on alone, DOS's BIOS took the next byte (often Shift's or Ctrl's
       release) as an extended key: Shift or Ctrl stayed down for DOS. */
    static int e0_held;
    if (sc == 0xE0) { e0 = 1; e0_held = 1; return; }
    int had_e0 = e0_held;
    e0_held = 0;
    if (k == 0x1D) ctrl = !up;
    else if (k == 0x38) alt = !up;
    else if (k == 0x2A && !e0) lshift = !up;                   /* E0 2A: a fake shift around gray keys */
    else if (k == 0x36 && !e0) rshift = !up;
    e0 = 0;
    if (hv_active && ctrl && alt && k == 0x4F) {               /* Ctrl+Alt+End: leave VMHV (hv.c) */
        if (!up) hv_hotkey();
        return;
    }
    int hot = ctrl && (lshift || rshift);                     /* Ctrl+Shift: games rarely use it with F-keys */
    if (hot && k == 0x40) {                                   /* Ctrl+Shift+F6: the media console (media.c) */
        if (!up) {
            int was = media_on();
            media_toggle();
            if (!was && media_on()) {                         /* it has the keyboard now: the guest's modifiers up */
                if (ctrl) kq_put(0x9D);
                if (lshift) kq_put(0xAA);
                if (rshift) kq_put(0xB6);
                if (alt) kq_put(0xB8);
            }
        }
        return;
    }
    if (hot && !alt && k == 0x53) {                           /* Ctrl+Shift+Del: soft restart (bios.c); Ctrl+Alt+Del stays the guest's */
        void soft_boot_hotkey(void);
        if (!up) soft_boot_hotkey();
        return;
    }
    if (media_on()) {                                         /* every other key is the console's while it's open */
        if (sc != 0xE0) media_key(k, up, lshift || rshift, ctrl);
        return;
    }
    if (hot && (k == 0x57 || k == 0x58)) {
        if (!up) speed_step(k == 0x58 ? 1 : -1);
        return;
    }
    if (hot && k == 0x44) {                                   /* Ctrl+Shift+F10: the log, over the game */
        if (!up) log_view_req = 1;
        return;
    }
    if (hot && video_log_on() && k == 0x1F) {                /* Ctrl+Shift+S: the log into C:\VMDOS\VMDOS.LOG */
        extern volatile int log_save_req;
        if (!up) log_save_req = 1;
        return;
    }
    if (hot && video_log_on() && (k == 0x48 || k == 0x50 || k == 0x49 || k == 0x51 || k == 0x47 || k == 0x4F)) {
        if (!up) {                                            /* Ctrl+Shift+arrows/PgUp/PgDn/Home/End: scroll it */
            int video_log_page(void);
            int pg = video_log_page();
            video_log_scroll(k == 0x48 ? 1 : k == 0x50 ? -1 : k == 0x49 ? pg : k == 0x51 ? -pg : k == 0x47 ? 100000 : -100000);
        }
        return;
    }
    {
        int video_selecting(void), video_scrollback_key(int delta);
        void video_select_start(void), video_select_key(int k, int up, int shift, int ctrl);
        int modkey = k == 0x1D || k == 0x38 || k == 0x2A || k == 0x36 || sc == 0xE0;
        if (hot && k == 0x2E && !video_log_on() && (video_selecting() || video_scrollback_key(0))) {
            if (!up) video_select_start();                    /* Ctrl+Shift+C: select (again: copy) */
            return;
        }
        if (hot && k == 0x2F && !video_log_on()) {            /* Ctrl+Shift+V: type the clipboard */
            if (!up && clip_paste()) return;
            if (up && clip_size()) return;
        }
        if (video_selecting() && !modkey) {                   /* selecting: the keys are the selection's */
            video_select_key(k, up, lshift || rshift, ctrl);
            return;
        }
    }
    if (hot && !video_log_on() && (k == 0x48 || k == 0x50 || k == 0x49 || k == 0x51 || k == 0x47 || k == 0x4F)) {
        int video_scrollback_key(int delta), video_text_page(void);   /* Ctrl+Shift+PgUp etc.: the DOS screen's scrollback (video.c) */
        if (video_scrollback_key(0)) {
            if (!up) video_scrollback_key(k == 0x48 ? 1 : k == 0x50 ? -1 : k == 0x49 ? video_text_page() : k == 0x51 ? -video_text_page() : k == 0x47 ? 100000 : -100000);
            return;
        }
    }
    if (hot && k >= 0x3D && k <= 0x3F) {                     /* Ctrl+Shift+F3/F4: volume down/up, F5: mute */
        void sound_volume_key(int k);
        if (!up) sound_volume_key(k == 0x3D ? -1 : k == 0x3E ? 1 : 0);
        return;
    }
    if (hot && k == 0x41) {                                   /* Ctrl+Shift+F7: color filters off, vivid, vivid+deband, deband (video.c) */
        extern volatile int color_toggle_req;
        if (!up) color_toggle_req = 1;
        return;
    }
    if (hot && k == 0x42) {                                   /* Ctrl+Shift+F8: sharp, smooth, xBRZ, widescreen, no scaling (video.c) */
        extern volatile int smooth_toggle_req;
        if (!up) smooth_toggle_req = 1;
        return;
    }
    if (((alt && !ctrl) || hot) && k == 0x1C) {               /* Alt+Enter or Ctrl+Shift+Enter, DOS in a window: the whole screen and back (video.c) */
        int video_window_key(int hot);
        static int took;
        if (!up && took) return;                              /* (repeats) */
        if (!up && video_window_key(hot != 0)) { took = 1; return; }
        if (up && took) { took = 0; return; }
    }
    if (hot && k == 0x3B) {                                   /* Ctrl+Shift+F1: DOS in a window: the mouse out of a game, or back (video.c) */
        int video_window_free(void);
        static int took;
        if (!up && video_window_free()) { took = 1; return; }
        if (up && took) { took = 0; return; }
    }
    if (hot && k == 0x43) {                                   /* Ctrl+Shift+F9: screenshot (video.c) */
        extern volatile int shot_req;
        if (!up) shot_req = 1;
        return;
    }
    if (hot && k == 0x3C) {                                   /* Ctrl+Shift+F2: next sound output */
        void sound_next_output(void);
        if (!up) sound_next_output();
        return;
    }
    if (!up && k != 0x1D && k != 0x38 && k != 0x2A && k != 0x36) {
        void video_scrollback_live(void);                 /* a key for DOS: back to the live screen */
        video_scrollback_live();
        clip_paste_stop();                                /* and a paste stops */
    }
    if (had_e0) kq_put(0xE0);
    kq_put(sc);
}

void vkbd_refill(void)
{
    if (kbd_full && kbd_aux && ticks - aux_since > 250) {    /* nobody reads the mouse: don't block the keyboard */
        /* Its request goes too (else the next byte, maybe a key, is taken
           as this one's), and the rest of its packet: a byte short, every
           packet after it would be read a byte out of step (the pointer
           wandering, buttons pressed by movement bits). */
        kbd_full = 0;
        ps.irr &= ~(1 << 4);
        vaux_drops++;
        while (mq_head != mq_tail && mq_cont[mq_head]) mq_head = (mq_head + 1) % sizeof mq;
        MLOG("mouse: a byte nobody read in 250 ms dropped, with the rest of its packet\n");
    }
    if (kbd_full) return;
    if (aux_moved && mq_head == mq_tail && !(ccb & 0x20)) aux_packet();
    /* A real PS/2 mouse sends a byte about every millisecond (11 bits at
       10-16 kHz). Handed over the moment the last one is acknowledged, the
       next byte's IRQ 12 hit LSL7's handler right at its STI before IRETD,
       every byte: handlers nested until "DPMI: nesting too deep", and the
       sound stuttered meanwhile.
       Nor while IRQ 1 is in service: a keyboard handler that keeps some
       keys for itself and chains the rest to the BIOS reads port 60h a
       second time when it chains (Westwood's, in Command & Conquer and Red
       Alert, passes Shift/Ctrl/Alt and every E0 prefix on). A mouse byte
       put there in between was read by the BIOS as a scan code: garbage
       keys until "keyboard buffer full", Caps/Num Lock and Ctrl flipped in
       the BDA under the game, and that mouse packet a byte short. On a PC
       the 8042 has no time to do that; the IRQ 12 couldn't be taken before
       the keyboard's EOI anyway. */
    static u32 aux_last;
    if (mq_head != mq_tail && !vpic_in_service(12) && !vpic_in_service(1) && (u32)(pit_clock() - aux_last) >= 1193) {
        aux_last = pit_clock();
        kbd_obuf = mq[mq_head];
        mq_head = (mq_head + 1) % sizeof mq;
        kbd_full = 1; kbd_aux = 1;
        aux_since = ticks;
        MLOG("mouse: byte %02x to the 8042, %s (ccb %02x, slave mask %02x)\n", kbd_obuf, ccb & 2 ? "IRQ 12" : "no IRQ (ccb bit 1 off)", ccb, ps.imr);
        if (ccb & 2) vpic_raise(12);
        return;
    }
    if (kq_head == kq_tail || vpic_in_service(1)) return;
    kbd_obuf = kq[kq_head];
    kq_head = (kq_head + 1) % sizeof kq;
    kbd_full = 1; kbd_aux = 0;
    vpic_raise(1);
}

int vkbd_read_data(void)
{
    /* reading the byte takes back its interrupt request, as the 8042's
       line drops (a program polling with IRQs masked doesn't see it twice) */
    if (kbd_full) { if (kbd_aux) ps.irr &= ~(1 << 4); else pm.irr &= ~(1 << 1); }
    kbd_full = 0;
    return kbd_obuf;
}

static void kbd_command(u8 v)
{
    switch (v) {
    case 0xD1: case 0x60: case 0xD3: case 0xD4: kbd_cmd = v; break;
    case 0xDD: guest_a20(0); break;
    case 0xDF: guest_a20(1); break;
    case 0x20: kbd_obuf = ccb; kbd_full = 1; kbd_aux = 0; break;
    case 0xA7: ccb |= 0x20; MLOG("mouse: 8042 A7h: mouse port off\n"); break;   /* mouse port off */
    case 0xA8: ccb &= ~0x20; break;                 /* mouse port on */
    case 0xA9: kbd_obuf = 0x00; kbd_full = 1; kbd_aux = 0; break;   /* mouse port test: OK */
    case 0xD0: kbd_obuf = 0x01 | (a20_on ? 2 : 0); kbd_full = 1; kbd_aux = 0; break;
    case 0xAA: kbd_obuf = 0x55; kbd_full = 1; kbd_aux = 0; break;
    case 0xAB: kbd_obuf = 0x00; kbd_full = 1; kbd_aux = 0; break;
    case 0xFE: reboot();
    }
}

static void kbd_data(u8 v)
{
    if (kbd_cmd == 0xD1) { guest_a20((v & 2) != 0); kbd_cmd = 0; return; }
    if (kbd_cmd == 0x60) { if (v != ccb) MLOG("mouse: 8042 command byte %02x -> %02x\n", ccb, v); ccb = v; kbd_cmd = 0; return; }
    if (kbd_cmd == 0xD4) { kbd_cmd = 0; aux_data(v); return; }     /* to the mouse */
    if (kbd_cmd == 0xD3) { kbd_cmd = 0; mq_put(v); return; }       /* as if from the mouse */
    if (v == 0xEE) kq_put(0xEE);
    else if (v == 0xFF) { kq_put(0xFA); kq_put(0xAA); }
    else if (v == 0xF2) { kq_put(0xFA); kq_put(0xAB); kq_put(0x41); }
    else kq_put(0xFA);
}

/* ---------------- dispatch ---------------- */
static u8 cmos_index;

static u8 in8(u16 port)
{
    switch (port) {
    case 0x20: case 0x21: return pic_in(&pm, port & 1);
    case 0xA0: case 0xA1: return pic_in(&ps, port & 1);
    case 0x40: case 0x41: case 0x42: return pit_read(port - 0x40);
    case 0x43: return 0xFF;
    case 0x60: {
        int aux = kbd_full && kbd_aux;
        u8 b = (u8)vkbd_read_data();
        if (aux) {
            u16 cs = 0; u32 eip = 0;
            int pm = hv_guest_pm(&cs, &eip);
            MLOG("mouse: guest reads the mouse byte %02x from port 60h (%s %04x:%08x)\n", b, pm ? "protected mode" : "real/v86", cs, eip);
        }
        return b; }
    case 0x61: {
        u8 v = port61 & 0x0F;
        if ((pit_clock() / 18) & 1) v |= 0x10;
        if (pit_out2()) v |= 0x20;
        return v; }
    case 0x64: return (kbd_full ? 1 : 0) | (kbd_full && kbd_aux ? 0x20 : 0) | 0x14;
    case 0x70: return cmos_index;
    case 0x71: {
        u32 kb = hv_ext_kb();                       /* VMHV: the VM's extended memory, not the PC's */
        u8 ix = cmos_index & 0x7F;
        u32 k16 = kb > 0xFFFF ? 0xFFFF : kb, b64 = kb > 15360 ? (kb - 15360) / 64 : 0;   /* KB above 1 MB; 64 KB blocks above 16 MB */
        if (kb && (ix == 0x17 || ix == 0x30)) return (u8)k16;
        if (kb && (ix == 0x18 || ix == 0x31)) return (u8)(k16 >> 8);
        if (kb && ix == 0x34) return (u8)b64;
        if (kb && ix == 0x35) return (u8)(b64 >> 8);
        outb(0x70, ix); return inb(0x71); }
    case 0x92: return a20_on ? 2 : 0;
    case 0x200: case 0x201: case 0x202: case 0x203:      /* game port (joy.c): 200h-207h, as cards decode it */
    case 0x204: case 0x205: case 0x206: case 0x207: joy_log_port(port); return joy_port_in();
    }
    u8 v;
    if (serial_port(port, 0, &v)) return v;             /* serial=dos: the real UART (serial.c) */
    if (sound_port(port, 0, &v)) return v;
    if (port >= 0x3B0 && port <= 0x3DF) return (u8)video_port_in(port);
    dbg(2, "guest in  %04x\n", port);
    return 0xFF;
}

static void out8(u16 port, u8 v)
{
    switch (port) {
    case 0x20: case 0x21: pic_out(&pm, port & 1, v); return;
    case 0xA0: case 0xA1: pic_out(&ps, port & 1, v); return;
    case 0x40: case 0x41: case 0x42: pit_write(port - 0x40, v); return;
    case 0x43: pit_control(v); return;
    case 0x60: kbd_data(v); return;
    case 0x61: {
        u32 now = pit_clock();
        if ((v & 1) && !(port61 & 1)) { pit[2].start = now; if (pit[2].mode == 1) pit[2].wait = 0; }   /* the gate's rising edge */
        u8 old = port61;
        port61 = v;
        if ((old ^ v) & 3) { spk_event(now); if (spk_real_on) real61(v); }
        return; }
    case 0x64: kbd_command(v); return;
    case 0x70: cmos_index = v; return;
    case 0x71: return;                          /* the real CMOS stays untouched */
    case 0x92: guest_a20((v & 2) != 0); return;
    case 0x80: case 0xED: return;               /* POST / delay ports */
    case 0x200: case 0x201: case 0x202: case 0x203:
    case 0x204: case 0x205: case 0x206: case 0x207: joy_log_port(port); joy_port_out(); return;
    }
    if (serial_port(port, 1, &v)) return;
    if (sound_port(port, 1, &v)) return;
    if (port >= 0x3B0 && port <= 0x3DF) { video_port_out(port, v); return; }
    dbg(2, "guest out %04x <- %02x\n", port, v);
}

u32 perf_ports[1024];

u32 port_in(u16 port, int size)
{
    u32 v = 0;
    if (perf_on) perf_ports[port & 1023]++;
    if (vpci_port(port, size, 0, &v)) return v;           /* PCI configuration, the Voodoo 3's I/O (vpci.c) */
    if (ne2k_port(port, size, 0, &v)) return v;
    if (ide_port(port, size, 0, &v)) return v;            /* the guest's IDE channel with C:'s disk (ide.c) */
    if (atapi_port(port, size, 0, &v)) return v;          /* the guest's IDE channel with CD drives (atapi.c) */
    for (int i = 0; i < size; i++) v |= (u32)in8(port + i) << (8 * i);
    return v;
}

void port_out(u16 port, u32 val, int size)
{
    if (perf_on) perf_ports[port & 1023]++;
    if (vpci_port(port, size, 1, &val)) return;
    if (ne2k_port(port, size, 1, &val)) return;
    if (ide_port(port, size, 1, &val)) return;
    if (atapi_port(port, size, 1, &val)) return;
    for (int i = 0; i < size; i++) out8(port + i, val >> (8 * i));
}

void vdev_init(void)
{
    for (int i = 0; i < 3; i++) { pit[i].access = 3; pit[i].mode = 3; pit[i].start = pit_clock(); }
    pit[0].mode = 3;
    next_irq0 = pit_clock() + 65536;
}

/* progend.c: a program ended from outside. The IRQ masks as they were
   before it, no interrupt in service, the timer at 18.2 Hz, the speaker off. */
u16 vpic_masks(void) { return (u16)(pm.imr | ps.imr << 8); }
int vpic_idle(void) { return !pm.isr && !ps.isr; }
void vdev_prog_ended(u16 masks)
{
    vpic_reset();
    pm.imr = (u8)masks; ps.imr = (u8)(masks >> 8);
    port_out(0x43, 0x36, 1); port_out(0x40, 0, 1); port_out(0x40, 0, 1);
    port_out(0x61, port_in(0x61, 1) & 0xFC, 1);
}

void vpic_debug(char *buf, int n)
{
    snprintf(buf, n, "PIC irr %02x/%02x isr %02x/%02x imr %02x/%02x", pm.irr, ps.irr, pm.isr, ps.isr, pm.imr, ps.imr);
}
