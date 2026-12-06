/* The PC game port (201h) and INT 15h AH=84h, for USB gamepads (usb.cpp).
   Up to two pads: the first is joystick A, the second joystick B. With
   only one, its buttons 3 and 4 are B's buttons (as 4-button sticks do).

   Port 201h: writing starts the four one-shots; bits 0-3 (A X, A Y, B X,
   B Y) read 1 until a time that grows with the axis position, then 0;
   bits 4-7 are the buttons, 0 = pressed. A stick that isn't there never
   times out (its bits stay 1), so games see it's missing. Timing is by
   the PIT clock, as the guest's own timers.

   A joystick can instead be a Gravis GamePad Pro in GrIP mode (gravis=A,
   gravis=AB on the command line, VMJOY's G): all ten buttons reach DOS,
   digitally. The pad sends a 24-bit packet over and over on its two button
   lines (A: bits 4, 5; B: bits 6, 7): the first is a clock, the second the
   data, read when the clock falls (as Gravis's GrIP drivers, ZSNES and
   Linux's grip.c do). The stream moves on with each read of the port,
   not with time: readers look for the clock's edges read by read (ZSNES
   gives up after 255 reads without a change), and a trapped IN can be
   slow (more so with vmdos itself in a virtual machine), so a timed
   stream would go by between reads and scramble the bits. The packet, bit 0 first (1 = pressed):
     0 Select  1 Start  2 R2  3 blue  4 0  5 L2  6 green  7 yellow  8 red
     9 0  10 L1
     11 R1  12 up  13 down  14 0  15 right  16 left  17 0  18-22 1  23 0
   The face buttons go by where they sit, as ZSNES's GamePad Pro defaults
   have them (SNES A green, B yellow, X blue, Y red): USB buttons 1-4
   (bottom, right, left, top; a DragonRise SNES pad's B A Y X) are yellow,
   green, red, blue; 5-10 are L1 R1 L2 R2 Select Start. (Select first,
   then Start: as ZSNES and GRiP-duino, which reads a real pad, have them;
   Linux's grip.c names the two the other way round.) Its axes aren't
   driven (a digital pad), so the analog stick reads as not there.

   Counted axes (joyaxes=count on the command line, VMJOY AXES=COUNT): an
   axis bit falls after a number of reads of the port that grows with the
   position, not after a time (DOSBox's timed=false). Some games (Need for
   Speed SE) time the one-shots by counting their own loop: here each IN
   is trapped, so the count is the pulse over the cost of a trap, and that
   cost changes with the load (sound, video, USB). Calibrated in a quiet
   menu, the stick then reads as left and up in the race. Counted, the
   game sees the same number for the same position whatever a read costs;
   games that read the port now and then and time it by a clock want the
   timed default. The card answers at 200h-207h, as real ones (they
   decode only the low three address bits). joylog on the command line logs (dmesg) how a game
   reads the port, once a second. */
#include "kernel.h"

static struct pad {
    int on;
    u8 x, y;                              /* 0 left/up, 128 center, 255 right/down */
    u16 btn;                              /* bits 0-9: buttons 1-10 (the port has 1-4) */
    int grip;                             /* a Gravis GamePad Pro in GrIP mode */
} pads[2];
static u32 shot;                          /* pit_clock() of the last write to 201h */
static u64 shot_tsc;                      /* tsc_read() then (with a TSC) */
static u32 tsc_us;                        /* TSC ticks a microsecond, 0: time by the PIT */
static int counted;                       /* axes time out by reads, not time */
static u32 reads;                         /* reads of 201h since that write (counted) */

void joy_set(int pad, int on, int x, int y, int buttons)
{
    if (pad < 0 || pad > 1) return;
    struct pad *p = &pads[pad];
    if (on && !p->on) kprintf("joystick: %c connected\n", 'A' + pad);
    if (!on && p->on) kprintf("joystick: %c gone\n", 'A' + pad);
    p->on = on;
    p->x = (u8)(x < 0 ? 0 : x > 255 ? 255 : x);
    p->y = (u8)(y < 0 ? 0 : y > 255 ? 255 : y);
    p->btn = on ? (u16)(buttons & 0x3FF) : 0;
}

int joy_present(void) { return pads[0].on || pads[1].on; }

void joy_grip(int pad, int on)
{
    if (pad < 0 || pad > 1 || pads[pad].grip == !!on) return;
    pads[pad].grip = !!on;
    kprintf("joystick: %c is %s\n", 'A' + pad, on ? "a Gravis GamePad Pro (GrIP)" : "an analog stick");
}

int joy_grip_mode(int pad) { return pad >= 0 && pad <= 1 && pads[pad].grip; }

/* GrIP: half a bit (the clock high, then low) every GRIP_READS reads. */
#define GRIP_READS 2
static u32 grip_step;                     /* reads of the port so far */
static u32 grip_packet(const struct pad *p)
{
    static const u8 at[10] = { 7, 6, 8, 3, 10, 11, 5, 2, 0, 1 };   /* USB button n+1's bit */
    u32 d = 0x7C0000;                                              /* framing: 0 11111 0 */
    for (int i = 0; i < 10; i++) if (p->btn >> i & 1) d |= 1u << at[i];
    if (p->y < 64) d |= 1u << 12;
    if (p->y > 191) d |= 1u << 13;
    if (p->x > 191) d |= 1u << 15;
    if (p->x < 64) d |= 1u << 16;
    return d;
}
/* Its two lines at step n: bit 0 the clock, bit 1 the data. */
static u8 grip_lines(const struct pad *p, u32 n)
{
    u32 half = n / GRIP_READS;
    u8 clk = !(half & 1);
    u8 dat = (u8)(grip_packet(p) >> (half / 2 % 24) & 1);
    return (u8)(clk | dat << 1);
}

/* An axis' one-shot: about 24 us + up to 1.1 ms (a 100 kOhm stick). */
static u32 shot_us(u8 v) { return 24 + (u32)v * 1100 / 255; }
static u32 shot_len(u8 v) { return shot_us(v) * 1193 / 1000; }   /* in PIT clocks */

/* Timed by the TSC where there is one: reading the PIT is six port
   accesses, each an exit to the host when vmdos itself runs in a VM
   (QEMU: some 20 us a read of 201h in all), and a game that counts its
   loop then sees a center of 30 where a real port gives some 575. */
static void tsc_init(void)
{
    static int done;
    if (done) return;
    done = 1;
    u32 k = tsc_khz();
    tsc_us = k >= 1000 ? k / 1000 : 0;
}

/* An axis' one-shot in reads (counted): a read as a real ISA IN, about a
   microsecond, so the same 24..1124 a game written for a real port counts
   in its loop (a smaller range reads as noise to some: NFS SE). */
static u32 count_len(u8 v) { return 24 + (u32)v * 1100 / 255; }

/* joylog on the command line: once a second while a game uses the
   joystick, how: writes and reads of the port (and which of 200h-207h),
   BIOS calls (INT 15h AH=84h, and the positions they gave), reads per
   write and when stick A's X fell, in reads and in us. */
static int jlog;
static u32 jl_reads, jl_xreads, jl_xtime, jl_last;
static u32 jl_nw, jl_nr, jl_nb, jl_bx, jl_by;
static u8 jl_ports;                       /* bit n: port 200h+n used */
void joy_log(int on) { jlog = !!on; }
static void jl_flush(void)
{
    u32 now = pit_clock();
    if (now - jl_last < PIT_HZ) return;
    jl_last = now;
    if (!jl_nw && !jl_nr && !jl_nb) return;
    kprintf("joystick: %u writes, %u reads (ports %02x), %u BIOS calls (last %u,%u); "
            "%u reads/write, A X fell after %u reads, %u us; x=%u y=%u, %s%s\n",
            jl_nw, jl_nr, jl_ports, jl_nb, jl_bx, jl_by, jl_reads, jl_xreads, jl_xtime * 1000 / 1193,
            pads[0].x, pads[0].y, counted ? "counted" : "timed", tsc_us ? " (TSC)" : " (PIT)");
    jl_nw = jl_nr = jl_nb = 0; jl_ports = 0;
}
void joy_log_port(u16 port) { if (jlog) jl_ports |= (u8)(1 << (port & 7)); }

void joy_counted(int on)
{
    if (counted == !!on) return;
    counted = !!on;
    reads = 0;
    kprintf("joystick: axes %s\n", on ? "counted by reads" : "timed");
}

int joy_counted_mode(void) { return counted; }

/* The four buttons as the port has them (bits 4-7, 1 = pressed here). */
static u8 buttons(void)
{
    u8 b = pads[0].grip ? 0 : pads[0].btn & 3;                  /* A: 1, 2 */
    if (pads[1].on) b |= pads[1].grip ? 0 : (pads[1].btn & 3) << 2;   /* B: the second pad's 1, 2 */
    else if (!pads[0].grip) b |= pads[0].btn & 12;              /* or the first pad's 3, 4 */
    return b;
}

/* The port's bits 4-7 as read: the buttons (0 = pressed), or a GrIP pad's lines. */
static u8 port_buttons(void)
{
    u8 v = (u8)((~buttons() & 15) << 4);
    int any = 0;
    for (int i = 0; i < 2; i++)
        if (pads[i].on && pads[i].grip) {
            v &= (u8)~(3 << (4 + 2 * i));
            v |= (u8)(grip_lines(&pads[i], grip_step) << (4 + 2 * i));
            any = 1;
        }
    if (any) grip_step++;
    return v;
}

/* An analog stick there (one whose axes are timed)? */
static int analog(void)
{
    return (pads[0].on && !pads[0].grip) || (pads[1].on && !pads[1].grip);
}

/* The clock only when an axis is timed: pit_clock is six legacy port
   accesses (a microsecond or two each on a modern PC), and a GrIP reader
   (ZSNES: some 200 reads a frame per pad) has no axes to time. */
u8 joy_port_in(void)
{
    if (!joy_present()) return 0xFF;
    int an = analog();
    u32 e = 0;
    u64 te = 0;
    if (an && (!counted || jlog)) {
        if (tsc_us) { te = tsc_read() - shot_tsc; e = te >> 32 ? 0xFFFFFFFFu : (u32)te / tsc_us * 1193 / 1000; }
        else e = pit_clock() - shot;
    }
    if (an && reads < 0xFFFF) reads++;
    u8 v = port_buttons();
    u8 ax[4] = { pads[0].x, pads[0].y, pads[1].x, pads[1].y };
    for (int i = 0; i < 4; i++) {
        int on = pads[i / 2].on && !pads[i / 2].grip;
        int run = counted ? reads <= count_len(ax[i])
                : tsc_us ? te < (u64)shot_us(ax[i]) * tsc_us : e < shot_len(ax[i]);
        if (!on || run) v |= (u8)(1 << i);                      /* still running (or no stick: forever) */
    }
    if (jlog) {
        if (an && pads[0].on && !pads[0].grip && !(v & 1) && !jl_xreads) { jl_xreads = reads; jl_xtime = e; }
        jl_nr++;
        jl_flush();
    }
    return v;
}

void joy_port_out(void)
{
    tsc_init();
    if (jlog && !analog()) { jl_nw++; jl_flush(); }
    if (!analog()) return;
    if (jlog) { jl_nw++; jl_reads = reads; jl_flush(); jl_xreads = 0; }
    reads = 0;
    if (tsc_us) shot_tsc = tsc_read();
    else shot = pit_clock();
}

/* INT 15h AH=84h: DX=0 buttons in AL bits 4-7 (as the port), DX=1 the
   positions in AX, BX (A) and CX, DX (B), 0-255. CF: no joystick. */
int joy_bios(struct regs *r)
{
    if (!joy_present()) return 0;
    int a = pads[0].on && !pads[0].grip, b = pads[1].on && !pads[1].grip;
    if (DX(r) == 0) AL(r) = port_buttons();
    else if (DX(r) == 1) {
        AX(r) = a ? pads[0].x : 0; BX(r) = a ? pads[0].y : 0;
        CX(r) = b ? pads[1].x : 0; DX(r) = b ? pads[1].y : 0;
        if (jlog) { jl_bx = AX(r); jl_by = BX(r); }
    } else return 0;
    if (jlog) { jl_nb++; jl_flush(); }
    return 1;
}
