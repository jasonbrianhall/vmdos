/* Drive C: (BIOS disk 80h). Two backends:
   - a FAT partition on a real disk (any of the disk drivers, blk_*.c(pp):
     SATA/AHCI, IDE, virtio-blk, NVMe, Hyper-V SCSI, USB mass storage): the default when one
     holds KERNEL.SYS, so a vmdos ESP prepared by "make esp" (or by hand)
     is C: and changes are kept. DOS sees a virtual disk: sector 0 is a
     made-up MBR with that one partition (GPT disks too), the partition's
     sectors are the real ones, everything else reads as zeros and can't
     be written, so other partitions are safe. On an MBR disk the FAT
     logical partitions after C: come too (logical=0 on the command line
     leaves them out): the made-up MBR gets an extended partition whose
     EBRs (made up, at the real ones' places) chain just those, so DOS
     gives them D:, E: ... at boot; their sectors are the real ones.
   - the RAM disk (dos.img as a boot module): with c=ram, or when no disk
     partition qualifies. Changes are lost at power-off. A floppy-sized
     dos.img (a 1.44M image, say) is drive A: instead, and there is no
     C: (disk_on_a); vmdos boots from A:.
   vmdos.efi passes esp=LBA and espsig= (the partition it was started from),
   which is preferred over others. */
#include "kernel.h"
#include "blk.h"

void usb_kick_ports(void);

/* The disk drivers, in the order their disks are numbered. The hotplug
   ones (USB) last: their disks are taken in as they turn up. */
static const struct blk_driver *const drivers[] = { &blk_ahci, &blk_ide, &blk_virtio, &blk_nvme, &blk_storvsc };
static const struct blk_driver *const hot = &blk_usb;

/* The real disks, 512-byte sectors: a driver and its disk number. */
#define MAX_DEVS 16
static struct { const struct blk_driver *drv; int idx; u64 sectors; const char *name; int wrote; } dev[MAX_DEVS];   /* wrote: since its last flush */
static int n_dev;

u32 disk_sectors;                     /* size DOS sees (0: no C:) */
int disk_on_a;                        /* no C:; the RAM disk is A: */
static int on_dev, cdev;              /* C: is on dev[cdev] */
static int usb_seen;                  /* hotplug (USB) disks taken into dev[] */
static const char *dev_kind(int d) { return dev[d].drv->kind; }
static u32 pstart, psize;
static u8 vmbr[512];
/* The logical partitions DOS sees as well (on dev[cdev], after C:), and
   the made-up EBRs that chain them (ebr_lba[i]: where EBR i reads). */
#define MAX_LOG 8
static int n_log;
static struct { u32 start, size; } lg[MAX_LOG];
static u32 ebr_lba[MAX_LOG];
static u8 vebr[MAX_LOG][512];

/* Where sector lba is: 0 the MBR or a sector outside every partition
   (zeros), 1 a made-up EBR (*i), 2 in C: or a logical partition; *run:
   how many sectors from lba are the same kind. */
static int where(u32 lba, u32 *run, int *i)
{
    u32 next = ~0u;
    if (lba >= pstart && lba - pstart < psize) { *run = psize - (lba - pstart); return 2; }
    if (lba < pstart) next = pstart;
    for (int k = 0; k < n_log; k++) {
        if (lba >= lg[k].start && lba - lg[k].start < lg[k].size) { *run = lg[k].size - (lba - lg[k].start); return 2; }
        if (lba == ebr_lba[k]) { *run = 1; *i = k; return 1; }
        if (lg[k].start > lba && lg[k].start < next) next = lg[k].start;
        if (ebr_lba[k] > lba && ebr_lba[k] < next) next = ebr_lba[k];
    }
    *run = next - lba;
    return 0;
}
static u8 *bounce;                    /* 64 KiB, identity-mapped, for drivers that DMA */
#define BOUNCE_SECS 128

static int dev_rw(int d, u64 lba, u32 n, void *buf, int write)
{
    const struct blk_driver *k = dev[d].drv;
    if (write) dev[d].wrote = 1;
    if (!k->dma) return k->rw(dev[d].idx, lba, n, buf, write);   /* PIO, or the driver copies: any buffer */
    if (write) memcpy(bounce, buf, n * 512);
    if (k->rw(dev[d].idx, lba, n, bounce, write)) return -1;
    if (!write) memcpy(buf, bounce, n * 512);
    return 0;
}

/* Hotplug disks that turned up since the last look, into dev[]: returns the first one's index. */
static int take_hot(void)
{
    int first = n_dev;
    while (usb_seen < hot->count() && n_dev < MAX_DEVS) {
        int i = usb_seen++, d = n_dev++;
        dev[d].drv = hot; dev[d].idx = i; dev[d].sectors = hot->sectors(i); dev[d].name = hot->name(i);
    }
    return first;
}

/* Raw reads from dev[probe_disk] while probing. */
static int probe_disk;
static int probe_rd(u32 lba, u32 n, void *buf)
{
    for (u32 i = 0; i < n; i += BOUNCE_SECS) {
        u32 k = n - i < BOUNCE_SECS ? n - i : BOUNCE_SECS;
        if (dev_rw(probe_disk, lba + i, k, (u8 *)buf + i * 512, 0)) return -1;
    }
    return 0;
}

/* ---- the cache, for C: on a real disk ----
   DOS asks for one sector at a time (a file read in small pieces, every
   FAT and directory sector), and each request was a disk command of its
   own. Reads load 64 sectors (32 KiB, aligned to the partition start) at
   once and serve the rest from memory. diskcache=MB sizes the read cache
   (0: off). Not given: all the RAM above 4 GiB if there's at least the
   share below would be, else that share, an eighth of the free RAM
   (8-512 MiB); never more than C: and the partitions after it hold.

   Where it lives: RAM above 4 GiB first (PAE; a 64 GiB machine can give it
   tens of GiB), seen through a 2 MiB window (cpu.c's kmap_window) whose 64
   slots each show one line, slot = line % 64. That keeps the heap below
   4 GiB (XMS, EMS, DPMI, VMHV's VM) as it was. Whatever RAM above 4 GiB
   doesn't cover comes from the heap: at most half of what's free (XMS,
   EMS and DPMI are sized after it, from what's left). The bookkeeping (about 28 bytes a line: 21 MiB for
   24 GiB) is in the heap too, at most an eighth of it.

   Lines are found through a hash on their first sector and replaced least
   recently used first (a doubly linked list): constant time however big
   the cache is. A big cache (CACHE_BIG and up) keeps big reads too (a
   game loading its data, a second time from memory); a small one lets
   them go straight to the disk, where they'd only push out everything
   else.

   Writes are written back later: they go into the cached copy and into
   the write cache, and DOS goes on at once, so a game saving doesn't
   stand still while a slow USB stick takes its time. The write cache goes
   out to the disk a run of contiguous sectors (up to 64 KiB, one disk
   command) at a time, in disk order: whenever DOS is idle (waiting for a
   key, INT 28h, INT 2Fh AX=1680h), and from the timer once writes have
   stopped for WB_QUIET ms (or the oldest has waited WB_MAX_AGE ms).
   Where the driver can (blk.h's wstart: a USB stick on xHCI), a run goes
   out in the background: the command is handed to the controller and
   vmdos goes on, DOS and its sound too, while the stick takes its time;
   the timer looks for the end of it. Otherwise DOS stands still for each
   run, so the timer starts one every WB_GAP ms only. Everything goes
   out at once (DOS waiting) only when the cache is full (as much as the
   new write needs room for), before a restart and when vmdos stops.
   wcache=MB sizes it (at most 64; 0: every write straight to the disk;
   not given: 1/64 of the free RAM, 4-32 MiB). It stays below 4 GiB: it's small, and the timer reads it. */
#define LINE 64                                   /* sectors a cache line */
#define LINE_BYTES (LINE * 512)
#define NIL 0xFFFFFFFFu
#define AUTO 0xFFFFFFFFu                          /* diskcache= / wcache= not given: chosen here */
#define AUTO_MIN 8                                /* MiB: diskcache's share below 4 GiB when not given */
#define AUTO_MAX 512
#define CACHE_BIG 4096                            /* lines (128 MiB): big reads are cached too */
#define WSLOTS 64                                 /* lines the window shows at once (2 MiB) */
#define RUN_MAX BOUNCE_SECS                       /* sectors a write-back command */
#define WB_QUIET 250                              /* ms without writes before the timer writes back */
#define WB_MAX_AGE 2000                           /* ms the oldest write waits at most (writes going on) */
#define WB_TRIES 5                                /* a failed write-back is tried this often */
#define WB_GAP 10                                 /* ms between timer write-backs */
static struct cline { u32 lba, n, prev, next, hnext; } *lines;   /* lba NIL: empty */
static u32 n_lines, lru_head = NIL, lru_tail = NIL;              /* most / least recently used */
static u32 st_hit, st_load, st_direct;           /* line hits, lines loaded, sectors read past the cache (VMCACHE, debug=1) */
static u32 st_used;                              /* lines holding something */
static u32 *hbuck, hmask;                         /* hash buckets (line indexes), their number - 1 */
#define MAX_CHUNKS 40
static struct { u32 first, count; u64 phys; u8 *low; } chunk[MAX_CHUNKS];   /* where lines' data is */
static int n_chunks;
static u32 high_lines;                            /* how many are above 4 GiB */
static u64 *wpte;                                 /* the window's page table */
static u8 *wbase;
static u32 wtag[WSLOTS];                          /* line + 1 each slot shows (0: none) */
static u8 *run;                                   /* a write-back run, put together */
static u32 wb_cap, wb_n, wb_mask;                 /* sectors it holds at most, holds now; hash buckets - 1 */
static u32 *wb_lba;                               /* a slot's sector (~0: free) */
static int *wb_next, *wb_head, wb_free;           /* hash chains and the free list; buckets */
static u32 *wb_live, *wb_pos;                     /* the slots in use, packed; a slot's place there */
static u8 *wb_data;
static u32 wb_last, wb_first, wb_ran, wb_cursor;  /* last write; when the oldest went in; last timer run; next sector in order */
static int flushing, in_io;
static int wb_fails;                              /* foreground write-backs that failed in a row */
static int wb_lost;                               /* a write DOS was told was done has failed: the next one says so */
static int fl_on, async_off;                      /* a run under way in the background (blk.h's wstart); that failed once */
static u32 fl_lba, fl_n, fl_again[RUN_MAX / 32];  /* its sectors; those written again meanwhile (kept) */

static int dev_io(u32 lba, u32 n, void *buf, int write)  /* any length, through the bounce buffer */
{
    u8 *b = buf;
    while (n) {
        u32 k = n < BOUNCE_SECS ? n : BOUNCE_SECS;
        if (dev_rw(cdev, lba, k, b, write)) return -1;
        lba += k; n -= k; b += k * 512;
    }
    return 0;
}

static u32 cmd_mb(const char *key, u32 def, u32 max)
{
    const char *o = strstr(cmdline, key);
    if (!o) return def;
    u32 mb = 0;
    for (o += strlen(key); *o >= '0' && *o <= '9'; o++) mb = mb < 100000000u ? mb * 10 + (u32)(*o - '0') : mb;
    return mb > max ? max : mb;
}

/* Line i's 32 KiB, where the CPU can get at it: until the next
   line_data() call (a line above 4 GiB shares its window slot with others). */
static u8 *line_data(u32 i)
{
    int c = 0;
    while (c + 1 < n_chunks && i >= chunk[c + 1].first) c++;
    u32 k = i - chunk[c].first;
    if (chunk[c].low) return chunk[c].low + k * LINE_BYTES;
    u32 s = i % WSLOTS;
    u8 *p = wbase + s * LINE_BYTES;
    if (wtag[s] != i + 1) {
        u64 ph = chunk[c].phys + (u64)k * LINE_BYTES;
        volatile u32 *e = (volatile u32 *)&wpte[s * (LINE_BYTES / 4096)];
        for (u32 j = 0; j < LINE_BYTES / 4096; j++) {
            u64 v = (ph + j * 4096) | 3;
            e[2 * j + 1] = (u32)(v >> 32);                /* high half first: never a half-new entry that's present and wrong */
            e[2 * j] = (u32)v;
            __asm__ volatile("invlpg (%0)" :: "r"(p + j * 4096) : "memory");
        }
        wtag[s] = i + 1;
    }
    return p;
}

static void cache_init(void)
{
    u32 mb = cmd_mb("diskcache=", AUTO, 1u << 20), wmb = cmd_mb("wcache=", AUTO, 64);
    u32 free_mb = phys_free() >> 20, asked = mb;
    run = phys_try_alloc(RUN_MAX * 512);

    /* how many: what was asked (or AUTO_*), what RAM there is above 4 GiB,
       and below it at most half the free RAM (XMS, sized after this, gets
       less); never more than the partitions it caches hold; the
       bookkeeping at most an eighth of the heap */
    u32 lo_max = free_mb / 2;                                       /* MiB */
    u64 hi_room = 0;
    u32 wlin = 0;
    if (mb && phys_high_avail() >= LINE_BYTES && (wpte = kmap_window(&wlin)) != 0) {
        wbase = (u8 *)(uintptr_t)wlin;
        hi_room = phys_high_avail() / LINE_BYTES;
    }
    if (mb == AUTO) {                                               /* all the RAM above 4 GiB, else a share below */
        u32 share = free_mb / 8;
        if (share < AUTO_MIN) share = AUTO_MIN;
        if (share > AUTO_MAX) share = AUTO_MAX;
        u32 hi_mb = hi_room / 32 > (1u << 20) ? 1u << 20 : (u32)(hi_room / 32);
        mb = hi_mb >= share ? hi_mb : hi_mb + share;
    }
    u32 want = mb * 32;                                             /* 32 KiB lines */
    u64 secs = psize;
    for (int k = 0; k < n_log; k++) secs += lg[k].size;
    u32 disk_lines = (u32)(secs / LINE) + 1 + (u32)n_log;           /* every line C: and the rest can fill */
    if (want > disk_lines) want = disk_lines;
    u32 fit = want;
    u32 per = sizeof *lines + 2 * sizeof *hbuck, meta_max = phys_spare() / 8 / per;
    if (want > meta_max) want = meta_max;
    u32 hi_want = hi_room < want ? (u32)hi_room : want;
    u32 lo_want = want - hi_want < lo_max * 32 ? want - hi_want : lo_max * 32;
    u32 total = hi_want + lo_want;

    if (total) {
        u32 nb = 1;
        while (nb < total) nb <<= 1;
        lines = phys_try_alloc(total * sizeof *lines);
        hbuck = phys_try_alloc(nb * sizeof *hbuck);
        if (!lines || !hbuck) total = 0;
        hmask = nb - 1;
        for (u32 i = 0; i < nb && total; i++) hbuck[i] = NIL;
    }
    u32 got = 0;
    while (total && got < hi_want && n_chunks < MAX_CHUNKS - 1) {   /* (one left for the low part) */
        u64 len, p = phys_high_grab((u64)(hi_want - got) * LINE_BYTES, LINE_BYTES, &len);
        if (!p) break;
        chunk[n_chunks].first = got; chunk[n_chunks].count = (u32)(len / LINE_BYTES);
        chunk[n_chunks].phys = p; chunk[n_chunks].low = 0;
        got += chunk[n_chunks++].count;
    }
    high_lines = got;
    if (total && got < total) {                                     /* the rest below 4 GiB, contiguous: halved till it fits */
        u32 lo = total - got < lo_max * 32 ? total - got : lo_max * 32;
        u8 *m = 0;
        while (lo && !(m = phys_try_alloc(lo * LINE_BYTES))) lo /= 2;
        if (m) {
            chunk[n_chunks].first = got; chunk[n_chunks].count = lo;
            chunk[n_chunks].phys = (u32)(uintptr_t)m; chunk[n_chunks++].low = m;
            got += lo;
        }
    }
    n_lines = total ? got : 0;
    for (u32 i = 0; i < n_lines; i++) {                             /* all empty, in a row from head to tail */
        lines[i].lba = NIL; lines[i].hnext = NIL;
        lines[i].prev = i ? i - 1 : NIL;
        lines[i].next = i + 1 < n_lines ? i + 1 : NIL;
    }
    if (n_lines) { lru_head = 0; lru_tail = n_lines - 1; }

    if (wmb == AUTO) {                                              /* 1/64 of the free RAM, 4-32 MiB */
        wmb = free_mb / 64;
        if (wmb < 4) wmb = 4;
        if (wmb > 32) wmb = 32;
    }
    if (wmb * 4 > phys_free() >> 20) wmb = phys_free() >> 22;       /* at most a quarter of what's left */
    if (wmb && run) {
        u32 cap = wmb * 2048, nb = 1;
        while (nb < cap) nb <<= 1;
        wb_lba = phys_try_alloc(cap * sizeof *wb_lba);
        wb_next = phys_try_alloc(cap * sizeof *wb_next);
        wb_live = phys_try_alloc(cap * sizeof *wb_live);
        wb_pos = phys_try_alloc(cap * sizeof *wb_pos);
        wb_head = phys_try_alloc(nb * sizeof *wb_head);
        wb_data = phys_try_alloc(cap * 512);
        if (wb_lba && wb_next && wb_live && wb_pos && wb_head && wb_data) {
            wb_cap = cap; wb_mask = nb - 1;
            for (u32 i = 0; i < nb; i++) wb_head[i] = -1;
            for (u32 i = 0; i < cap; i++) { wb_lba[i] = ~0u; wb_next[i] = i + 1 < cap ? (int)i + 1 : -1; }
            wb_free = 0;
        }
    }
    kprintf("disk: cache %u MiB (%u MiB of it above 4 GiB), write-back %u MiB\n", n_lines / 32, high_lines / 32, wb_cap / 2048);
    if (asked != AUTO && n_lines < fit) kprintf("disk: diskcache=%u asked for more than there is room for\n", asked);
}

/* ---- the write cache: sectors by LBA (a hash with chains) ---- */
static int wb_find(u32 lba)
{
    for (int i = wb_head[lba & wb_mask]; i >= 0; i = wb_next[i]) if (wb_lba[i] == lba) return i;
    return -1;
}

static void wb_put(u32 lba, const u8 *s)          /* a slot must be free if lba isn't in yet */
{
    int i = wb_find(lba);
    if (i < 0) {
        i = wb_free;
        wb_free = wb_next[i];
        wb_lba[i] = lba;
        wb_next[i] = wb_head[lba & wb_mask];
        wb_head[lba & wb_mask] = i;
        if (!wb_n) wb_first = ticks;
        wb_pos[i] = wb_n;
        wb_live[wb_n++] = (u32)i;
    }
    if (fl_on && lba - fl_lba < fl_n) fl_again[(lba - fl_lba) / 32] |= 1u << ((lba - fl_lba) % 32);   /* newer than what's going out */
    memcpy(wb_data + (u32)i * 512, s, 512);
}

static void wb_drop(u32 lba)
{
    int *pp = &wb_head[lba & wb_mask];
    for (int i = *pp; i >= 0; pp = &wb_next[i], i = *pp)
        if (wb_lba[i] == lba) {
            *pp = wb_next[i];
            wb_lba[i] = ~0u;
            wb_next[i] = wb_free;
            wb_free = i;
            u32 last = wb_live[--wb_n];                  /* the last one in use takes its place */
            wb_live[wb_pos[i]] = last;
            wb_pos[last] = wb_pos[i];
            return;
        }
}

/* Sectors of [lba, lba + n) that are waiting in the write cache: copied over buf. */
static void wb_overlay(u32 lba, u32 n, u8 *buf)
{
    for (u32 k = 0; k < n && wb_n; k++) {
        int i = wb_find(lba + k);
        if (i >= 0) memcpy(buf + k * 512, wb_data + (u32)i * 512, 512);
    }
}

/* The background run is finished: its sectors let go, but for those
   written again meanwhile. Failed: they stay and go out again, the usual
   way from now on. */
static void fl_done(int ok)
{
    fl_on = 0;
    if (!ok) {
        kprintf("disk: background write of %u sectors at %u failed: writing in the foreground from now on\n", fl_n, fl_lba);
        async_off = 1;
        return;
    }
    for (u32 j = 0; j < fl_n; j++)
        if (!(fl_again[j / 32] & 1u << (j % 32))) wb_drop(fl_lba + j);
    wb_cursor = wb_n ? fl_lba + fl_n : 0;
}
static int fl_check(int wait)                     /* 1: still under way */
{
    if (!fl_on) return 0;
    int r = dev[cdev].drv->wpoll(dev[cdev].idx, wait);
    if (!r) return 1;
    fl_done(r > 0);
    return 0;
}
static int fl_poll(void) { return fl_check(0); }
static void fl_wait(void) { fl_check(1); }        /* the driver gives up after a while */

/* One run out to the disk: the first waiting sector at or after the
   cursor (else the first of all) and the ones right after it, as one
   command; bg: in the background if the driver can (wstart), else the
   usual way. The sectors it took: 0 when nothing waits. A failed write
   (in the foreground) is tried again (WB_TRIES), then its sectors are let
   go, so this always gets somewhere; DOS, which was told it had been written, gets
   the error at its next write (part_write), as a program does at fsync. Looks only at the slots in use (wb_live),
   not the whole cache: this runs from the timer. */
static u32 wb_run(int bg)
{
    if (!wb_n || flushing) return 0;
    fl_wait();                                    /* one at a time, and the cache as the disk will have it */
    if (!wb_n) return 0;
    flushing = 1;
    u32 start = ~0u, lowest = ~0u;
    for (u32 k = 0; k < wb_n; k++) {
        u32 l = wb_lba[wb_live[k]];
        if (l < lowest) lowest = l;
        if (l >= wb_cursor && l < start) start = l;
    }
    if (start == ~0u) start = lowest;
    u32 k = 0;
    int i;
    while (k < RUN_MAX && (i = wb_find(start + k)) >= 0) {
        memcpy(run + k * 512, wb_data + (u32)i * 512, 512);
        k++;
    }
    const struct blk_driver *d = dev[cdev].drv;
    if (bg && !async_off && d->wstart && !d->wstart(dev[cdev].idx, start, k, run)) {
        fl_on = 1; fl_lba = start; fl_n = k;
        dev[cdev].wrote = 1;
        memset(fl_again, 0, sizeof fl_again);
        flushing = 0;
        return k;
    }
    if (!dev_io(start, k, run, 1)) wb_fails = 0;
    else if (++wb_fails < WB_TRIES) {             /* kept: again next time */
        kprintf("disk: write of %u sectors at %u failed: trying again\n", k, start);
        wb_cursor = start;
        flushing = 0;
        return k;
    } else {
        wb_fails = 0;
        kprintf("disk: write of %u sectors at %u failed: what DOS wrote there is lost\n", k, start);
        wb_lost = 1;
        video_osd("Disk write FAILED: data was lost. Check the disk");
    }
    for (u32 j = 0; j < k; j++) wb_drop(start + j);
    wb_cursor = start + k;
    if (!wb_n) wb_cursor = 0;
    flushing = 0;
    return k;
}

/* Everything waiting out to the disk (a restart, vmdos stopping): first our
   own cache, then those of the disks written to (any of them, VMHD's and the
   Linux drives' too). Without the second the last seconds of writes were
   only in the drive's RAM when reboot()'s CF9 reset cut its power, and FAT,
   directories and data got there in any order or not at all. */
void disk_flush(void)
{
    if (in_io || flushing) return;
    while (wb_run(0)) ;
    fl_wait();
    in_io++;                                      /* the timer stays off the drivers */
    for (int d = 0; d < n_dev; d++) {
        if (!dev[d].wrote) continue;
        dev[d].wrote = 0;
        if (dev[d].drv->flush && disk_dev_sectors(d) && dev[d].drv->flush(dev[d].idx))
            kprintf("disk: %s disk %d (%s): its cache wasn't flushed\n", dev_kind(d), dev[d].idx, disk_dev_name(d));
    }
    in_io--;
    dbg(1, "disk: cache: %u hits, %u lines loaded, %u sectors read past it\n", st_hit, st_load, st_direct);
}

/* INT 13h reset: DOS wants the disk up to date; start now rather than
   holding it up (the timer writes everything out within moments). */
void disk_flush_soon(void) { if (wb_n) wb_first = ticks - WB_MAX_AGE; }

/* Timer tick: once writes have stopped for a moment (or the oldest has
   waited long enough), a run out to the disk. In the background (a USB
   stick on xHCI) the next one starts as soon as the last is done; in the
   foreground (DOS stands still meanwhile) one every WB_GAP ms. */
void disk_tick(void)
{
    if (in_io || flushing || fl_poll() || !wb_n) return;
    u32 now = ticks;
    int bg = !async_off && dev[cdev].drv->wstart;
    if (!bg && now - wb_ran < WB_GAP) return;
    if (now - wb_last < WB_QUIET && now - wb_first < WB_MAX_AGE) return;
    wb_run(1);
    wb_ran = ticks;
}

/* A disk transfer or a write-back run is under way (an interrupt came in
   the middle of it): the media console (media.c) waits for the next tick. */
int disk_busy(void) { return in_io || flushing; }

/* DOS is idle (spinning on the keyboard, INT 28h, INT 2Fh AX=1680h): a run out now costs nobody anything. */
void disk_idle(void)
{
    if (in_io || flushing || fl_poll() || !wb_n || ticks - wb_last < 20) return;
    wb_run(1);
    wb_ran = ticks;
}

/* INT 2Fh AX=5643h (VMCACHE.COM): the caches' sizes and use, as dwords
   at ES:DI (CX bytes at most; CX back: how many written): read cache KiB,
   of it above 4 GiB KiB, in use KiB, line hits, lines loaded, sectors read
   past it, write-back KiB, waiting to be written KiB, C: and the partitions
   after it KiB. BX = 'VM'. BX=1 first: the counts back to 0. */
void cache_stats(u32 v[9], int zero)              /* the nine; zero: then the counts back to 0 */
{
    u64 secs = on_dev ? psize : 0;
    for (int k = 0; k < n_log && on_dev; k++) secs += lg[k].size;
    u32 now[9] = { n_lines * 32, high_lines * 32, st_used * 32, st_hit, st_load, st_direct,
                   wb_cap / 2, wb_n / 2, (u32)(secs / 2) };
    memcpy(v, now, sizeof now);
    if (zero) st_hit = st_load = st_direct = 0;
}
void cache_api(struct regs *r)
{
    u32 v[9];
    if (BX(r) == 1) cache_stats(v, 1);
    cache_stats(v, 0);
    u32 a = LIN(r->v86_es, DI(r)), n = 0;
    for (u32 i = 0; i < 9 && n + 4 <= CX(r); i++, n += 4) wr32(a + n, v[i]);
    CX(r) = (u16)n;
    BX(r) = 0x564D;
}

/* ---- the read cache's lines: hash on the first sector, LRU list ---- */
static u32 line_hash(u32 base) { return (base / LINE * 2654435761u) & hmask; }   /* (consecutive lines: different buckets) */

static u32 line_find(u32 base)
{
    for (u32 i = hbuck[line_hash(base)]; i != NIL; i = lines[i].hnext) if (lines[i].lba == base) return i;
    return NIL;
}

static void line_unhash(u32 i)
{
    u32 *pp = &hbuck[line_hash(lines[i].lba)];
    while (*pp != NIL && *pp != i) pp = &lines[*pp].hnext;
    if (*pp == i) *pp = lines[i].hnext;
    lines[i].hnext = NIL;
    lines[i].lba = NIL;
}

static void line_front(u32 i)                     /* most recently used */
{
    if (lru_head == i) return;
    struct cline *l = &lines[i];
    if (l->prev != NIL) lines[l->prev].next = l->next;
    if (l->next != NIL) lines[l->next].prev = l->prev;
    if (lru_tail == i) lru_tail = l->prev;
    l->prev = NIL; l->next = lru_head;
    if (lru_head != NIL) lines[lru_head].prev = i;
    lru_head = i;
    if (lru_tail == NIL) lru_tail = i;
}

static u32 line_base(u32 lba) { return pstart + (lba - pstart) / LINE * LINE; }

static int line_get(u32 base, u32 *out)          /* the line holding base, loaded if need be */
{
    u32 i = line_find(base);
    if (i != NIL) { line_front(i); *out = i; st_hit++; return 0; }
    st_load++;
    i = lru_tail;                                 /* the least recently used goes */
    if (lines[i].lba != NIL) { line_unhash(i); st_used--; }
    u32 n = disk_sectors - base < LINE ? disk_sectors - base : LINE;
    u8 *p = line_data(i);
    if (dev_io(base, n, p, 0)) return -1;         /* (stays empty, at the tail) */
    wb_overlay(base, n, p);                       /* the disk doesn't have those yet */
    lines[i].lba = base; lines[i].n = n;
    st_used++;
    lines[i].hnext = hbuck[line_hash(base)];
    hbuck[line_hash(base)] = i;
    line_front(i);
    *out = i;
    return 0;
}

/* Copies between the cached lines that hold any of [lba, lba + n) and buf:
   to_lines, buf's sectors into them (a write); else theirs into buf. */
static void lines_sync(u32 lba, u32 n, u8 *buf, int to_lines)
{
    for (u32 b = line_base(lba); b < lba + n; b += LINE) {
        u32 i = line_find(b);
        if (i == NIL) continue;
        u32 lo = b > lba ? b : lba, hi = b + lines[i].n < lba + n ? b + lines[i].n : lba + n;
        if (hi <= lo) continue;
        u8 *p = line_data(i) + (lo - b) * 512, *q = buf + (lo - lba) * 512;
        if (to_lines) memcpy(p, q, (hi - lo) * 512);
        else memcpy(q, p, (hi - lo) * 512);
    }
}

/* The partition's sectors, through the cache. */
static int part_read(u32 lba, u32 n, u8 *d)
{
    if (!n_lines || (n >= LINE && n_lines < CACHE_BIG)) {   /* big reads straight from the disk (they'd only evict) */
        st_direct += n;
        if (dev_io(lba, n, d, 0)) return -1;
        wb_overlay(lba, n, d);
        if (n_lines) lines_sync(lba, n, d, 0);    /* cached lines may be newer than the disk */
        return 0;
    }
    while (n) {
        u32 base = line_base(lba), off = lba - base, k = LINE - off, li;
        if (k > n) k = n;
        if (line_get(base, &li)) return -1;
        memcpy(d, line_data(li) + off * 512, k * 512);
        lba += k; n -= k; d += k * 512;
    }
    return 0;
}

static int part_write(u32 lba, u32 n, const u8 *s)
{
    if (wb_lost) { wb_lost = 0; return -1; }       /* an earlier one failed after all */
    if (n_lines) lines_sync(lba, n, (u8 *)s, 1);   /* cached copies first */
    if (!wb_cap || flushing) return dev_io(lba, n, (void *)s, 1);
    if (n > wb_cap / 2) {                          /* too big to hold: straight out, older copies of it dropped */
        for (u32 k = 0; k < n && wb_n; k++) wb_drop(lba + k);
        return dev_io(lba, n, (void *)s, 1);
    }
    while (wb_cap - wb_n < n && wb_run(0)) ;      /* full: make room (DOS waits, as it used to) */
    for (u32 k = 0; k < n; k++) wb_put(lba + k, s + k * 512);
    wb_last = ticks;
    return 0;
}

/* ---- I/O as DOS sees the disk: 0 or a BIOS status (4 sector not found, 3 write protected, 0x20 controller) ---- */
int disk_read(u32 lba, u32 n, void *buf)
{
    if (lba >= disk_sectors || n > disk_sectors - lba) return 0x04;
    if (!on_dev) { memcpy(buf, disk_image + lba * 512, n * 512); return 0; }
    u8 *d = buf;
    while (n) {
        u32 k;
        int i, w = where(lba, &k, &i);
        if (k > n) k = n;
        if (w == 2) {
            in_io++;
            int e = part_read(lba, k, d);
            in_io--;
            if (e) return 0x20;
        } else if (w == 1) memcpy(d, vebr[i], 512);
        else for (u32 j = 0; j < k; j++) {                      /* the MBR, or outside the partitions */
            if (lba + j == 0) memcpy(d + j * 512, vmbr, 512);
            else memset(d + j * 512, 0, 512);
        }
        lba += k; n -= k; d += k * 512;
    }
    return 0;
}

int disk_write(u32 lba, u32 n, const void *buf)
{
    if (lba >= disk_sectors || n > disk_sectors - lba) return 0x04;
    if (!on_dev) { memcpy(disk_image + lba * 512, buf, n * 512); return 0; }
    /* The made-up MBR and EBRs, and sectors outside the partitions: a
       write is taken (Windows 9x Setup writes its MBR code and stops with
       SU0409, "virus detection", when that fails). The MBR's code lands
       in vmbr, so reading it back matches; its partition table stays
       vmdos's. Nothing reaches the real disk, and the rest still reads as
       zeros (or the EBRs as vmdos makes them). */
    const u8 *s = buf;
    while (n) {
        u32 k;
        int i, w = where(lba, &k, &i);
        if (k > n) k = n;
        if (w == 2) {
            in_io++;
            int e = part_write(lba, k, s);
            in_io--;
            if (e) return 0x20;
        } else {
            static int logged;
            if (lba == 0) memcpy(vmbr, s, 446);
            if (!logged++) kprintf("disk: a write outside DOS's partitions (LBA %u): kept in memory only\n", lba);
        }
        lba += k; n -= k; s += k * 512;
    }
    return 0;
}

/* The FAT partition DOS boots from, through the same view (for cd.c / bios.c). */
static int view_rd(u32 lba, u32 n, void *buf) { return disk_read(lba, n, buf) ? -1 : 0; }
int disk_volume(struct fatvol *v)
{
    u8 m[512];
    if (disk_read(0, 1, m)) return -1;
    u32 base = 0;
    if (memcmp(m + 0x52, "FAT32", 5) && memcmp(m + 0x36, "FAT", 3)) {
        int best = -1;
        for (int i = 0; i < 4; i++) {
            u8 *e = m + 446 + i * 16, t = e[4];
            if (t == 0x01 || t == 0x04 || t == 0x06 || t == 0x0B || t == 0x0C || t == 0x0E || t == 0xEF)
                if (best < 0 || e[0] == 0x80) { best = i; base = *(u32 *)(e + 8); }
        }
        if (best < 0) return -1;
    }
    return fat_mount(v, view_rd, base);
}

/* ---- choosing the partition ----
   Each FAT partition holding DOS (FreeDOS's KERNEL.SYS, MS-DOS's and
   Windows 9x's IO.SYS, PC DOS's IBMBIO.COM) scores: the one vmdos.efi started
   from (esp=LBA and espsig=, the disk signature or GPT partition GUID from
   its device path) far above the rest; without a hint (GRUB), a USB stick
   before an internal disk. */
static u32 hint;
static u8 hint_sig[16];
static int hint_sig_len;              /* 0 none, 4 MBR disk signature, 16 GPT partition GUID */

/* Which DOS a FAT partition holds, by its kernel file (NULL: none). */
const char *dos_kind(struct fatvol *v)
{
    u32 c, sz;
    if (!fat_lookup(v, "\\KERNEL.SYS", &c, &sz)) return "FreeDOS";
    if (!fat_lookup(v, "\\IBMBIO.COM", &c, &sz)) return "PC DOS";
    if (!fat_lookup(v, "\\IO.SYS", &c, &sz)) return !fat_lookup(v, "\\MSDOS.SYS", &c, &sz) && sz < 1024 ? "Windows 9x" : "MS-DOS";
    return 0;
}

static const char *cand_os;           /* candidate(): the DOS it found */

static int candidate(int d, u64 start, u64 size, const u8 *sig, int sig_len)
{
    if (!size || start + size > dev[d].sectors || start + size > 0xFFFFFFFFull) return 0;
    static struct fatvol v;
    probe_disk = d;
    if (fat_mount(&v, probe_rd, (u32)start)) return 0;
    cand_os = dos_kind(&v);
    if (!cand_os) return 0;
    int q = dev[d].drv->hotplug ? 3 : 2;
    if (hint && hint == start) {
        q = 6;
        if (hint_sig_len && sig_len == hint_sig_len && !memcmp(sig, hint_sig, (size_t)sig_len)) q = 8;
        else if (hint_sig_len) q = 4;                               /* same place, another disk */
    }
    return q;
}

/* LBA -> the 3 CHS bytes of a partition entry, in the 255-head, 63-sector
   geometry INT 13h reports (bios.c); past cylinder 1023: FE FF FF. */
static void chs(u8 *p, u32 lba)
{
    u32 c = lba / (255 * 63), h = lba / 63 % 255, s = lba % 63 + 1;
    if (c > 1023) { p[0] = 0xFE; p[1] = 0xFF; p[2] = 0xFF; return; }
    p[0] = (u8)h; p[1] = (u8)(s | (c >> 2 & 0xC0)); p[2] = (u8)c;
}

static int is_ext(u8 t) { return t == 0x05 || t == 0x0F || t == 0x85; }
static int is_fat_type(u8 t) { return t == 0x01 || t == 0x04 || t == 0x06 || t == 0x0B || t == 0x0C || t == 0x0E; }

/* The FAT logical partitions of dev[d]'s extended partition that lie
   after C: (a DOS type and a FAT boot sector), up to MAX_LOG, into lg[];
   the made-up MBR's second entry and EBRs that chain only those. */
static void logicals(int d)
{
    n_log = 0;
    if (strstr(cmdline, "logical=0")) return;
    static u8 m[512], b[512];
    probe_disk = d;
    if (probe_rd(0, 1, m) || m[510] != 0x55 || m[511] != 0xAA || m[446 + 4] == 0xEE) return;   /* (GPT: none) */
    u32 ext = 0, ext_size = 0;
    for (int i = 0; i < 4; i++) {
        u8 *e = m + 446 + i * 16;
        if (is_ext(e[4])) { ext = *(u32 *)(e + 8); ext_size = *(u32 *)(e + 12); break; }
    }
    if (!ext || ext < pstart + psize) return;
    if ((u64)ext + ext_size > dev[d].sectors) ext_size = (u32)(dev[d].sectors - ext);
    u32 real_ebr[MAX_LOG];
    u32 ebr = ext;
    for (int guard = 0; ebr && guard < 64 && n_log < MAX_LOG; guard++) {
        if (probe_rd(ebr, 1, b) || b[510] != 0x55 || b[511] != 0xAA) break;
        u8 *e = b + 446;
        u32 st = ebr + *(u32 *)(e + 8), sz = *(u32 *)(e + 12), next = *(u32 *)(e + 16 + 8);
        u8 nt = e[16 + 4];
        if (is_fat_type(e[4]) && sz && (u64)st + sz <= dev[d].sectors && st > ebr) {
            static struct fatvol v;
            if (!fat_mount(&v, probe_rd, st)) {
                lg[n_log].start = st; lg[n_log].size = sz; real_ebr[n_log] = ebr;
                vebr[n_log][0] = e[4];                             /* (its type, till the EBR is made) */
                n_log++;
            }
        }
        ebr = is_ext(nt) && next ? ext + next : 0;
    }
    if (!n_log) return;
    /* EBR 0 at the extended partition's start (where the MBR points), the
       others where their own real EBRs are: entry 0 the partition (from
       that EBR), entry 1 the next EBR (from the extended start). */
    for (int i = 0; i < n_log; i++) {
        u8 type = vebr[i][0];
        ebr_lba[i] = i ? real_ebr[i] : ext;
        memset(vebr[i], 0, 512);
        u8 *e = vebr[i] + 446;
        e[4] = type;
        chs(e + 1, lg[i].start); chs(e + 5, lg[i].start + lg[i].size - 1);
        *(u32 *)(e + 8) = lg[i].start - ebr_lba[i]; *(u32 *)(e + 12) = lg[i].size;
        vebr[i][510] = 0x55; vebr[i][511] = 0xAA;
    }
    for (int i = 0; i + 1 < n_log; i++) {
        u8 *e = vebr[i] + 446 + 16;
        u32 nx = i + 1 < n_log ? (ebr_lba[i + 1]) : 0;
        e[4] = 0x05;
        chs(e + 1, nx); chs(e + 5, lg[i + 1].start + lg[i + 1].size - 1);
        *(u32 *)(e + 8) = nx - ext; *(u32 *)(e + 12) = lg[i + 1].start + lg[i + 1].size - nx;
    }
    u32 end = lg[n_log - 1].start + lg[n_log - 1].size;
    if (end < ext + ext_size) end = ext + ext_size;
    u8 *e = vmbr + 446 + 16;                                     /* the MBR's 2nd entry: the extended partition */
    e[4] = (u64)ext + ext_size > 1024u * 255 * 63 ? 0x0F : 0x05;
    chs(e + 1, ext); chs(e + 5, ext + ext_size - 1);
    *(u32 *)(e + 8) = ext; *(u32 *)(e + 12) = ext_size;
    disk_sectors = end;
    for (int i = 0; i < n_log; i++)
        kprintf("disk: %c: is logical partition at LBA %u (%u MiB), on C:'s disk\n", 'D' + i, lg[i].start, lg[i].size >> 11);
}

/* Is the partition at start on dev[d] one DOS has at boot (C:, or a
   logical partition after it)? 0, or its drive (2 C:, 3 D:, ...). */
int disk_boot_part(int d, u32 start)
{
    if (!on_dev || d != cdev) return 0;
    if (start == pstart) return 2;
    for (int i = 0; i < n_log; i++) if (lg[i].start == start) return 3 + i;
    return 0;
}

/* Logical partition i (0: D:) on C:'s disk: where it is, in C:'s view (the
   shell=kernel DOS mounts them itself, as FreeDOS finds them). -1: none. */
int disk_logical(int i, u32 *start, u32 *size)
{
    if (!on_dev || i < 0 || i >= n_log) return -1;
    *start = lg[i].start; *size = lg[i].size;
    return 0;
}

/* The drive DOS gave a boot-disk logical partition (3 D:, ...): its start, or 0. */
u32 disk_boot_drive(int drive)
{
    return on_dev && drive >= 3 && drive - 3 < n_log ? lg[drive - 3].start : 0;
}

static void use(int d, u32 start, u32 size)
{
    static struct fatvol v;
    probe_disk = d;
    fat_mount(&v, probe_rd, start);
    on_dev = 1; cdev = d; pstart = start; psize = size;
    disk_sectors = start + size;
    memset(vmbr, 0, 512);
    vmbr[0] = 0xCD; vmbr[1] = 0x18;                             /* INT 18h */
    u8 *e = vmbr + 446;
    e[0] = 0x80;
    chs(e + 1, start); chs(e + 5, start + size - 1);
    /* MS-DOS before 7.0 (and PC DOS) knows only 01h, 04h and 06h: with
       0Eh (FAT16 LBA, Windows 95) its IO.SYS finds no C: partition.
       FAT16 never reaches past CHS's 8 GiB, so 04h/06h always fit. */
    int lba_only = (u64)start + size > 1024u * 255 * 63;
    e[4] = v.type == 32 ? 0x0C : v.type == 12 ? 0x01
         : lba_only ? 0x0E : size < 65536 ? 0x04 : 0x06;
    *(u32 *)(e + 8) = start; *(u32 *)(e + 12) = size;
    vmbr[510] = 0x55; vmbr[511] = 0xAA;
    kprintf("disk: C: is FAT%d partition at LBA %u (%u MiB) on %s disk %d (%s)\n",
            v.type, start, size >> 11, dev_kind(d), dev[d].idx, dev[d].name);
    logicals(d);
    cache_init();
}

static int scan(int d, u32 *bs, u32 *bz, const char **os)
{
    static u8 s0[512], s1[512], ent[512];
    probe_disk = d;
    if (probe_rd(0, 1, s0) || s0[510] != 0x55 || s0[511] != 0xAA) return 0;
    int best = 0;
    #define TRY(st, sz, sg, sl) do { int q = candidate(d, st, sz, sg, sl); if (q > best) { best = q; *bs = (u32)(st); *bz = (u32)(sz); *os = cand_os; } } while (0)
    if (s0[446 + 4] == 0xEE && !probe_rd(1, 1, s1) && !memcmp(s1, "EFI PART", 8)) {
        u64 el = *(u64 *)(s1 + 72);
        u32 ne = *(u32 *)(s1 + 80), es = *(u32 *)(s1 + 84);
        if (es < 128 || es > 512 || ne > 256) ne = 0;
        for (u32 i = 0; i < ne && best < 8; i++) {
            u32 off = i * es;
            if (off % 512 == 0 && probe_rd((u32)(el + off / 512), 1, ent)) break;
            u8 *g = ent + off % 512;
            static const u8 zero[16];
            if (!memcmp(g, zero, 16)) continue;
            u64 first = *(u64 *)(g + 32), last = *(u64 *)(g + 40);
            if (last >= first) TRY(first, last - first + 1, g + 16, 16);
        }
    } else if (!memcmp(s0 + 0x36, "FAT", 3) || !memcmp(s0 + 0x52, "FAT32", 5)) {
        TRY(0, dev[d].sectors, s0, 0);                          /* superfloppy: no partition table */
    } else {
        for (int i = 0; i < 4 && best < 8; i++) {
            u8 *e = s0 + 446 + i * 16;
            if (e[4] && e[4] != 0x05 && e[4] != 0x0F) TRY(*(u32 *)(e + 8), *(u32 *)(e + 12), s0 + 440, 4);
        }
    }
    return best;
}

/* Busy-wait ms milliseconds by the PIT (channel 0 counts down once per ms;
   this runs before interrupts are on, so the tick counter doesn't move). */
static u16 pit_count(void) { outb(0x43, 0x00); u16 c = inb(0x40); return c | (u16)(inb(0x40) << 8); }
static void sleep_ms(int ms)
{
    u16 prev = pit_count();
    while (ms > 0) {
        u16 c = pit_count();
        if (c > prev) ms--;                                     /* reloaded: a millisecond went by */
        prev = c;
    }
}

/* ---- what to boot: ask ----
   Every disk with a FAT partition holding DOS is noted, and so are the
   floppy images (*.IMG of a floppy's size) in \EFI\VMDOS on those and on
   the partition vmdos.efi started from, and the built-in RAM disk
   (floppy.img / dos.img). With two or more of these, a menu on the boot
   log lets the user pick (1-9), the best guess (the partition vmdos.efi
   started from, else a USB stick; with no DOS partition the RAM disk)
   after a countdown or on Enter. A floppy image is read into RAM and DOS
   boots from it as A:, with no C: (VMHD can still put a partition there);
   changes to it are lost at power-off. cmenu=N: seconds (default 5),
   cmenu=0: no menu. Shown on the boot log, so not with bootlog=off. */
#define MAX_CANDS 9
static struct { int d, q; u32 start, size; const char *os; } cands[MAX_CANDS];
static int n_cands;

static void note(int d, u32 start, u32 size, int q, const char *os)
{
    if (n_cands < MAX_CANDS) { cands[n_cands].d = d; cands[n_cands].q = q; cands[n_cands].start = start; cands[n_cands].size = size; cands[n_cands].os = os; n_cands++; }
}

#define MAX_IMGS 9
static struct { int d; u32 start, clus, size; char name[13]; } imgs[MAX_IMGS];
static int n_imgs, img_d;
static u32 img_start;

static int fd_size(u32 size)                    /* a floppy's: 360K, 720K, 1.2M, 1.44M, 2.88M (and DMF 1.68M) */
{
    return size == 368640 || size == 737280 || size == 1228800 || size == 1474560 || size == 1720320 || size == 2949120;
}

/* The file is the built-in RAM disk itself (vmdos.efi's floppy.img next
   to it, or a copy): it is on the menu already. */
static int same_as_builtin(struct fatvol *v, u32 clus, u32 size)
{
    if (!disk_image || size != disk_size) return 0;
    static struct extent ext[64];
    static u8 buf[8 * 512];
    int n = fat_extents(v, clus, size, ext, 64);
    if (n < 1) return 0;
    u32 off = 0;
    for (int i = 0; i < n && off < size; i++)
        for (u32 s = 0; s < ext[i].count && off < size; s += 8) {
            u32 k = ext[i].count - s < 8 ? ext[i].count - s : 8;
            if (disk_dev_rw(img_d, ext[i].lba + s, k, buf, 0)) return 0;
            u32 len = k * 512 < size - off ? k * 512 : size - off;
            if (memcmp(buf, disk_image + off, len)) return 0;
            off += len;
        }
    return off == size;
}

static int img_found(void *ctx, const char *name, u32 clus, u32 size)
{
    int n = (int)strlen(name);
    if (n < 5 || memcmp(name + n - 4, ".IMG", 4) || !fd_size(size) || clus < 2 || n_imgs >= MAX_IMGS) return n_imgs >= MAX_IMGS;
    if (same_as_builtin(ctx, clus, size)) { kprintf("disk: \\EFI\\VMDOS\\%s is the built-in RAM disk\n", name); return 0; }
    imgs[n_imgs].d = img_d; imgs[n_imgs].start = img_start; imgs[n_imgs].clus = clus; imgs[n_imgs].size = size;
    memcpy(imgs[n_imgs].name, name, (u32)n + 1);
    n_imgs++;
    return 0;
}

/* The floppy images in \EFI\VMDOS on the FAT partition at start of disk d. */
static void find_imgs(int d, u32 start)
{
    for (int i = 0; i < n_imgs; i++) if (imgs[i].d == d && imgs[i].start == start) return;
    static int seen_d[MAX_CANDS + MAX_DEVS];
    static u32 seen_s[MAX_CANDS + MAX_DEVS];
    static int n_seen;
    for (int i = 0; i < n_seen; i++) if (seen_d[i] == d && seen_s[i] == start) return;
    if (n_seen < MAX_CANDS + MAX_DEVS) { seen_d[n_seen] = d; seen_s[n_seen] = start; n_seen++; }
    static struct fatvol v;
    probe_disk = d;
    if (fat_mount(&v, probe_rd, start)) return;
    img_d = d; img_start = start;
    fat_dir(&v, "\\EFI\\VMDOS", img_found, &v);
}

/* Floppy image k into RAM as A:, booted from. 0, or -1 (and why, logged). */
static int boot_img(int k)
{
    static struct fatvol v;
    static struct extent ext[64];
    probe_disk = imgs[k].d;
    if (fat_mount(&v, probe_rd, imgs[k].start)) { kprintf("disk: %s: can't read its partition\n", imgs[k].name); return -1; }
    int n = fat_extents(&v, imgs[k].clus, imgs[k].size, ext, 64);
    if (n < 1) { kprintf("disk: %s: %s\n", imgs[k].name, n == -2 ? "in too many pieces (defragment it)" : "bad cluster chain"); return -1; }
    u32 secs = 0;
    for (int i = 0; i < n; i++) secs += ext[i].count;                 /* whole clusters: at least the file */
    u8 *buf = phys_try_alloc(secs * 512);
    if (!buf) { kprintf("disk: %s: not enough memory\n", imgs[k].name); return -1; }
    u8 *p = buf;
    for (int i = 0; i < n; i++) {
        if (disk_dev_rw(imgs[k].d, ext[i].lba, ext[i].count, p, 0)) { kprintf("disk: %s: read error\n", imgs[k].name); return -1; }
        p += ext[i].count * 512;
    }
    if (fd_ram(0, buf, imgs[k].size)) { kprintf("disk: %s: not a floppy image vmdos can use\n", imgs[k].name); return -1; }
    disk_image = 0;
    disk_on_a = 1;
    disk_sectors = 0;
    kprintf("disk: A: is %s (%u KiB) from %s disk %d, in RAM, booting from it; no C: (VMHD C: n puts a partition there); "
            "changes are lost at power-off\n", imgs[k].name, imgs[k].size >> 10, dev_kind(imgs[k].d), dev[imgs[k].d].idx);
    return 0;
}

static int poll_key(void)                       /* interrupts are off here: PS/2 polled, USB through usb_tick */
{
    u8 st = inb(0x64);
    if (st & 1) {
        u8 b = inb(0x60);
        if (!(st & 0x20)) vkbd_real_scancode(b);   /* not a mouse byte */
    }
    usb_tick();
    int k;
    while ((k = vkbd_take()) >= 0) {
        if (k >= 0x02 && k <= 0x0A) return k - 1;  /* 1-9 */
        if (k == 0x1C) return 0;                   /* Enter */
    }
    return -1;
}

/* The menu: options 0..n_cands-1 the partitions, then the built-in RAM
   disk (if there is one), then the floppy images. -1: no menu (the best
   guess as before). */
static int ram_opt(void) { return disk_image ? n_cands : -1; }
static int img_opt(int k) { return n_cands + (disk_image ? 1 : 0) + k; }
static int n_opts(void)
{
    int n = img_opt(n_imgs);
    return n > 9 ? 9 : n;
}

static int choose(int bd, u32 bs)
{
    int n = n_opts();
    if (n < 2 || !bootcon_on) return -1;          /* no boot log on the screen (bootlog=off, no framebuffer): nobody sees a menu */
    const char *m = strstr(cmdline, "cmenu=");
    int secs = m ? m[6] - '0' : 5;
    if (secs <= 0 || secs > 9) return -1;
    int def = bd < 0 ? (disk_image ? ram_opt() : img_opt(0)) : 0;
    for (int i = 0; i < n_cands; i++) if (cands[i].d == bd && cands[i].start == bs) def = i;
    kprintf("disk: what to boot (C: or A:):\n");
    for (int i = 0; i < n_cands && i < n; i++)
        kprintf("  %d. %s on %s disk %d (%s), partition at LBA %u, %u MiB%s\n", i + 1, cands[i].os, dev_kind(cands[i].d),
                dev[cands[i].d].idx, dev[cands[i].d].name, cands[i].start, cands[i].size >> 11,
                cands[i].q >= 8 ? " - vmdos started from here" : i == def ? " - the best guess" : "");
    if (disk_image && ram_opt() < n)
        kprintf("  %d. the built-in RAM disk (%s, %u KiB)%s\n", ram_opt() + 1, disk_size <= 2949120 ? "a floppy, as A:" : "dos.img, as C:",
                disk_size >> 10, ram_opt() == def ? " - the best guess" : "");
    for (int k = 0; k < n_imgs && img_opt(k) < n; k++)
        kprintf("  %d. floppy image \\EFI\\VMDOS\\%s (%u KiB) on %s disk %d, as A: in RAM%s\n", img_opt(k) + 1, imgs[k].name,
                imgs[k].size >> 10, dev_kind(imgs[k].d), dev[imgs[k].d].idx, img_opt(k) == def ? " - the best guess" : "");
    while (vkbd_take() >= 0) ;
    for (int ms = secs * 1000; ms > 0; ms -= 20) {
        if (ms % 1000 == 0 || ms == secs * 1000)
            kprintf("\rPress 1-%d (Enter: %d), %d s ", n, def + 1, (ms + 999) / 1000);
        int k = poll_key();
        if (k == 0) break;
        if (k >= 1 && k <= n) { def = k - 1; break; }
        sleep_ms(20);
    }
    for (int ms = 0; ms < 200; ms += 2) {          /* the key's release and anything after it: not for the mouse setup */
        if (inb(0x64) & 1) inb(0x60);
        sleep_ms(2);
    }
    while (vkbd_take() >= 0) ;
    kprintf("\ndisk: %d chosen\n", def + 1);
    return def;
}

static int hexval(char c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }

void disk_init(void)
{
    const char *h = strstr(cmdline, "esp=");
    if (h) for (h += 4; *h >= '0' && *h <= '9'; h++) hint = hint * 10 + (u32)(*h - '0');
    h = strstr(cmdline, "espsig=");                             /* hex bytes in disk order */
    if (h) {
        h += 7;
        while (hint_sig_len < 16 && hexval(h[0]) >= 0 && hexval(h[1]) >= 0) {
            hint_sig[hint_sig_len++] = (u8)(hexval(h[0]) << 4 | hexval(h[1]));
            h += 2;
        }
        if (hint_sig_len != 4 && hint_sig_len != 16) hint_sig_len = 0;
    }
    int want_ram = strstr(cmdline, "c=ram") != 0;
    /* The disks, also with c=ram: C: isn't taken from them then, but VMHD
       still reaches them. */
    bounce = phys_try_alloc(BOUNCE_SECS * 512);
    for (unsigned k = 0; k < sizeof drivers / sizeof *drivers; k++) {
        const struct blk_driver *b = drivers[k];
        if ((b->off && strstr(cmdline, b->off)) || (b->dma && !bounce)) continue;
        int n = b->start();
        for (int i = 0; i < n && n_dev < MAX_DEVS; i++) {
            dev[n_dev].drv = b; dev[n_dev].idx = i; dev[n_dev].sectors = b->sectors(i); dev[n_dev].name = b->name(i);
            n_dev++;
        }
    }
    if (!want_ram) {
        /* USB sticks show up a little after the controller reset (USB 3 link
           training, slow sticks): keep polling for a while, longer when
           vmdos.efi says it came from a USB device (bootdev=usb), until the
           partition it started from (or, without a hint, any) turns up. */
        int boot_usb = strstr(cmdline, "bootdev=usb") != 0;
        int wait_ms = boot_usb ? 10000 : hot->count() || hint ? 2000 : 1000;
        int bd = -1, bq = 0, waited = 0;
        u32 bs = 0, bz = 0;
        for (int d = 0; d < n_dev; d++) {
            u32 s = 0, z = 0;
            const char *os = 0;
            int q = scan(d, &s, &z, &os);
            if (q) note(d, s, z, q, os);
            if (q > bq) { bq = q; bd = d; bs = s; bz = z; }
        }
        for (;;) {
            for (int d = take_hot(); d < n_dev; d++) {
                int i = dev[d].idx;
                u32 s = 0, z = 0;
                const char *os = 0;
                int q = scan(d, &s, &z, &os);
                kprintf("disk: %s disk %d (%s, %u MiB): %s%s\n", dev_kind(d), i, dev[d].name, (u32)(dev[d].sectors >> 11),
                        q >= 8 ? "the boot partition, " : "", q ? os : "no FAT partition with DOS");
                if (q) note(d, s, z, q, os);
                if (q > bq) { bq = q; bd = d; bs = s; bz = z; }
            }
            int good = hint ? bq >= (hint_sig_len ? 8 : 6) : bq > 0;
            if (good && !(boot_usb && bd >= 0 && !dev[bd].drv->hotplug && waited < wait_ms)) break;
            if (waited >= wait_ms) break;
            if (waited == 0) kprintf("disk: waiting for USB disks (up to %d s)\n", wait_ms / 1000);
            usb_tick();
            if (waited % 1000 == 500) usb_kick_ports();             /* stuck USB 3 links: warm reset */
            sleep_ms(20);
            waited += 20;
        }
        for (int i = 0; i < n_cands; i++) find_imgs(cands[i].d, cands[i].start);
        if (hint) for (int d = 0; d < n_dev; d++) find_imgs(d, hint);   /* the ESP vmdos.efi came from, DOS on it or not */
        if (n_imgs) kprintf("disk: %d floppy image%s in \\EFI\\VMDOS\n", n_imgs, n_imgs == 1 ? "" : "s");
        int c = choose(bd, bs);
        if (c >= img_opt(0) && c < img_opt(n_imgs)) {
            if (!boot_img(c - img_opt(0))) return;
            c = -1;                                                 /* it failed: the best guess */
        }
        int ram_chosen = c >= 0 && c == ram_opt();
        if (ram_chosen) bd = -1;                                    /* the RAM disk, below */
        else if (bd >= 0) {
            if (c >= 0 && c < n_cands) { bd = cands[c].d; bs = cands[c].start; bz = cands[c].size; }
            use(bd, bs, bz);
            return;
        } else if (!disk_image && n_imgs && !boot_img(0)) return;   /* nothing else to boot */
        if (n_dev && !ram_chosen) kprintf("disk: no FAT partition with DOS (KERNEL.SYS, IO.SYS, IBMBIO.COM) on the %d disk%s found\n", n_dev, n_dev == 1 ? "" : "s");
    }
    if (disk_image && !fd_ram(0, disk_image, disk_size)) {
        disk_on_a = 1;
        disk_sectors = 0;
        kprintf("disk: no C:; A: is the boot floppy in RAM (%u KiB), booting from it%s\n", disk_size >> 10,
                want_ram ? "" : "; changes are lost at power-off");
        return;
    }
    if (!disk_image)
        panic("No C: drive: no FAT partition with DOS (KERNEL.SYS, IO.SYS, IBMBIO.COM) on a SATA (AHCI), IDE, virtio, NVMe or USB disk, and no boot floppy or "
              "RAM disk to fall back to (floppy.img or dos.img next to vmdos.efi, a GRUB module, or QEMU -initrd).");
    disk_sectors = disk_size / 512;
    kprintf("disk: C: is the RAM disk (dos.img, %u MiB)%s\n", disk_size >> 20,
            want_ram ? "" : "; changes are lost at power-off");
}

/* ---- the other disks, for VMHD (hd.c) ----
   Any disk by its dev[] index; USB disks plugged in since boot are taken
   in when the list is asked for. */
int disk_dev_count(void)
{
    take_hot();
    return n_dev;
}
u64 disk_dev_sectors(int d) { return dev[d].drv->hotplug ? dev[d].drv->sectors(dev[d].idx) : dev[d].sectors; }   /* 0: unplugged */
const char *disk_dev_name(int d) { return dev[d].drv->hotplug ? dev[d].drv->name(dev[d].idx) : dev[d].name; }
const char *disk_dev_kind(int d) { return dev_kind(d); }
u32 disk_dev_gen(int d) { return dev[d].drv->gen ? dev[d].drv->gen(dev[d].idx) : 0; }   /* changes when another disk (or the same one again) is plugged in */
int disk_dev_index(int d) { return dev[d].idx; }
int disk_dev_rw(int d, u64 lba, u32 n, void *buf, int write)      /* any length; lba is 64-bit (ext4 drives past 2 TiB) */
{
    u8 *b = buf;
    in_io++;                                       /* the timer's write-back stays off the drivers meanwhile */
    while (n) {
        u32 k = n < BOUNCE_SECS ? n : BOUNCE_SECS;
        if (dev_rw(d, lba, k, b, write)) { in_io--; return -1; }
        lba += k; n -= k; b += k * 512;
    }
    in_io--;
    return 0;
}
/* The disk and partition C: is on; -1 if C: isn't on a real disk. */
int disk_c_dev(u32 *start, u32 *size) { *start = pstart; *size = psize; return on_dev ? cdev : -1; }

const char *disk_kind(void)
{
    static char k[24];
    if (!on_dev) return disk_on_a ? "no disk" : "RAM disk";
    snprintf(k, sizeof k, "%s disk", dev[cdev].drv->kind);
    return k;
}
