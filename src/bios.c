/* Created Oct 20, 2026 Jason Hall */

/* The guest's BIOS: data area, IVT, and the services behind the bios.asm stubs
   (INT 08h/09h/11h-17h/1Ah; INT 10h is in video.c). */
#include "kernel.h"
extern int kdos_on;

extern const u8 bios_bin[], bios_bin_end[];

#define BIOS_SEG 0xF000
#define BIOS_LIN 0xF0000u
#define FONT16_OFF 0xA000
#define FONT8_OFF 0xB000
#define FONT14_OFF 0xD000                   /* 8x14 (EGA 350-line modes): the 8x16 font's rows 1-14 */

static u32 disk_cyls;
#define DISK_HEADS 255
#define DISK_SPT 63

u32 bios_stub_entry(int vec) { return BIOS_LIN + rd16(BIOS_LIN + vec * 2); }
int bios_stub_is_direct(int vec) { return (vec >= 0x10 && vec <= 0x17) || vec == 0x1A || vec == 0x2F || vec == 0x33; }

static void set_cf(struct regs *r, int c) { if (c) r->eflags |= EFL_CF; else r->eflags &= ~EFL_CF; }
static void set_zf(struct regs *r, int z) { if (z) r->eflags |= EFL_ZF; else r->eflags &= ~EFL_ZF; }

/* ---------------- CMOS clock ---------------- */
static u8 cmos(u8 reg) { outb(0x70, reg); return inb(0x71); }
static u8 cmos_bcd(u8 reg)     /* the RTC value, as BCD whatever the RTC's own format */
{
    u8 v = cmos(reg);
    if (cmos(0x0B) & 4) v = (u8)(((v / 10) << 4) | (v % 10));
    return v;
}
static int bcd2bin(u8 v) { return (v >> 4) * 10 + (v & 15); }
static void rtc_wait(void) { for (int i = 0; i < 100000 && (cmos(0x0A) & 0x80); i++) ; }
static u8 cmos_hour_bcd(void)  /* the hour, BCD and 24-hour, whatever the RTC's mode */
{
    u8 raw = cmos(4), pm = raw & 0x80;
    if (cmos(0x0B) & 2) return cmos_bcd(4);             /* 24-hour mode */
    raw &= 0x7F;
    int h = (cmos(0x0B) & 4) ? raw : bcd2bin(raw);
    if (h == 12) h = 0;
    if (pm) h += 12;
    return (u8)(((h / 10) << 4) | (h % 10));
}
static int bcd_ok(u8 v, int max) { return (v & 15) < 10 && (v >> 4) < 10 && bcd2bin(v) <= max; }
static void cmos_wr(u8 reg, u8 v) { outb(0x70, reg); outb(0x71, v); }
static void cmos_wr_bcd(u8 reg, u8 v)    /* v in BCD, stored in the RTC's own format */
{
    if (cmos(0x0B) & 4) v = (u8)bcd2bin(v);
    cmos_wr(reg, v);
}
/* INT 1Ah AH=03h/05h: DATE and TIME set the PC's real clock, so the change
   survives a reboot.  Only the time and date registers are written (none of
   them is under the CMOS checksum), with the SET bit held so the RTC does
   not tick part-way through. */
static void rtc_set_begin(u8 *b) { rtc_wait(); *b = cmos(0x0B); cmos_wr(0x0B, (u8)(*b | 0x80)); }
static void rtc_set_end(u8 b) { cmos_wr(0x0B, (u8)(b & 0x7F)); }
static void rtc_set_time(u8 h, u8 m, u8 s)
{
    u8 b;
    rtc_set_begin(&b);
    cmos_wr_bcd(0, s); cmos_wr_bcd(2, m);
    if (b & 2) cmos_wr_bcd(4, h);
    else {                                                  /* 12-hour mode: 1-12, bit 7 for PM */
        int hb = bcd2bin(h), pm = hb >= 12;
        hb %= 12; if (!hb) hb = 12;
        u8 v = (b & 4) ? (u8)hb : (u8)(((hb / 10) << 4) | (hb % 10));
        cmos_wr(4, (u8)(v | (pm ? 0x80 : 0)));
    }
    rtc_set_end(b);
}
static void rtc_set_date(u8 cen, u8 yr, u8 mon, u8 day)
{
    static const u8 t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    int y = bcd2bin(cen) * 100 + bcd2bin(yr), mo = bcd2bin(mon), d = bcd2bin(day);
    int yy = mo < 3 ? y - 1 : y;
    int dow = (yy + yy / 4 - yy / 100 + yy / 400 + t[mo - 1] + d) % 7;   /* 0 = Sunday */
    u8 c = cmos_bcd(0x32);
    int has_century = c == 0x19 || c == 0x20 || c == 0x21;   /* only where 32h really holds the century */
    u8 b;
    rtc_set_begin(&b);
    cmos_wr_bcd(6, (u8)(dow + 1)); cmos_wr_bcd(7, day); cmos_wr_bcd(8, mon); cmos_wr_bcd(9, yr);
    if (has_century) cmos_wr_bcd(0x32, cen);
    rtc_set_end(b);
}

/* ---------------- keyboard ---------------- */
static const char kb_norm[] = "\0\x1b" "1234567890-=\b\tqwertyuiop[]\r\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
static const char kb_shift[] = "\0\x1b" "!@#$%^&*()_+\b\tQWERTYUIOP{}\r\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";
static const char kb_pad[] = "789-456+1230.";
static const u8 kb_pad_ctrl[] = { 0x77, 0x8D, 0x84, 0x8E, 0x73, 0x8F, 0x74, 0x90, 0x75, 0x91, 0x76, 0x92, 0x93 };

static int kbuf_put(u16 w)
{
    u16 head = rd16(BDA + 0x1A), tail = rd16(BDA + 0x1C);
    u16 start = rd16(BDA + 0x80), end = rd16(BDA + 0x82);
    u16 next = tail + 2;
    if (next >= end) next = start;
    if (next == head) return 0;
    wr16(BDA + tail, w);
    wr16(BDA + 0x1C, next);
    return 1;
}

int bios_kbuf_put(u16 w) { return kbuf_put(w); }   /* clip.c: a pasted key */

static int kbuf_get(u16 *w, int remove)
{
    u16 head = rd16(BDA + 0x1A), tail = rd16(BDA + 0x1C);
    if (head == tail) return 0;
    *w = rd16(BDA + head);
    if (remove) {
        head += 2;
        if (head >= rd16(BDA + 0x82)) head = rd16(BDA + 0x80);
        wr16(BDA + 0x1A, head);
    }
    return 1;
}

/* "The last byte was E0h" is bit 1 of 40:96h, as in a PC's BIOS, not a
   variable of ours: a program's own INT 9 handler that keeps the byte
   after an E0 for itself (Westwood's) clears that bit, so the BIOS doesn't
   take the next byte it is passed as an extended key. */
static void keyboard_irq(u8 sc)
{
    static int skip;
    if (skip) { skip--; return; }
    if (sc == 0xE0) { wr8(BDA + 0x96, rd8(BDA + 0x96) | 2); return; }
    if (sc == 0xE1) { skip = 5; return; }               /* Pause */
    if (sc == 0xFA || sc == 0xFE || sc == 0xEE || sc == 0 || sc == 0xFF) return;   /* AAh is also LShift release */
    u8 f3 = rd8(BDA + 0x96);
    int ext = (f3 & 2) != 0;
    f3 &= ~2;
    wr8(BDA + 0x96, f3);
    int rel = sc & 0x80, code = sc & 0x7F;
    u8 f = rd8(BDA + 0x17), f2 = rd8(BDA + 0x18);

    /* modifiers */
    u8 bit = 0, bit2 = 0, bit3 = 0;
    switch (code) {
    case 0x2A: if (ext) return; bit = 0x02; break;
    case 0x36: if (ext) return; bit = 0x01; break;
    case 0x1D: bit = 0x04; if (ext) bit3 = 0x04; else bit2 = 0x01; break;
    case 0x38: bit = 0x08; if (ext) bit3 = 0x08; else bit2 = 0x02; break;
    }
    if (bit) {
        if (rel) { f2 &= ~bit2; f3 &= ~bit3; }
        else { f2 |= bit2; f3 |= bit3; }
        if (bit <= 2) { if (rel) f &= ~bit; else f |= bit; }
        else {                                     /* either Ctrl / either Alt */
            int held = bit == 4 ? ((f2 & 1) || (f3 & 4)) : ((f2 & 2) || (f3 & 8));
            if (held) f |= bit; else f &= ~bit;
        }
        wr8(BDA + 0x17, f); wr8(BDA + 0x18, f2); wr8(BDA + 0x96, f3 | 0x10);
        return;
    }
    u8 lockbit = code == 0x3A ? 0x40 : code == 0x45 && !ext ? 0x20 : code == 0x46 && !ext ? 0x10 : 0;
    if (lockbit) {
        u8 lb2 = lockbit;
        if (rel) f2 &= ~lb2;
        else if (!(f2 & lb2)) { f ^= lockbit; f2 |= lb2; }
        wr8(BDA + 0x17, f); wr8(BDA + 0x18, f2);
        return;
    }
    if (rel) return;

    int shift = f & 3, ctrl = f & 4, alt = f & 8;
    u16 w = 0;
    if (ctrl && alt && code == 0x53) { kprintf("Ctrl+Alt+Del\n"); reboot(); }

    if (code >= 0x3B && code <= 0x44) {                 /* F1..F10 */
        int i = code - 0x3B;
        w = (u16)((alt ? 0x68 + i : ctrl ? 0x5E + i : shift ? 0x54 + i : code) << 8);
    } else if (code == 0x57 || code == 0x58) {          /* F11, F12 */
        int i = code - 0x57;
        w = (u16)((alt ? 0x8B : ctrl ? 0x89 : shift ? 0x87 : 0x85) + i) << 8;
    } else if (code >= 0x47 && code <= 0x53 && code != 0x4A && code != 0x4E) {
        int i = code - 0x47;
        int digits = !ext && (!!(f & 0x20) ^ !!shift);
        if (alt && ext) w = (u16)((code + 0x50) << 8);
        else if (ctrl) w = (u16)(kb_pad_ctrl[i] << 8 | (ext ? 0xE0 : 0));
        else if (digits) w = (u16)(code << 8 | (u8)kb_pad[i]);
        else w = (u16)(code << 8 | (ext ? 0xE0 : 0));
        if (code == 0x52 && !digits) wr8(BDA + 0x17, f ^ 0x80);
    } else if (ext && code == 0x1C) {
        w = ctrl ? 0xE00A : 0xE00D;
    } else if (ext && code == 0x35) {
        w = 0xE02F;
    } else if (ext && code == 0x46) {                   /* Ctrl+Break */
        wr16(BDA + 0x1A, rd16(BDA + 0x80)); wr16(BDA + 0x1C, rd16(BDA + 0x80));
        wr8(BDA + 0x71, 0x80);
        w = 0;
        kbuf_put(0);
        return;
    } else if (code < 0x3A || code == 0x4A || code == 0x4E || code == 0x56) {
        char c;
        if (code == 0x4A) c = '-';
        else if (code == 0x4E) c = '+';
        else if (code == 0x56) c = shift ? '|' : '\\';
        else c = shift ? kb_shift[code] : kb_norm[code];
        if (c >= 'a' && c <= 'z' && (f & 0x40)) c -= 32;
        else if (c >= 'A' && c <= 'Z' && (f & 0x40)) c += 32;
        if (alt) {
            if (code >= 0x02 && code <= 0x0D) w = (u16)((code + 0x76) << 8);
            else if (code == 0x0F) w = 0xA500;
            else if (code == 0x1C) w = 0x1C00;
            else w = (u16)(code << 8);
        } else if (ctrl) {
            if ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') w = (u16)(code << 8 | ((c | 0x20) - 'a' + 1));
            else switch (code) {
                case 0x1A: w = 0x1A1B; break;
                case 0x2B: w = 0x2B1C; break;
                case 0x1B: w = 0x1B1D; break;
                case 0x07: w = 0x071E; break;
                case 0x0C: w = 0x0C1F; break;
                case 0x03: w = 0x0300; break;
                case 0x0E: w = 0x0E7F; break;
                case 0x1C: w = 0x1C0A; break;
                case 0x01: w = 0x011B; break;
                case 0x0F: w = 0x9400; break;
                case 0x39: w = 0x3920; break;
                default: return;
            }
        } else if (shift && code == 0x0F) w = 0x0F00;
        else w = (u16)(code << 8 | (u8)c);
    } else return;
    if (!kbuf_put(w)) {                                 /* a PC beeps; nobody reads INT 16h: say so a few times, not every key */
        static int told;
        if (told < 3) { told++; dbg(1, "keyboard buffer full (key %04x dropped)%s\n", w, told == 3 ? "; not logged again" : ""); }
    }
}

static int int16(struct regs *r)
{
    u16 w;
    int video_window_int16(int take, u16 *w);
    void prog_no_key(void);
    if ((AH(r) & 0xEE) == 0 && video_window_int16(!(AH(r) & 1), &w)) {   /* DOS in a window: EXIT, typed for the user (video.c) */
        AX(r) = w;
        set_zf(r, 0);
        return BIOS_DONEF;
    }
    switch (AH(r)) {
    case 0x00: case 0x10:
        if (!kbuf_get(&w, 1)) { prog_no_key(); return BIOS_RETRY; }
        if (AH(r) == 0x00 && (w & 0xFF) == 0xE0 && (w >> 8)) w &= 0xFF00;
        AX(r) = w;
        break;
    case 0x01: case 0x11:
        if (!kbuf_get(&w, 0)) { prog_no_key(); guest_idle_poll(); set_zf(r, 1); break; }   /* no key: polling, maybe idle */
        if (AH(r) == 0x01 && (w & 0xFF) == 0xE0 && (w >> 8)) w &= 0xFF00;
        AX(r) = w;
        set_zf(r, 0);
        break;
    case 0x02: AL(r) = rd8(BDA + 0x17); break;
    case 0x12: {
        u8 f2 = rd8(BDA + 0x18), f3 = rd8(BDA + 0x96);
        AL(r) = rd8(BDA + 0x17);
        AH(r) = (f2 & 0x73) | (f3 & 0x0C) | ((f2 & 0x04) << 5);
        break; }
    case 0x05: AL(r) = kbuf_put(CX(r)) ? 0 : 1; break;
    case 0x0A: BX(r) = 0x41AB; break;
    }
    return BIOS_DONEF;
}

/* ---------------- disk ---------------- */
static u8 disk_status;

static int disk_rw(u32 lba, u32 count, u32 buf, int write)
{
    if (buf + count * 512 > GUEST_TOP) return 0x09;
    if (vga_span(buf, count * 512)) {
        int st;
        VGA_BOUNCED_IO(st, lba, count, 512, buf, write,
                       write ? disk_write(lba_, cnt_, p_) : disk_read(lba_, cnt_, p_));
        return st;
    }
    return write ? disk_write(lba, count, gptr(buf)) : disk_read(lba, count, gptr(buf));
}

static int disklog = -1;
static void int13_log(struct regs *r, u8 fn, int st)
{
    if (disklog < 0) disklog = strstr(cmdline, "disklog") != 0;
    if (!disklog) return;
    static int n;
    if (n++ >= 3000) return;
    if (fn == 0x02 || fn == 0x03) {
        u32 cyl = CH(r) | ((u32)(CL(r) & 0xC0) << 2), head = DH(r), sec = CL(r) & 63;
        kprintf("disk: INT 13h %02x DL=%02x CHS %u/%u/%u n=%u buf %04x:%04x -> %02x\n", fn, DL(r), cyl, head, sec, AL(r),
                r->v86_es, BX(r), st);
    } else if (fn == 0x42 || fn == 0x43) {
        u32 p = LIN(r->v86_ds, SI(r));
        kprintf("disk: INT 13h %02x DL=%02x LBA %u n=%u buf %04x:%04x -> %02x\n", fn, DL(r), rd32(p + 8), rd16(p + 2),
                rd16(p + 6), rd16(p + 4), st);
    } else kprintf("disk: INT 13h %02x DL=%02x -> %02x\n", fn, DL(r), st);
}

static int int13_(struct regs *r);
/* disklog in VMHV: after a read, the sectors read again into our own
   buffer and compared with what the guest's page tables show at its
   buffer; a mismatch means the data went somewhere else. */
static void int13_verify(struct regs *in, u8 fn)
{
    static u8 tmp[128 * 512];
    if (!hv_active || DL(in) != 0x80) return;
    u32 lin, n, lba;
    if (fn == 0x02) {
        u32 cyl = CH(in) | ((u32)(CL(in) & 0xC0) << 2), sec = CL(in) & 63, head = DH(in);
        lba = (cyl * DISK_HEADS + head) * DISK_SPT + sec - 1; n = AL(in); lin = LIN(in->v86_es, BX(in));
    } else return;
    if (!n || n > 128 || disk_read(lba, n, tmp)) return;
    static int reported;
    for (u32 i = 0; i < n * 512; i++) {
        u32 gpa = 0;
        int b = hv_guest_byte(lin + i, &gpa);
        if (b != tmp[i]) {
            if (reported++ < 30)
                kprintf("disk: VERIFY MISMATCH read %u sectors at LBA %u into %04x:%04x: byte %u (linear %x -> physical %x) is %x, disk has %02x\n",
                        n, lba, in->v86_es, BX(in), i, lin + i, gpa, b, tmp[i]);
            return;
        }
    }
}

static int int13(struct regs *r)
{
    u8 fn = AH(r);
    struct regs in = *r;
    int res = int13_(r);
    int13_log(&in, fn, AH(r));
    if (disklog > 0 && AH(r) == 0) int13_verify(&in, fn);
    return res;
}
void bios_disklog_fault(u32 lin, int write)
{
    if (disklog < 0) disklog = strstr(cmdline, "disklog") != 0;
    if (disklog) kprintf("disk: buffer page %x not the guest's yet (%s): #PF to the guest\n", lin, write ? "read into it" : "write from it");
}
static int int13_(struct regs *r)
{
    int st = 0;
    u8 fn = AH(r);
    if (DL(r) < 0x80) { fd_int13(r); return BIOS_DONEF; }   /* A:, B: (floppy.c) */
    if (DL(r) >= (disk_on_a ? 0x80 : 0x81) && DL(r) < 0x80 + hd_bios_disks()) { hd_int13(r); wr8(BDA + 0x74, AH(r)); return BIOS_DONEF; }   /* the other disks (hd.c) */
    if (DL(r) != 0x80 || disk_on_a) {                         /* no such disk (with no C:, not 80h either) */
        if (fn == 0x15) { AH(r) = 0; set_cf(r, 0); return BIOS_DONEF; }
        if (fn == 0x08) { DL(r) = (u8)hd_bios_disks(); AH(r) = 0x07; set_cf(r, 1); return BIOS_DONEF; }
        if (fn == 0x00) { set_cf(r, 0); AH(r) = 0; return BIOS_DONEF; }
        AH(r) = 0x01;
        set_cf(r, 1);
        return BIOS_DONEF;
    }
    switch (fn) {
    case 0x00: case 0x0D: disk_flush_soon(); break;             /* reset: written back from now on, DOS not held up */
    case 0x04: case 0x0C: case 0x10: case 0x11: case 0x47: break;
    case 0x01: AH(r) = disk_status; set_cf(r, disk_status != 0); return BIOS_DONEF;
    case 0x02: case 0x03: {
        u32 cyl = CH(r) | ((u32)(CL(r) & 0xC0) << 2), sec = CL(r) & 63, head = DH(r);
        if (!sec || head >= DISK_HEADS) { st = 0x04; break; }
        u32 lba = (cyl * DISK_HEADS + head) * DISK_SPT + sec - 1;
        st = disk_rw(lba, AL(r), LIN(r->v86_es, BX(r)), fn == 3);
        if (fn == 3 && kdos_on) kdos_disk_written();
        if (st) AL(r) = 0;
        break; }
    case 0x08: {
        u32 mc = disk_cyls - 1;
        CH(r) = (u8)mc;
        CL(r) = (u8)(((mc >> 2) & 0xC0) | DISK_SPT);
        DH(r) = DISK_HEADS - 1;
        DL(r) = (u8)hd_bios_disks();
        break; }
    case 0x15:
        AH(r) = 3;
        CX(r) = (u16)(disk_sectors >> 16);
        DX(r) = (u16)disk_sectors;
        set_cf(r, 0);
        return BIOS_DONEF;
    case 0x41:
        if (BX(r) != 0x55AA) { st = 1; break; }
        BX(r) = 0xAA55; AH(r) = 0x21; CX(r) = 1;
        set_cf(r, 0);
        return BIOS_DONEF;
    case 0x42: case 0x43: case 0x44: {
        u32 p = LIN(r->v86_ds, SI(r));
        u16 count = rd16(p + 2);
        u32 buf = LIN(rd16(p + 6), rd16(p + 4));
        u32 lba = rd32(p + 8);
        if (rd32(p + 12)) { st = 0x04; break; }
        if (fn != 0x44) st = disk_rw(lba, count, buf, fn == 0x43);
        if (fn == 0x43 && kdos_on) kdos_disk_written();
        if (st) wr16(p + 2, 0);
        break; }
    case 0x48: {
        u32 p = LIN(r->v86_ds, SI(r));
        if (rd16(p) < 26) { st = 1; break; }
        wr16(p, 26); wr16(p + 2, 2);
        wr32(p + 4, disk_cyls); wr32(p + 8, DISK_HEADS); wr32(p + 12, DISK_SPT);
        wr32(p + 16, disk_sectors); wr32(p + 20, 0); wr16(p + 24, 512);
        break; }
    default:
        dbg(1, "INT 13h AH=%02x unsupported\n", fn);
        st = 1;
    }
    disk_status = (u8)st;
    wr8(BDA + 0x74, (u8)st);
    AH(r) = (u8)st;
    set_cf(r, st != 0);
    return BIOS_DONEF;
}

/* ---------------- INT 15h ---------------- */
static int int15_ps2(struct regs *r);
static int int15(struct regs *r)
{
    switch (AH(r)) {
    case 0x24:
        switch (AL(r)) {
        case 0: guest_a20(0); AH(r) = 0; break;
        case 1: guest_a20(1); AH(r) = 0; break;
        case 2: AH(r) = 0; AL(r) = (u8)a20_on; break;
        case 3: AH(r) = 0; BX(r) = 3; break;
        default: AH(r) = 0x86; set_cf(r, 1); return BIOS_DONEF;
        }
        set_cf(r, 0);
        return BIOS_DONEF;
    case 0x4F: set_cf(r, 1); return BIOS_DONEF;           /* keep the scan code */
    case 0x86: {
        u32 us = (u32)CX(r) << 16 | DX(r);
        u32 clocks = us / 1000 * 1193 + (us % 1000) * 1193 / 1000;
        u32 end = pit_clock() + clocks;
        while ((int32_t)(pit_clock() - end) < 0) idle_wait();
        set_cf(r, 0);
        return BIOS_DONEF; }
    case 0x84:                                            /* joystick (joy.c) */
        if (joy_bios(r)) { set_cf(r, 0); return BIOS_DONEF; }
        set_cf(r, 1);
        return BIOS_DONEF;
    case 0x87:                                          /* VMHV: block move, CX words, GDT at ES:SI */
        if (hv_ext_kb()) {
            u32 g = LIN(r->v86_es, SI(r));
            u32 src = rd16(g + 0x12) | (u32)rd8(g + 0x14) << 16 | (u32)rd8(g + 0x17) << 24;
            u32 dst = rd16(g + 0x1A) | (u32)rd8(g + 0x1C) << 16 | (u32)rd8(g + 0x1F) << 24;
            u32 n = (u32)CX(r) * 2;
            int bad = CX(r) > 0x8000;
            for (u32 i = 0; i < n && !bad; i++) {           /* guest-physical, A20 on as the BIOS turns it on */
                u8 *s8 = hv_gpa_ptr(src + i), *d8 = hv_gpa_ptr(dst + i);
                if (d8) *d8 = s8 ? *s8 : 0xFF;
            }
            AH(r) = bad ? 1 : 0;
            set_cf(r, bad);
            return BIOS_DONEF;
        }
        break;
    case 0x88: AX(r) = (u16)(hv_ext_kb() > 0xFC00 ? 0xFC00 : hv_ext_kb()); set_cf(r, 0); return BIOS_DONEF;   /* none, but in VMHV */
    case 0xE8:
        if (hv_ext_kb() && (AL(r) == 0x01 || AL(r) == 0x81)) {   /* VMHV: 1-16 MB in KB, above in 64 KB blocks */
            u32 kb = hv_ext_kb();
            AX(r) = CX(r) = (u16)(kb > 15360 ? 15360 : kb);
            BX(r) = DX(r) = (u16)(kb > 15360 ? (kb - 15360) / 64 : 0);
            set_cf(r, 0);
            return BIOS_DONEF;
        }
        if (hv_ext_kb() && AL(r) == 0x20 && r->edx == 0x534D4150) {
            set_cf(r, hv_e820(r) != 0);
            if (r->eflags & EFL_CF) AH(r) = 0x86;
            return BIOS_DONEF;
        }
        break;
    case 0x90: case 0x91: AH(r) = 0; set_cf(r, 0); return BIOS_DONEF;
    case 0xC0:
        r->v86_es = BIOS_SEG;
        BX(r) = rd16(BIOS_LIN + 0x200);
        AH(r) = 0;
        set_cf(r, 0);
        return BIOS_DONEF;
    case 0xC2: return int15_ps2(r);
    }
    dbg(2, "INT 15h AX=%04x unsupported\n", AX(r));
    AH(r) = 0x86;
    set_cf(r, 1);
    return BIOS_DONEF;
}

/* ---------------- PS/2 BIOS mouse (INT 15h C2xx) ----------------
   For DOS mouse drivers such as CuteMouse (CTMOUSE.COM): they register a
   far handler (C207h) and the BIOS IRQ 12 handler (int74 in bios.asm,
   trap 74h) calls it with status, X, Y and 0 on the stack for every
   3-byte packet from the virtual PS/2 mouse port (vdev.c). */
#define PS2_HANDLER (BIOS_LIN + rd16(BIOS_LIN + 0x22C))
static int ps2_on, ps2_n;
static u8 ps2_pkt[3];

static int int15_ps2(struct regs *r)
{
    int err = 0;
    if (mouse_log()) kprintf("mouse: INT 15h AX=%04x BX=%04x ES=%04x\n", AX(r), BX(r), r->v86_es);
    switch (AL(r)) {
    case 0x00:                                          /* enable (BH=1) / disable (BH=0) */
        if (BH(r) > 1) err = 1;
        else if (BH(r) == 1 && !rd32(PS2_HANDLER)) err = 5;
        else { ps2_on = BH(r); ps2_n = 0; vaux_bios_enable(ps2_on); }
        break;
    case 0x01:                                          /* reset: disabled, ID 0 */
        ps2_on = 0; ps2_n = 0; vaux_bios_reset();
        BH(r) = 0; BL(r) = 0xAA;
        break;
    case 0x02: if (BH(r) > 6) err = 2; break;           /* sample rate */
    case 0x03: if (BH(r) > 3) err = 2; break;           /* resolution */
    case 0x04: BH(r) = 0; break;                        /* device ID: standard mouse */
    case 0x05:                                          /* initialize, BH = packet size */
        if (BH(r) < 1 || BH(r) > 8) { err = 2; break; }
        ps2_on = 0; ps2_n = 0; vaux_bios_reset();
        break;
    case 0x06:
        if (BH(r) == 0) { BL(r) = ps2_on ? 0x20 : 0; CL(r) = 2; DL(r) = 100; }
        else if (BH(r) > 2) err = 1;
        break;
    case 0x07:                                          /* handler ES:BX (0:0 = none) */
        wr16(PS2_HANDLER, BX(r)); wr16(PS2_HANDLER + 2, r->v86_es);
        break;
    default: err = 1;
    }
    AH(r) = (u8)err;
    set_cf(r, err != 0);
    if (!err && AL(r) == 0x00 && BH(r) == 1) return BIOS_CONT;  /* the stub unmasks IRQ 12 with OUTs (bios.asm) */
    return BIOS_DONEF;
}

/* Windows 3.x starts (0) and has ended (1): the mouse handlers DOS had come
   back. Windows leaves its own set, and they are calls into Windows: the
   address of some byte 63h (ARPL, invalid in V86 mode, where it steps in).
   With Windows gone, the next mouse movement ended there, for good. */
void win_mouse(int ended)
{
    static int saved, on;
    static u16 off, seg;
    void mouse_win(int ended);
    if (!ended) {
        saved = 1; on = ps2_on;
        off = rd16(PS2_HANDLER); seg = rd16(PS2_HANDLER + 2);
        mouse_win(0);
        return;
    }
    if (!saved) return;
    mouse_win(1);
    if (on == ps2_on && rd16(PS2_HANDLER) == off && rd16(PS2_HANDLER + 2) == seg) return;
    kprintf("mouse: Windows left its handler (%04x:%04x): DOS's is back (%04x:%04x, %s)\n",
            rd16(PS2_HANDLER + 2), rd16(PS2_HANDLER), seg, off, on ? "on" : "off");
    wr16(PS2_HANDLER, off); wr16(PS2_HANDLER + 2, seg);
    ps2_on = on; ps2_n = 0;
    vaux_bios_reset();
    vaux_bios_enable(on);
}

/* Trap 74h, from int74: take the mouse byte; at the end of a packet return
   DX=1 with AX status, BX X, CX Y for the stub to pass on, else DX=0. */
static void ps2_irq(struct regs *r)
{
    DX(r) = 0;
    int b = (AH(r) & 1) ? AL(r) : -1;                     /* read by the stub from port 60h (bios.asm) */
    if (mouse_log()) { static int n; if (n++ < 40) kprintf("mouse: BIOS IRQ 12 handler, byte %s%02x\n", b < 0 ? "none " : "", b & 0xFF); }
    if (b < 0) return;
    /* After a byte nobody read was dropped (vdev.c, with the rest of its
       packet) what comes next starts a packet: start over there. */
    extern u32 vaux_drops;
    static u32 drops_seen;
    if (drops_seen != vaux_drops) { drops_seen = vaux_drops; ps2_n = 0; }
    if (ps2_n == 0 && !(b & 0x08)) return;              /* resync on byte 0 (bit 3 set) */
    ps2_pkt[ps2_n++] = (u8)b;
    if (ps2_n < 3) return;
    ps2_n = 0;
    if (mouse_log()) {
        static int n;
        if (n++ < 40) kprintf("mouse: IRQ 12 packet %02x %02x %02x -> %s %04x:%04x\n", ps2_pkt[0], ps2_pkt[1], ps2_pkt[2],
                              ps2_on && rd32(PS2_HANDLER) ? "handler" : "dropped (off)", rd16(PS2_HANDLER + 2), rd16(PS2_HANDLER));
    }
    if (!ps2_on || !rd32(PS2_HANDLER)) return;
    AX(r) = ps2_pkt[0]; BX(r) = ps2_pkt[1]; CX(r) = ps2_pkt[2]; DX(r) = 1;
}

/* ---------------- INT 1Ah ---------------- */
static int int1a(struct regs *r)
{
    if (vpci_int1a(r)) return BIOS_DONEF;           /* AH=B1h: the PCI BIOS, with voodoo3 (vpci.c) */
    switch (AH(r)) {
    case 0x00:
        CX(r) = rd16(BDA + 0x6E); DX(r) = rd16(BDA + 0x6C);
        AL(r) = rd8(BDA + 0x70); wr8(BDA + 0x70, 0);
        break;
    case 0x01: wr16(BDA + 0x6E, CX(r)); wr16(BDA + 0x6C, DX(r)); wr8(BDA + 0x70, 0); break;
    case 0x02:
        rtc_wait();
        CH(r) = cmos_hour_bcd(); CL(r) = cmos_bcd(2); DH(r) = cmos_bcd(0); DL(r) = 0;
        break;
    case 0x04:
        rtc_wait();
        CH(r) = cmos_bcd(0x32); CL(r) = cmos_bcd(9); DH(r) = cmos_bcd(8); DL(r) = cmos_bcd(7);
        if (CH(r) < 0x19 || CH(r) > 0x21) CH(r) = CL(r) >= 0x80 ? 0x19 : 0x20;
        break;
    case 0x03:                                           /* set the RTC time: CH:CL:DH, BCD */
        if (!bcd_ok(CH(r), 23) || !bcd_ok(CL(r), 59) || !bcd_ok(DH(r), 59)) { set_cf(r, 1); return BIOS_DONEF; }
        rtc_set_time(CH(r), CL(r), DH(r));
        break;
    case 0x05:                                           /* set the RTC date: CH CL / DH / DL, BCD */
        if (!bcd_ok(CH(r), 99) || !bcd_ok(CL(r), 99) || !bcd_ok(DH(r), 12) || !bcd_ok(DL(r), 31)
            || !DH(r) || !DL(r)) { set_cf(r, 1); return BIOS_DONEF; }
        rtc_set_date(CH(r), CL(r), DH(r), DL(r));
        break;
    default: set_cf(r, 1); return BIOS_DONEF;
    }
    set_cf(r, 0);
    return BIOS_DONEF;
}

extern int bios_restarted;
extern u8 boot_menu_key;                         /* a soft restart's FDCONFIG.SYS menu choice (below) */
void soft_boot_request(int drive, int key);
int bios_service(struct regs *r, int id, int via_stub)
{
    (void)via_stub;
    switch (id) {
    case 0x06: {
        u16 ip = rd16(LIN(r->ss, SP(r))), cs = rd16(LIN(r->ss, SP(r) + 2));
        u32 a = LIN(cs, ip);
        /* ARPL (63h) is Windows 386 enhanced mode's V86 callback opcode: one
           left in a vector after WIN386 quit lands here, in plain real mode,
           often while Windows is printing why it quit. A PC's BIOS IRETs and
           the PC hangs with that message on the screen; do the same, and log. */
        if (rd8(a) == 0x63) {
            static u32 told = (u32)-1;
            if (told != a) {
                told = a;
                kprintf("invalid opcode ARPL at %04x:%04x (a Windows 386 callback outside Windows?): "
                        "the guest hangs here, as on a PC; Ctrl+Shift+F10 shows this log\n", cs, ip);
            }
            return BIOS_DONE;
        }
        panic("invalid opcode at %04x:%04x (%02x %02x %02x %02x) and no handler for INT 6",
              cs, ip, rd8(a), rd8(a + 1), rd8(a + 2), rd8(a + 3)); }
    case 0x08: {
        u32 t = rd32(BDA + 0x6C) + 1;
        if (t >= 0x1800B0) { t = 0; wr8(BDA + 0x70, 1); }
        wr32(BDA + 0x6C, t);
        return BIOS_CONT; }
    case 0x09:                                            /* the stub read port 60h and EOIs (bios.asm) */
        keyboard_irq(AL(r));
        return BIOS_CONT;
    case 0x10:
        if (v3_on) {                                      /* voodoo3: INT 10h is the card's BIOS; vmdos's VGA isn't there */
            static int said;
            if (!said++) kprintf("voodoo3: INT 10h AX=%04x reached vmdos's own handler (ignored)\n", AX(r));
            return BIOS_DONEF;
        }
        return video_int10(r) ? BIOS_CONT : BIOS_DONEF;
    case 0x11: AX(r) = rd16(BDA + 0x10); return BIOS_DONEF;
    case 0x12: AX(r) = rd16(BDA + 0x13); return BIOS_DONEF;
    case 0x13: { void prog_disk(void); prog_disk(); return int13(r); }
    case 0x14: serial_int14(r); return BIOS_DONEF;     /* serial=dos (serial.c); else time-out */
    case 0x15: return int15(r);
    case 0x16:
        if (boot_menu_key && (AH(r) & 0xEE) == 0) {             /* AH 0, 1, 10h, 11h: a soft restart's menu choice */
            vkbd_inject(boot_menu_key); vkbd_inject(boot_menu_key | 0x80);
            boot_menu_key = 0;
        }
        return int16(r);
    case 0x17: AH(r) = 0x09; return BIOS_DONEF;
    case 0x18: panic("No bootable disk (INT 18h)");
    case 0x19: reboot();
    case 0x1A: return int1a(r);
    case 0x2F:
        dbg(3, "BIOS INT 2Fh AX=%04x via %s\n", AX(r), via_stub ? "chain" : "direct");
        if (AX(r) == 0x564C) log_api(r);                        /* DMESG: called here directly (dos/vmapi.inc) */
        else if (AX(r) == 0x5643) cache_api(r);                 /* VMCACHE.COM: likewise */
        else if (AX(r) == 0x5644) cd_api(r);                    /* VMCD.SYS / VMCD.COM: likewise */
        else if (AX(r) == 0x564E) net_api(r);
        else if (AX(r) == 0x564F) { void module_api(struct regs *r); module_api(r); }   /* VMMOD.COM: loadable modules (module.cpp) */
        else if (AX(r) == 0x5677) { void wifi_api(struct regs *r); wifi_api(r); }       /* VMWIFI.EXE: wireless cards (module.cpp) */                   /* VMPKT.COM: likewise */
        else if (AX(r) == 0x5649) info_api(r);                  /* LSPCI.COM / LSUSB.COM: likewise */
        else if (AX(r) == 0x5659) { int win_api(struct regs *r); return win_api(r); }   /* VMXMS.SYS: Windows 3.x starts, ends (v86.c) */
        else if (AX(r) == 0x5655) battery_api(r);               /* VMPOWER.COM: likewise */
        else if (AX(r) == 0x5654) thermal_api(r);               /* VMTEMP.COM: likewise */
        else if (AX(r) == 0x5642) sound_api(r);                 /* VMSB / VMMIC / VMVOLUME: likewise */
        else if (AX(r) == 0x5651) version_api(r);               /* uname: likewise */
        else if (AX(r) == 0x5653) speed_call(r);                /* VMSPEED.COM: likewise */
        else if (AX(r) == 0x5650) video_shot_api(r);            /* VMSHOT.COM: likewise */
        else if (AX(r) == 0x5652) { void kdos_fs9p_api(struct regs *r); kdos_fs9p_api(r); }   /* VMDOSNET.COM: likewise (kdos_host.c) */
        else if (AX(r) == 0x5656) { void video_window_api(struct regs *r); video_window_api(r); }   /* DESK: likewise */
        else if (AX(r) == 0x5658) lx_api(r);                    /* E2FSCK / MKE2FS: likewise (kdos_host.c) */
        else if (AX(r) == 0x565A) {                             /* DEFRAG: files open in shell=kernel's DOS on drive CX (0 = A:): */
            u32 a = LIN(r->v86_es, DI(r));                      /* their first clusters and their directories', DX dwords at most */
            u32 kdos_open_files(int drive, u32 i);
            u32 n = 0, x;
            while (kdos_on && (x = kdos_open_files(CX(r), n)) != ~0u) { if (n < DX(r)) wr32(a + n * 4, x); n++; }
            CX(r) = (u16)(n > 0xFFFF ? 0xFFFF : n);
            BX(r) = 0x564D;
        }
        else if (AX(r) == 0x5657) {                             /* REBOOT.COM: the write caches onto the disks, now */
            int off = BX(r) == 1;                               /* POWEROFF.COM: then off */
            if (BX(r) == 2) {                                   /* REBOOT /S: soft restart; CL: menu choice ('1'-'9') or 0 */
                soft_boot_request(-1, CL(r));                   /* done as REBOOT waits (HLT), the disk quiet */
                BX(r) = 0x564D;
                return BIOS_DONE;
            }
            fs9p_flush_all(); disk_flush(); BX(r) = 0x564D;
            if (off) { acpi_poweroff(); BX(r) = 0; }           /* back: it couldn't */
        }
        else if (AX(r) == 0x5646) {                             /* VMFD.COM: likewise (VMHV reaches only this way) */
            bios_restarted = 0;
            fd_api(r);
            if (bios_restarted) { bios_restarted = 0; return BIOS_SWITCH; }   /* /BOOT: new registers, no IRET */
        }
        else if (AX(r) == 0x5647) hd_api(r);                    /* VMHD.SYS / VMHD.COM: likewise */
        else if (AX(r) == 0x564A) joy_api(r);                   /* VMJOY.COM: likewise */
        else if (xms_hidden) ;                                  /* noxms: none here */
        else if (AX(r) == 0x4300) AL(r) = 0x80;                /* XMS driver installed */
        else if (AX(r) == 0x4310) { r->v86_es = BIOS_SEG; BX(r) = rd16(BIOS_LIN + 0x206); }
        return BIOS_DONE;
    case 0x43: xms_call(r); return BIOS_CONT;                  /* XMS entry, then RETF */
    case 0x33: mouse_int33(r); return BIOS_DONE;
    case 0x50: case 0x54: case 0x55: case 0x56: case 0x5B: return dpmi_rm_trap(r, id);
    case 0x34: mouse_cb_regs(r); return BIOS_CONT;
    case 0x46: video_vbe_window(r); return BIOS_CONT;         /* VESA WinFuncPtr */
    case 0x5D:                                                /* voodoo3: INT 10h AX=4F05h (bios.asm v3_int10) */
        if (v3_vbe_bank(BX(r), DX(r))) { AX(r) = 0x004F; return BIOS_DONE; }
        return BIOS_CONT;                                     /* the card's BIOS does it */
    case 0x5E:                                                /* voodoo3: its WinFuncPtr, set (bios.asm v3_win) */
        if (!v3_vbe_bank(0, DX(r))) kprintf("voodoo3: VBE window function: not done\n");
        return BIOS_CONT;
    case 0x35: mouse_cb_done(); return BIOS_CONT;
    case 0x74: ps2_irq(r); return BIOS_CONT;
    case 0x67: ems_int67(r); return BIOS_DONE;
    case 0x5A: fs9p_lfn_done(r); return BIOS_DONEF;           /* after a long-name open (fs9p.cpp) */
    case 0x5C: {                                              /* VMHV: DOS's redirector call (bios.asm redir_hook) */
        SP(r) += 6;                                           /* the caller's stack, as the INT found it */
        int ours = fs9p_redir(r);                             /* ([SS:SP]: open mode, create attribute) */
        SP(r) -= 6;
        return ours ? BIOS_DONEF : BIOS_CONT; }
    }
    if (id >= 0x60 && id < 0x70) return dpmi_rm_trap(r, id);   /* DPMI real-mode callbacks */
    return BIOS_DONE;
}

/* ---------------- setup ---------------- */
void bios_init(void)
{
    memset(gptr(0), 0, 0xA0000);
    memset(gptr(0xC0000), 0, GUEST_TOP - 0xC0000);
    /* A0000h-BFFFFh through the window's own memory, not the guest's
       mapping: a soft restart from a 16-color or unchained screen finds
       A0000h unmapped (trapped for the planar emulation, video.c), and the
       kernel faulted on its own memset (Caveman Ugh-lympics, Ctrl+Shift+Del).
       voodoo3, video=vbe: the window is the card's, left alone. */
    if (!v3_on && !vga_native) memset((void *)(uintptr_t)guest_phys(0xA0000), 0, 0x20000);
    memcpy(gptr(BIOS_LIN), bios_bin, bios_bin_end - bios_bin);
    memcpy(gptr(BIOS_LIN + FONT16_OFF), vga_font16, 4096);
    memcpy(gptr(BIOS_LIN + FONT8_OFF), vga_font8, 2048);
    for (int c = 0; c < 256; c++) memcpy(gptr(BIOS_LIN + FONT14_OFF + c * 14), vga_font16 + c * 16 + 1, 14);
    for (int v = 0; v < 256; v++) {
        wr16(v * 4, rd16(BIOS_LIN + v * 2));
        wr16(v * 4 + 2, BIOS_SEG);
    }
    wr16(0x1E * 4, rd16(BIOS_LIN + 0x202));
    wr16(0x1F * 4, FONT8_OFF + 1024);
    wr16(0x43 * 4, FONT8_OFF);
    wr32(0x41 * 4, 0);
    wr32(0x46 * 4, 0);

    /* BIOS data area */
    u16 equip = 0x0065;                                  /* 80x25 color, PS/2 mouse port, two floppy drives (floppy.c) */
    extern u32 fpu_present;
    if (fpu_present) equip |= 2;
    for (int i = 0; i < 4; i++) wr16(BDA + i * 2, serial_dos_port(i));   /* DOS's UARTs (serial.c) */
    for (int i = 0; i < 4; i++) if (serial_dos_port(i)) equip += 0x200;  /* serial ports, bits 9-11 */
    wr16(BDA + 0x10, equip);
    wr16(BDA + 0x13, 640);
    wr16(BDA + 0x1A, 0x1E); wr16(BDA + 0x1C, 0x1E);
    wr16(BDA + 0x80, 0x1E); wr16(BDA + 0x82, 0x3E);
    wr8(BDA + 0x75, disk_on_a ? 0 : 1);                  /* one hard disk (C:), or none */
    wr8(BDA + 0x8F, 0x77);                               /* both floppy drives: 80 tracks, change line */
    wr8(BDA + 0x96, 0x10);                               /* 101/102-key keyboard */
    wr8(BDA + 0x17, 0x20);                               /* Num Lock on */

    rtc_wait();
    u32 secs = bcd2bin(cmos_hour_bcd()) * 3600 + bcd2bin(cmos_bcd(2)) * 60 + bcd2bin(cmos_bcd(0));
    wr32(BDA + 0x6C, secs * 19663 / 1080);

    if (vga_native) vga_native_bios();                   /* video=vbe: the card's BIOS, vectors and data */
    else { void video_window_off(void); video_window_off(); video_set_mode(3, 1); video_boot_text(); }

    disk_cyls = disk_sectors / (DISK_HEADS * DISK_SPT);
    if (disk_cyls > 1024) disk_cyls = 1024;
    if (!disk_cyls) disk_cyls = 1;
    if (!disk_on_a) kprintf("disk: %u sectors (%u MiB), CHS %u/%u/%u\n", disk_sectors, disk_sectors >> 11,
            disk_cyls, DISK_HEADS, DISK_SPT);
    ide_reset();                                         /* the IDE disk: its registers as after power-on */
    vpci_bios_patch();                                   /* voodoo3: the PCI BIOS for 32-bit code */
}

/* FreeDOS boot sectors (boot/), laid over C:'s boot sector in memory so a
   partition formatted elsewhere (an ESP made by mkfs or Windows) boots too;
   the disk itself is not changed. */
extern const u8 fd_boot16[512], fd_boot32[512];

/* voodoo3: the boot sector is reached through the card's BIOS (bios.asm rom_post). */
static void v3_post(struct regs *r)
{
    if (v3_on) { r->cs = BIOS_SEG; r->eip = rd16(BIOS_LIN + 0x236); }
    if (vga_native) { r->cs = BIOS_SEG; r->eip = rd16(BIOS_LIN + 0x238); }   /* video=vbe: mode 3 by the card's BIOS first */
    if (vga_native_post() >= 0) {                        /* display=: a card the PC's BIOS didn't start: its init */
        wr16(BIOS_LIN + rd16(BIOS_LIN + 0x23C), (u16)vga_native_post());
        wr8(BIOS_LIN + rd16(BIOS_LIN + 0x23C) + 2, 1);
        r->cs = BIOS_SEG; r->eip = rd16(BIOS_LIN + 0x236);
    }
}

/* shell=kernel starts at cs:eip, not from a boot sector: with voodoo3 the
   card's BIOS has to be run first all the same (else INT 10h isn't the
   card's, and the screen stays black). A jump there is the boot sector. */
void kh_video_post(u32 *cs, u32 *eip)
{
    if (!v3_on) return;
    wr8(0x7C00, 0xEA); wr16(0x7C01, (u16)*eip); wr16(0x7C03, (u16)*cs);
    *cs = BIOS_SEG; *eip = rd16(BIOS_LIN + 0x236);
}

/* Start the guest from floppy drive d's boot sector, as a BIOS would:
   loaded at 0000:7C00, DL = the drive. Booters ("self-booting" games)
   run without DOS. 0, or -1 when the drive is empty. */
int fd_boot_sector(int d, u8 *out);
extern int guest_from_floppy;
static int boot_floppy(struct regs *r, int d)
{
    static u8 sec[512];
    if (fd_boot_sector(d, sec)) return -1;
    /* DOS booted from the RAM disk in A: runs DOS programs, as from C:;
       anything else booted from a floppy is a bare-machine booter. */
    guest_from_floppy = !(disk_on_a && d == 0 && fd_is_dos(0));
    memcpy(gptr(0x7C00), sec, 512);
    r->cs = 0; r->eip = 0x7C00;
    r->ss = 0; r->esp = 0x7C00;
    r->v86_ds = r->v86_es = r->v86_fs = r->v86_gs = 0;
    r->eax = r->ebx = r->ecx = r->esi = r->edi = r->ebp = 0;
    r->edx = (u32)d;
    v3_post(r);
    kprintf("booting floppy %c:%s\n", 'A' + d, sec[510] == 0x55 && sec[511] == 0xAA ? "" : " (no 55AA signature; started anyway)");
    return 0;
}

int bios_boot_floppy(struct regs *r, int d) { return boot_floppy(r, d); }   /* hv.c: VMFD /BOOT in the VM */

/* VMFD A: /BOOT: restart the guest into a floppy, without DOS: the
   virtual hardware and the BIOS go back to how they are at power-on
   (interrupt vectors, BIOS data, PIC, timer, A20 off, text mode, no EMS
   pages mapped, mouse driver reset, CD audio and Sound Blaster stopped).
   -1 when the drive is empty (nothing changed). */
void vpic_reset(void);
void xms_restart(void);
void ems_restart(void);
void mouse_restart(void);
void cdaudio_stop(void);
void sb_out_stop(void);
void gus_stop(void);
extern int vif;
int bios_restarted;                              /* set by bios_restart_floppy: the caller's frame is gone */

/* The guest's machine back to power-on, vmdos itself untouched (VMFD /BOOT,
   a soft restart): the disks' write caches out, sound stopped, the mouse,
   EMS, XMS, the PIC and timer reset, the BIOS rebuilt. */
void net_restart(void);
void opl_silence(void);
void gm_reset(void);
static void guest_reset(void)
{
    nodrive_reset();
    disk_flush();
    rlock_take(&sound_lock);                     /* the helper CPU's render */
    cdaudio_stop();
    sb_out_stop();
    gus_stop();
    opl_silence();                               /* FM: a note held when the old DOS went keeps sounding */
    gm_reset();                                  /* the MIDI synth (MPU-401): likewise */
    rlock_drop(&sound_lock);
    mouse_restart();
    ems_restart();
    xms_restart();
    net_restart();                               /* VMPKT's IRQ and frames: the old DOS's */
    vpic_reset();
    vdev_init();
    bios_init();
}

int bios_restart_floppy(struct regs *r, int d)
{
    static u8 sec[512];
    if (fd_boot_sector(d, sec)) return -1;
    guest_reset();
    boot_floppy(r, d);
    r->eflags = EFL_VM | EFL_IF | 2;
    vif = 1;
    bios_restarted = 1;
    return 0;
}

/* ---------------- soft restart ----------------
   DOS starts again on vmdos as it is: the PC isn't reset, so no firmware,
   no GRUB, no vmdos start-up; its disks, CDs, floppies and settings stay.
   Asked for by Ctrl+Shift+F6's "reboot" (media.c) or REBOOT /S (INT 2Fh
   AX=5657h BX=2); done at the next point the guest is interrupted with the
   disk and USB quiet (v86.c soft_boot_poll; VMHV: hv.c's loop). */
volatile int soft_boot_req;                      /* pending */
static int soft_drive = -1;                      /* -1: C:, 0/1: floppy A:/B: */
u8 boot_menu_key;                                /* FDCONFIG.SYS menu choice to type: scan code, 0 none */

void soft_boot_request(int drive, int key)
{
    soft_drive = drive;
    boot_menu_key = key >= '1' && key <= '9' ? (u8)(key - '1' + 2) : 0;   /* scan codes 02h-0Ah */
    soft_boot_req = 1;
}

/* Ctrl+Shift+Del (vdev.c, before the guest sees it; Ctrl+Alt+Del is left
   to DOS and Windows as on any PC): a soft restart. Again within 3 s: the
   whole PC (the way out when real hardware is in a bad state). With a
   protected-mode program running (a DPMI client, or anything in VMHV's VM:
   Windows 3.x/98) the first press only warns: its unsaved work would go. */
int dpmi_client_active(void);
extern volatile int power_req;
void soft_boot_hotkey(void)
{
    static u32 last;
    static int presses;
    if (!last || ticks - last >= 3000) presses = 0;
    last = ticks | 1;
    int guarded = hv_active || dpmi_client_active();
    int n = ++presses - guarded;                 /* presses that count: 1 soft, 2 the PC */
    if (n <= 0) {
        video_osd("Again: restart DOS, unsaved work lost");
        return;
    }
    if (n == 1) {
        kprintf("Ctrl+Shift+Del: soft restart\n");
        soft_boot_request(-1, 0);
        video_osd("Restarting DOS. Again: the whole PC");
        return;
    }
    kprintf("Ctrl+Shift+Del twice: restarting the PC\n");
    video_osd("Restarting the PC");
    power_req = 2;                               /* v86.c: reboot() at a quiet tick */
}

/* The monitor's XMS entry point (seg << 16 | off), as INT 2Fh AX=4310h
   gives it, or 0 with noxms. For kdos's own INT 2Fh handler: under
   shell=kernel there is no VMXMS.SYS in the guest's INT 2Fh chain. */
u32 kh_xms_entry(void) { return xms_hidden ? 0 : (u32)BIOS_SEG << 16 | rd16(BIOS_LIN + 0x206); }

/* What the guest restarts at, in r (real mode), after reset (0: guest_reset;
   VMHV passes its own). -1: the floppy drive asked for is empty (nothing
   changed). shell=kernel: DOSBox-X's DOS and shell again, not FreeDOS,
   unless a FreeDOS menu choice was asked for (as VMHV's hv_soft_boot). */
void kdos_boot(u32 *cs, u32 *eip, u32 *ss, u32 *esp);
int bios_soft_boot(struct regs *r, void (*reset)(void))
{
    static u8 sec[512];
    int d = soft_drive;
    soft_boot_req = 0;
    if (d >= 0 && fd_boot_sector(d, sec)) { boot_menu_key = 0; return -1; }
    kprintf("soft restart: DOS again from %c: (the PC isn't reset)\n", d >= 0 ? 'A' + d : 'C');
    fs9p_flush_all();
    fs9p_dos_gone();                             /* its drives go with it: Linux ones unmounted, clean */
    kh_ext4_down(1);
    (reset ? reset : guest_reset)();
    memset(r, 0, sizeof *r);
    if (d >= 0) { boot_floppy(r, d); boot_menu_key = 0; }
    else if (kdos_on && !boot_menu_key) { guest_from_floppy = 0; kdos_boot(&r->cs, &r->eip, &r->ss, &r->esp); }
    else { guest_from_floppy = 0; bios_boot(r); }
    r->eflags = EFL_VM | EFL_IF | 2;
    vif = 1;
    return 0;
}

/* C:\FDCONFIG.SYS's first 4 KB, NUL-ended, in buf (max+1 bytes). Its
   length, or 0 if there is none. */
int fdconfig_read(u8 *buf, u32 max)
{
    static struct fatvol v;
    u32 clus, size;
    struct extent ext1[1];
    buf[0] = 0;
    if (disk_volume(&v) || fat_lookup(&v, "\\FDCONFIG.SYS", &clus, &size) || !size) return 0;
    if (fat_extents(&v, clus, size, ext1, 1) < 1) return 0;
    u32 n = size < max ? size : max, secs = (n + 511) / 512;
    if (secs > ext1[0].count) secs = ext1[0].count;
    if (disk_read(ext1[0].lba, secs, buf)) return 0;
    if (n > secs * 512) n = secs * 512;
    buf[n] = 0;
    return (int)n;
}

/* FDCONFIG.SYS's "MENU k = ..." line's text (after the '='), or 0 when
   there's no such choice. */
const char *fdconfig_choice(int k)
{
    static u8 buf[4096 + 1];
    static char text[64];
    int n = fdconfig_read(buf, 4096);
    for (char *l = (char *)buf; n && *l; ) {
        if ((l[0] | 32) == 'm' && (l[1] | 32) == 'e' && (l[2] | 32) == 'n' && (l[3] | 32) == 'u' && l[4] == ' ' && l[5] == k) {
            char *p = l + 6;
            while (*p == ' ' || *p == '=') p++;
            int i = 0;
            while (*p && *p != '\r' && *p != '\n' && i < (int)sizeof text - 1) text[i++] = *p++;
            text[i] = 0;
            return text;
        }
        while (*l && *l != '\n') l++;
        if (*l) l++;
    }
    return 0;
}

void bios_boot(struct regs *r)
{
    const char *bo = strstr(cmdline, "boot=");                      /* boot=a / boot=b: a floppy, not DOS */
    if (bo && (bo == cmdline || bo[-1] == ' ') && ((bo[5] | 32) == 'a' || (bo[5] | 32) == 'b')) {
        if (!boot_floppy(r, (bo[5] | 32) - 'a')) return;
        kprintf("boot=%c: the drive is empty (fd%c= for an image); booting C:\n", bo[5], bo[5] | 32);
    }
    if (disk_on_a) {                                                /* no C:: the RAM disk in A: */
        if (!boot_floppy(r, 0)) return;
        panic("No C: drive, and the RAM disk in A: can't be read");
    }
    if (disk_kind()[0] == 'R' && disk_image[0] == 0x1F && disk_image[1] == 0x8B)
        panic("dos.img is gzip-compressed. GRUB unpacks modules itself; for QEMU -initrd use the plain image.");
    static struct fatvol v;
    u8 m[512];
    if (disk_read(0, 1, m) || m[510] != 0x55 || m[511] != 0xAA) panic("C: has no boot signature in sector 0");
    if (disk_volume(&v)) panic("C: has no FAT partition");
    const char *os = dos_kind(&v);
    int freedos = !os || os[0] == 'F';                        /* "FreeDOS" */
    if (v.type == 12 && freedos) panic("C: is FAT12; FreeDOS needs FAT16 or FAT32 here");
    int part = -1;
    if (v.base) {
        for (int i = 0; i < 4; i++) if (*(u32 *)(m + 446 + i * 16 + 8) == v.base) part = i;
        memcpy(gptr(0x600), m, 512);                 /* as an MBR would leave it */
    }
    u8 *b = gptr(0x7C00);
    if (disk_read(v.base, 1, b)) panic("C: boot sector unreadable");
    if (freedos) {                                   /* FreeDOS's boot code: loads KERNEL.SYS */
        const u8 *code = v.type == 32 ? fd_boot32 : fd_boot16;
        int bpb_end = v.type == 32 ? 0x5A : 0x3E;
        memcpy(b, code, 3);
        memcpy(b + bpb_end, code + bpb_end, 510 - bpb_end);
    } else {
        /* MS-DOS, PC DOS, Windows 9x: their own boot sector (it loads
           IO.SYS / IBMBIO.COM), with the geometry vmdos's INT 13h reports:
           MS-DOS's reads by CHS from these fields */
        if (b[510] != 0x55 || b[511] != 0xAA) panic("C: (%s) has no boot sector: run SYS C: on it", os);
        *(u16 *)(b + 0x18) = DISK_SPT;
        *(u16 *)(b + 0x1A) = DISK_HEADS;
    }
    *(u32 *)(b + 0x1C) = v.base;                     /* hidden sectors = partition start */
    b[v.type == 32 ? 0x40 : 0x24] = 0x80;            /* drive number */
    kprintf("booting %s, FAT%d partition %d at LBA %u (%s)\n", os ? os : "C:", v.type, part, v.base, disk_kind());

    r->cs = 0; r->eip = 0x7C00;
    r->ss = 0; r->esp = 0x7C00;
    r->v86_ds = r->v86_es = r->v86_fs = r->v86_gs = 0;
    r->edx = 0x80;
    r->esi = part >= 0 ? 0x7BE + part * 16 : 0;
    r->ebp = r->esi;
    v3_post(r);
}
