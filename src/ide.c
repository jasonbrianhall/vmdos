/* A hard disk controller for the guest: the primary IDE channel (1F0h-1F7h,
   3F6h, IRQ 14) with drive C:'s disk (80h) as its master, for systems that
   want to drive the disk themselves instead of calling INT 13h: Windows 9x
   (its ESDI_506 then takes the disk out of "MS-DOS compatibility mode"),
   Windows 3.1x's 32-bit disk access, other kernels. An ordinary ATA disk;
   nothing in the guest has to know about vmdos.

   ide=off leaves it out (the channel is empty then). PIO, and bus master
   DMA: on the guest's PCI bus (vpci.c) both channels, this and the CD
   drives' (atapi.c, PIO only), are one Intel PIIX3 IDE function at 00:04.0,
   as on a PC of the time, so systems use the driver they have for it.
   idedma=off: PIO only and no PCI function; the PnP BIOS then lists the
   channels. The data goes through the same cache as
   INT 13h's (disk.c), so both always see the same disk. 28-bit LBA and CHS;
   a disk over 128 GiB isn't shown at all: Windows 98's driver wraps around
   there and would overwrite its beginning.

   Commands finish at once (BSY only during a soft reset). Reads: IRQ 14 with
   each block that is ready. Writes: with each block taken. idelog logs the
   commands. */
#include "kernel.h"

extern int kdos_on;

#define BASE 0x1F0
#define CTRL 0x3F6
#define IRQ  14
#define MAX_LBA28 0x0FFFFFFFu
#define HEADS 16
#define SPT   63

#define ST_ERR  0x01
#define ST_DRQ  0x08
#define ST_DSC  0x10
#define ST_DF   0x20
#define ST_DRDY 0x40
#define ST_BSY  0x80
#define ER_ABRT 0x04
#define ER_IDNF 0x10
#define ER_UNC  0x40

enum { PH_IDLE, PH_IN, PH_OUT, PH_DMA };

static int on = -1;                      /* -1: not decided yet */
static u8 feat, err, nsect, sect, cyl_lo, cyl_hi, dh, dctl, status;
static u32 heads = HEADS, spt = SPT;     /* the CHS translation (91h changes it) */
static u32 multi;                        /* sectors per block (C6h), 0: not set */

static int phase;
static u8 *buf;                          /* 64 KiB */
#define BUFS 128                         /* its sectors */
static u32 buf_len, buf_pos;             /* bytes in it, bytes taken or given */
static u32 lba, left;                    /* the next sector to move, sectors not yet moved to or from the guest */
static u32 blk, blk_bytes;               /* sectors in this DRQ block, bytes of it still to come */
static u32 rd_next, rd_left;             /* reads: what's still to be fetched into buf */
static int dma_out;                      /* PH_DMA: a write */
static u8 xfer_mode;                     /* SET FEATURES 03h: 20h-22h multiword DMA, else PIO */
static int identify;                     /* the block is IDENTIFY's, not the disk's */

static int ilog;                         /* idelog: the first 3000 lines */
#define ILOG(...) do { if (ilog > 0) { ilog--; kprintf(__VA_ARGS__); } } while (0)

int ide_on(void)
{
    return !strstr(cmdline, "ide=off") && disk_sectors && !disk_on_a && disk_sectors <= MAX_LBA28;
}

/* ---------------- the PCI function: PIIX3 IDE (8086:7010) ---------------- */
#define BM_DEFAULT 0xD2C0                /* bus master ports: 16. 10-bit ISA aliases 2C0h-2CFh: nothing there
                                            (Windows 9x takes PCI I/O as 10-bit; es1371.c) */
static struct {
    u8 cmd, latency;
    u16 bar, tim[2];                     /* 40h, 42h: a channel's timing; bit 15: it decodes its ports */
    u8 misc[8];                          /* 44h-4Bh: taken, nothing to do */
    struct { u8 cmd, st; u32 prdt; } bm[2];   /* the bus master registers, per channel */
} pci;
#define BM_ACTIVE 1
#define BM_ERROR  2
#define BM_INTR   4

int ide_pci_on(void) { return ide_on() && !strstr(cmdline, "idedma=off"); }
/* An interrupt from channel ch's drives also shows in the bus master's status. */
void ide_bm_irq(int ch) { pci.bm[ch].st |= BM_INTR; }

static u8 pci_byte(int r)
{
    static const u8 id[16] = { 0x86, 0x80, 0x10, 0x70, 0, 0, 0x80, 0x02, 0, 0x80, 0x01, 0x01 };   /* both channels at the legacy ports, bus master */
    if (r == 0x04) return pci.cmd;
    if (r == 0x0D) return pci.latency;
    if (r < 0x10) return id[r];
    if (r == 0x20) return (u8)(pci.bar & 0xF0) | 1;
    if (r == 0x21) return (u8)(pci.bar >> 8);
    if (r >= 0x40 && r <= 0x43) return (u8)(pci.tim[(r - 0x40) >> 1] >> (r & 1 ? 8 : 0));
    if (r >= 0x44 && r <= 0x4B) return pci.misc[r - 0x44];
    return 0;
}
u32 ide_cfg_read(int reg, int size)
{
    u32 v = 0;
    for (int i = 0; i < size; i++) v |= (u32)pci_byte((reg + i) & 0xFF) << (8 * i);
    return v;
}
void ide_cfg_write(int reg, u32 val, int size)
{
    for (int i = 0; i < size; i++) {
        int r = (reg + i) & 0xFF;
        u8 b = (u8)(val >> (8 * i));
        if (r == 0x04) pci.cmd = b & 5;                /* I/O, bus master */
        else if (r == 0x0D) pci.latency = b & 0xF0;
        else if (r == 0x20) pci.bar = (u16)((pci.bar & 0xFF00) | (b & 0xF0));
        else if (r == 0x21) pci.bar = (u16)((pci.bar & 0x00F0) | b << 8);
        else if (r >= 0x40 && r <= 0x43) {
            u16 *t = &pci.tim[(r - 0x40) >> 1];
            *t = r & 1 ? (u16)((*t & 0x00FF) | b << 8) : (u16)((*t & 0xFF00) | b);
        } else if (r >= 0x44 && r <= 0x4B) pci.misc[r - 0x44] = b;
    }
}

/* Guest-physical memory at a for a bus master, up to the page's end: only
   the guest's RAM, not the VGA's window or the BIOS. 0: none there. */
static u8 *dma_ptr(u32 a, int write)
{
    if ((a >= 0xA0000 && a < 0xC0000) || (a >= 0xF0000 && a < 0x100000 && write)) return 0;
    if (hv_active) return a >= 0xC0000000u ? 0 : hv_gpa_ptr(a);
    return page_user(a, write) ? gptr(a) : 0;          /* V86 mode: linear is what DOS programs take for physical */
}
static u32 prd_at, prd_buf, prd_left;                 /* the PRD table's next entry, the piece in use */
static int prd_last;
static int dma_copy(u8 *b, u32 n, int to_guest)       /* 0 done, 1 the table ended first, -1 no memory there */
{
    while (n) {
        if (!prd_left) {
            u32 e[2];
            if (prd_last) return 1;
            for (int i = 0; i < 2; i++) {
                u8 *p = dma_ptr(prd_at + (u32)i * 4, 0);
                if (!p) return -1;
                e[i] = *(u32 *)p;
            }
            prd_at += 8;
            prd_buf = e[0] & ~1u;
            prd_left = e[1] & 0xFFFE;
            if (!prd_left) prd_left = 65536;
            prd_last = e[1] >> 31;
        }
        u32 k = 4096 - (prd_buf & 4095);
        if (k > prd_left) k = prd_left;
        if (k > n) k = n;
        u8 *p = dma_ptr(prd_buf, to_guest);
        if (!p) return -1;
        if (to_guest) memcpy(p, b, k); else memcpy(b, p, k);
        b += k; n -= k; prd_buf += k; prd_left -= k;
    }
    return 0;
}

static void irq(void) { if (!(dctl & 2)) { ide_bm_irq(0); vpic_raise(IRQ); } }
static void ready(void) { phase = PH_IDLE; err = 0; status = ST_DRDY | ST_DSC; }
static void done(void) { ready(); irq(); }
static void fail(u8 e)
{
    ILOG("ide: failed, error %02x\n", e);
    phase = PH_IDLE; err = e; status = ST_DRDY | ST_DSC | ST_ERR;
    irq();
}
static void reset(void)
{
    phase = PH_IDLE; multi = 0; pci.bm[0].st &= (u8)~BM_ACTIVE;
    nsect = 1; sect = 1; cyl_lo = cyl_hi = 0; dh = 0xA0;
    err = 1; status = ST_DRDY | ST_DSC;
}

static void decide(void)
{
    if (on >= 0) return;
    on = ide_on();
    if (!on) {
        if (!strstr(cmdline, "ide=off") && !disk_on_a && disk_sectors > MAX_LBA28) kprintf("ide: C:'s disk is over 128 GiB: not shown (INT 13h only)\n");
        return;
    }
    if (strstr(cmdline, "idelog")) ilog = 3000;
    buf = phys_try_alloc(BUFS * 512);
    if (!buf) { on = 0; kprintf("ide: no memory for the hard disk's channel: off\n"); return; }
    kprintf("ide: the guest touched the IDE channel at 1F0h: C:'s disk, %u sectors\n", disk_sectors);
    reset();
}

/* The sector address in the registers, or ~0u: there's no such sector. */
static u32 get_addr(void)
{
    if (dh & 0x40) return (u32)(dh & 15) << 24 | (u32)cyl_hi << 16 | (u32)cyl_lo << 8 | sect;
    u32 c = (u32)cyl_hi << 8 | cyl_lo, h = dh & 15;
    if (!sect || sect > spt || h >= heads) return ~0u;
    return (c * heads + h) * spt + sect - 1;
}
static void set_addr(u32 a)
{
    if (dh & 0x40) {
        sect = (u8)a; cyl_lo = (u8)(a >> 8); cyl_hi = (u8)(a >> 16); dh = (dh & 0xF0) | ((a >> 24) & 15);
        return;
    }
    u32 c = a / (heads * spt);
    sect = (u8)(a % spt + 1); dh = (u8)((dh & 0xF0) | (a / spt % heads));
    cyl_lo = (u8)c; cyl_hi = (u8)(c >> 8);
}

/* ---------------- data blocks ---------------- */
static void bad_sector(u32 a, u32 not_done, u8 e)    /* the registers say where it stopped */
{
    set_addr(a); nsect = (u8)not_done;
    fail(e);
}
static void next_in(u32 per)                         /* reads: the next block for the guest, up to per sectors */
{
    if (buf_pos >= buf_len) {
        u32 n = rd_left > BUFS ? BUFS : rd_left;
        if (disk_read(rd_next, n, buf)) {            /* sector by sector: the good ones still count */
            u32 k = 0;
            while (k < n && !disk_read(rd_next + k, 1, buf + k * 512)) k++;
            if (!k) { bad_sector(rd_next, left, ER_UNC); return; }
            n = k;
        }
        rd_next += n; rd_left -= n;
        buf_len = n * 512; buf_pos = 0;
    }
    blk = left < per ? left : per;
    u32 have = (buf_len - buf_pos) / 512;
    if (blk > have) {                                /* a block across buf's end (or a bad sector): all of it at the front */
        u32 more = blk - have;
        memmove(buf, buf + buf_pos, have * 512);
        for (u32 i = 0; i < more; i++)
            if (disk_read(rd_next + i, 1, buf + (have + i) * 512)) { bad_sector(rd_next + i, left - have - i, ER_UNC); return; }
        rd_next += more; rd_left -= more;
        buf_pos = 0; buf_len = blk * 512;
    }
    blk_bytes = blk * 512;
    set_addr(lba + blk - 1); nsect = (u8)(left - blk);
    phase = PH_IN; status = ST_DRDY | ST_DSC | ST_DRQ;
    irq();
}
static u32 per;                                      /* sectors per DRQ block of this command */
static void next_out(void)
{
    blk = left < per ? left : per;
    blk_bytes = blk * 512; buf_pos = 0;
    phase = PH_OUT; status = ST_DRDY | ST_DSC | ST_DRQ;
}
static void block_in_done(void)
{
    if (identify) { identify = 0; ready(); return; }
    lba += blk; left -= blk;
    if (left) next_in(per); else ready();            /* (no IRQ after the last block of a read) */
}
static void block_out_done(void)
{
    u32 k = 0;
    if (disk_write(lba, blk, buf)) {
        while (k < blk && !disk_write(lba + k, 1, buf + k * 512)) k++;
        if (k < blk) {
            if (kdos_on) kdos_disk_written();
            bad_sector(lba + k, left - k, ER_ABRT);
            status |= ST_DF;
            return;
        }
    }
    if (kdos_on) kdos_disk_written();
    set_addr(lba + blk - 1); nsect = (u8)(left - blk);
    lba += blk; left -= blk;
    if (left) next_out(); else ready();
    irq();
}

/* A DMA command and a started bus master: all of it now, through the guest's
   PRD table. */
static void dma_run(void)
{
    if (phase != PH_DMA || !(pci.bm[0].cmd & 1) || !(pci.bm[0].st & BM_ACTIVE) || !(pci.cmd & 4)) return;
    if (!!(pci.bm[0].cmd & 8) != !dma_out) return;    /* the other direction: nothing moves */
    int wrote = 0;
    prd_at = pci.bm[0].prdt & ~3u; prd_left = 0; prd_last = 0;
    while (left) {
        u32 n = left > BUFS ? BUFS : left, k = 0;
        int e = 0, bad = 0;
        if (dma_out) e = dma_copy(buf, n * 512, 0);
        else if (disk_read(lba, n, buf)) {            /* sector by sector: the good ones still count */
            while (k < n && !disk_read(lba + k, 1, buf + k * 512)) k++;
            bad = k < n; n = k;
        }
        if (!e && !dma_out && n) e = dma_copy(buf, n * 512, 1);
        if (e > 0) {                                  /* the table is shorter than the command: the drive goes on waiting */
            ILOG("ide: DMA: the PRD table ended with %u sectors to go\n", left);
            pci.bm[0].st &= (u8)~BM_ACTIVE;
            break;
        }
        if (e < 0) {
            ILOG("ide: DMA: no memory at %x\n", prd_left ? prd_buf : prd_at);
            pci.bm[0].st = (u8)((pci.bm[0].st & ~BM_ACTIVE) | BM_ERROR);
            bad_sector(lba, left, ER_ABRT);
            break;
        }
        if (dma_out) {
            wrote = 1;
            if (disk_write(lba, n, buf)) {
                while (k < n && !disk_write(lba + k, 1, buf + k * 512)) k++;
                if (k < n) { pci.bm[0].st &= (u8)~BM_ACTIVE; bad_sector(lba + k, left - k, ER_ABRT); status |= ST_DF; break; }
            }
        }
        lba += n; left -= n;
        if (bad) { pci.bm[0].st &= (u8)~BM_ACTIVE; bad_sector(lba, left, ER_UNC); break; }
        if (!left) {
            set_addr(lba - 1); nsect = 0;
            if (prd_last && !prd_left) pci.bm[0].st &= (u8)~BM_ACTIVE;    /* (a longer table: still active) */
            done();
        }
    }
    if (wrote && kdos_on) kdos_disk_written();
}

/* The bus master's ports: 8 per channel. */
int ide_bm_port(u16 port, int size, int write, u32 *val)
{
    if (!ide_pci_on() || !(pci.cmd & 1) || (u16)(port - pci.bar) >= 16) return 0;
    decide();
    int off = port - pci.bar, ch = off >> 3;
    u32 v = 0;
    if (write && (off & 7) == 4 && size == 4) { pci.bm[ch].prdt = *val & ~3u; return 1; }
    for (int i = 0; i < size; i++) {
        int o = (off & 7) + i;
        u8 b = (u8)(*val >> (8 * i));
        if (o > 7) break;
        if (!write) {
            b = o == 0 ? pci.bm[ch].cmd : o == 2 ? pci.bm[ch].st : o >= 4 ? (u8)(pci.bm[ch].prdt >> (8 * (o - 4))) : 0;
            v |= (u32)b << (8 * i);
        } else if (o == 0) {
            u8 was = pci.bm[ch].cmd;
            pci.bm[ch].cmd = b & 9;
            if (!(b & 1)) pci.bm[ch].st &= (u8)~BM_ACTIVE;
            else if (!(was & 1)) { pci.bm[ch].st |= BM_ACTIVE; if (!ch) dma_run(); }
        } else if (o == 2) pci.bm[ch].st = (u8)((b & 0x60) | (pci.bm[ch].st & ~(b & 6) & 7));   /* bits 1, 2: written 1, cleared */
        else if (o >= 4) pci.bm[ch].prdt = (pci.bm[ch].prdt & ~(0xFFu << (8 * (o - 4)))) | (u32)(o == 4 ? b & ~3 : b) << (8 * (o - 4));
    }
    if (!write) *val = v;
    return 1;
}

/* ---------------- commands ---------------- */
static void id_string(u16 *w, int at, int words, const char *s)
{
    for (int i = 0; i < words * 2; i++) {
        char c = *s ? *s++ : ' ';
        ((u8 *)&w[at + i / 2])[(i & 1) ^ 1] = (u8)c;  /* the first character in the high byte */
    }
}
static void do_identify(void)
{
    u16 *w = (u16 *)buf;
    u32 c = disk_sectors / (HEADS * SPT);
    if (c > 16383) c = 16383;
    if (!c) c = 1;
    memset(buf, 0, 512);
    w[0] = 0x0040;                                    /* ATA, a fixed disk */
    w[1] = (u16)c; w[3] = HEADS; w[4] = SPT * 512; w[5] = 512; w[6] = SPT;
    id_string(w, 10, 10, "VMDOSHD1");
    w[20] = 3; w[21] = 128;                           /* a cache of 64 KiB */
    id_string(w, 23, 4, "1.00");
    id_string(w, 27, 20, "VMDOS VIRTUAL HARD DISK");
    w[47] = 0x8010;                                   /* up to 16 sectors per block */
    w[48] = 1;                                        /* 32-bit data port */
    int dma = ide_pci_on();
    w[49] = dma ? 0x0B00 : 0x0A00;                    /* LBA, IORDY, DMA */
    w[51] = 0x0200;
    w[53] = 0x0003;                                   /* words 54-58 and 64-70 valid */
    u32 cc = disk_sectors / (heads * spt);
    if (cc > 65535) cc = 65535;
    u32 cap = cc * heads * spt;
    w[54] = (u16)cc; w[55] = (u16)heads; w[56] = (u16)spt;
    w[57] = (u16)cap; w[58] = (u16)(cap >> 16);
    if (multi) w[59] = (u16)(0x100 | multi);
    w[60] = (u16)disk_sectors; w[61] = (u16)(disk_sectors >> 16);
    w[64] = 0x0003;                                   /* PIO 3, 4 */
    if (dma) { w[63] = (u16)(0x0007 | (xfer_mode >= 0x20 ? 0x100 << (xfer_mode & 3) : 0)); w[65] = w[66] = 120; }   /* multiword DMA 0-2, the one chosen */
    w[67] = w[68] = 120;
    w[80] = 0x001E;                                   /* ATA-1 to ATA/ATAPI-4 */
    w[82] = 0x0060;                                   /* write cache, read ahead */
    w[83] = 0x5000; w[84] = 0x4000;                   /* FLUSH CACHE */
    w[85] = 0x0060; w[86] = 0x1000; w[87] = 0x4000;
    identify = 1; blk = 1; blk_bytes = 512; buf_pos = 0; buf_len = 512;
    phase = PH_IN; err = 0; status = ST_DRDY | ST_DSC | ST_DRQ;
    irq();
}

static void command(u8 c)
{
    int slave = dh & 0x10;
    if (slave && c != 0x90) return;                   /* no second drive */
    ILOG("ide: command %02x, features %02x, count %02x, %s %02x %02x %02x %02x\n", c, feat, nsect,
         dh & 0x40 ? "LBA" : "CHS", dh & 15, cyl_hi, cyl_lo, sect);
    phase = PH_IDLE; identify = 0; err = 0;
    if (c >= 0x10 && c <= 0x1F) { cyl_lo = cyl_hi = 0; done(); return; }          /* RECALIBRATE */
    if (c >= 0x70 && c <= 0x7F) { if (get_addr() < disk_sectors) done(); else fail(ER_IDNF); return; }   /* SEEK */
    switch (c) {
    case 0x20: case 0x21: case 0xC4:                  /* READ SECTORS, READ MULTIPLE */
    case 0x30: case 0x31: case 0x3C: case 0xC5:       /* WRITE SECTORS, WRITE VERIFY, WRITE MULTIPLE */
    case 0x40: case 0x41: {                           /* READ VERIFY */
        u32 a = get_addr(), n = nsect ? nsect : 256;
        if ((c == 0xC4 || c == 0xC5) && !multi) { fail(ER_ABRT); return; }
        if (a >= disk_sectors || n > disk_sectors - a) { fail(ER_IDNF); return; }   /* all of it or nothing */
        per = c == 0xC4 || c == 0xC5 ? multi : 1;
        lba = a; left = n;
        if (c == 0x40 || c == 0x41) {
            for (u32 i = 0; i < n; i++) if (disk_read(a + i, 1, buf)) { bad_sector(a + i, n - i, ER_UNC); return; }
            set_addr(a + n - 1); nsect = 0;
            done();
        } else if (c < 0x30 || c == 0xC4) {
            rd_next = a; rd_left = n; buf_len = buf_pos = 0;
            next_in(per);
        } else next_out();                            /* (no IRQ for the first block) */
        return; }
    case 0xC8: case 0xC9: case 0xCA: case 0xCB: {     /* READ DMA, WRITE DMA */
        u32 a = get_addr(), n = nsect ? nsect : 256;
        if (!ide_pci_on()) { fail(ER_ABRT); return; }
        if (a >= disk_sectors || n > disk_sectors - a) { fail(ER_IDNF); return; }
        lba = a; left = n; dma_out = c >= 0xCA;
        phase = PH_DMA; status = ST_DRDY | ST_DSC | ST_DRQ;
        dma_run();                                    /* (when the bus master was started first) */
        return; }
    case 0x90: phase = PH_IDLE; reset(); irq(); return;                            /* EXECUTE DEVICE DIAGNOSTIC */
    case 0x91:                                        /* INITIALIZE DEVICE PARAMETERS */
        if (!nsect) { fail(ER_ABRT); return; }
        heads = (dh & 15) + 1u; spt = nsect;
        done();
        return;
    case 0xC6:                                        /* SET MULTIPLE MODE */
        if (nsect > 16 || (nsect & (nsect - 1))) { multi = 0; fail(ER_ABRT); return; }
        multi = nsect;
        done();
        return;
    case 0xEC: do_identify(); return;                 /* IDENTIFY DEVICE */
    case 0xEF:                                        /* SET FEATURES */
        if (feat == 0x03) {                           /* transfer mode: PIO, multiword DMA */
            if (nsect <= 1 || (nsect >= 8 && nsect <= 12)) { done(); return; }
            if (!ide_pci_on() || nsect < 0x20 || nsect > 0x22) { fail(ER_ABRT); return; }
            xfer_mode = nsect;
            done();
            return;
        }
        if (feat == 0x02 || feat == 0x82 || feat == 0x55 || feat == 0xAA || feat == 0x66 || feat == 0xCC) done();
        else fail(ER_ABRT);
        return;
    case 0xE7: disk_flush(); done(); return;          /* FLUSH CACHE */
    case 0xE0: case 0xE2: case 0xE6: case 0x94: case 0x96: case 0x99:               /* STANDBY, SLEEP: the power may go next */
        disk_flush(); done(); return;
    case 0xE1: case 0xE3: case 0x95: case 0x97: done(); return;                     /* IDLE */
    case 0xE5: case 0x98: nsect = 0xFF; done(); return;                             /* CHECK POWER MODE: active */
    }
    fail(ER_ABRT);
}

/* ---------------- the ports ---------------- */
static u32 data_in(int sz)
{
    u32 v = 0;
    if (phase != PH_IN) return 0xFFFFFFFFu >> (32 - 8 * sz);
    for (int i = 0; i < sz && blk_bytes; i++, blk_bytes--) v |= (u32)buf[buf_pos++] << (8 * i);
    if (!blk_bytes) block_in_done();
    return v;
}
static void data_out(u32 v, int sz)
{
    if (phase != PH_OUT) return;
    for (int i = 0; i < sz && blk_bytes; i++, blk_bytes--) buf[buf_pos++] = (u8)(v >> (8 * i));
    if (!blk_bytes) block_out_done();
}

int ide_port(u16 port, int size, int write, u32 *val)
{
    if (!((u32)(port - BASE) < 8u || port == CTRL)) return 0;
    decide();
    if (!on) return 0;
    if (port == BASE) {
        if (dh & 0x10) { if (!write) *val = 0xFFFFFFFFu >> (32 - 8 * size); }
        else if (write) data_out(*val, size);
        else *val = data_in(size);
        return 1;
    }
    if (size > 1) {                                   /* a wider access to the registers: bytes */
        u32 v = 0;
        for (int i = 0; i < size; i++) {
            u32 b = write ? (*val >> (8 * i)) & 0xFF : 0xFF;
            u16 p = (u16)(port + i);
            if (p == CTRL || p < BASE + 8) ide_port(p, 1, write, &b);
            v |= (b & 0xFF) << (8 * i);
        }
        if (!write) *val = v;
        return 1;
    }
    u8 v = (u8)*val;
    if (write) {
        if (port != CTRL && (dctl & 4)) return 1;     /* held in reset */
        switch (port) {
        case BASE + 1: feat = v; break;
        case BASE + 2: nsect = v; break;
        case BASE + 3: sect = v; break;
        case BASE + 4: cyl_lo = v; break;
        case BASE + 5: cyl_hi = v; break;
        case BASE + 6: dh = v | 0xA0; break;
        case BASE + 7: command(v); break;
        case CTRL:
            if ((v & 4) && !(dctl & 4)) { ILOG("ide: soft reset\n"); reset(); }
            dctl = v;
            break;
        }
        return 1;
    }
    switch (port) {
    case BASE + 1: v = err; break;
    case BASE + 2: v = nsect; break;
    case BASE + 3: v = sect; break;
    case BASE + 4: v = cyl_lo; break;
    case BASE + 5: v = cyl_hi; break;
    case BASE + 6: v = dh; break;
    case BASE + 7: case CTRL:
        v = dctl & 4 ? ST_BSY : dh & 0x10 ? 0 : status;   /* (0: no second drive) */
        break;
    }
    *val = v;
    return 1;
}

/* bios_init: the guest starts again. */
void ide_reset(void)
{
    int atapi_on(void);
    dctl = 0; heads = HEADS; spt = SPT; identify = 0;
    memset(&pci, 0, sizeof pci);                      /* the PCI function as a PC's BIOS leaves it */
    pci.cmd = 5; pci.latency = 0x40; pci.bar = BM_DEFAULT;
    pci.tim[0] = 0xA307; pci.tim[1] = atapi_on() ? 0xA307 : 0;
    pci.bm[0].st = 0x20;                              /* drive 0 does DMA */
    xfer_mode = 0x22;
    if (on > 0) reset();
}
