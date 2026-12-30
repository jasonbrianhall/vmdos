/* DEFRAG: puts the pieces of files on a FAT12/16/32 drive together.
     DEFRAG [d: | image] [/FULL | /QUICK | /CHECKONLY] [/TEXT]
   vmdos's own, on SCANDISK's volume code (fatvol.h).

   /QUICK moves each fragmented file into a free space that holds all of it.
   /FULL also packs everything toward the start of the drive, directories
   first, so the free space is in one piece.

   A power failure at any moment loses no file. Clusters are moved a batch at
   a time, each step on the disk before the next one starts (settle()):
     1. the data is copied into free clusters
     2. the FAT entries of those are written: still nobody's
     3. what points at the old clusters (a FAT entry, the start in a
        directory entry, a "..") is changed to the copies. One field each: old
        or new, both hold the same data
     4. the old clusters are freed
   In between there are lost clusters at most (SCANDISK frees them), or a ".."
   that points to where a directory was, which SCANDISK corrects.

   What stays where it is: hidden and system files, DOS's own, files that are
   open and the directories they are in, disk images (vmdos holds a mounted
   one by its place on the disk), the FAT32 root directory, bad clusters. */
#define APP "DEFRAG"
#include "fatvol.h"

static u32 *pred, *newof, *ncl;                             /* cluster -> the one before it (0: none), -> where it goes; node -> clusters */
static u8 *stay, *win;                                      /* node: isn't moved; cluster: in the window (1), taken (2) */
static struct mv { u32 from, to; } *mv;
static u32 n_mv, batch, moved_total;

static int fixed_at(u32 c) { u32 x = get(c); return x == BAD || (x && (!owner[c] || stay[owner[c] - 1])); }

/* Everything written so far onto the disk, before anything that follows. */
#ifdef __DJGPP__
#include <go32.h>
#include <sys/farptr.h>
static int vmapi(__dpmi_regs *r)                            /* vmdos's INT 2Fh, as dos/vmapi.inc: 0 not under vmdos */
{
    _farsetsel(_dos_ds);
    u32 at = _farnspeekw(0xF0000 + 0x2F * 2);
    if (at >= 0x8000 || _farnspeekw(0xF0000 + at) != 0x2FF4) return 0;
    r->x.cs = 0xF000; r->x.ip = (u16)at; r->x.ss = r->x.sp = 0;
    __dpmi_simulate_real_mode_procedure_iret(r);
    return 1;
}
static void settle(void)
{
    __dpmi_regs r;
    memset(&r, 0, sizeof r); r.h.ah = 0x0D; __dpmi_int(0x21, &r);
    memset(&r, 0, sizeof r); r.x.ax = 0x4A10; r.x.bx = 1; __dpmi_int(0x2F, &r);      /* SMARTDRV */
    memset(&r, 0, sizeof r); r.x.ax = 0x5657; vmapi(&r);                             /* vmdos's cache and the drive's */
}
#else
static void settle(void) { test_flushed(); }
#endif

static int put_fat(void)                                    /* the changed FAT sectors, every copy */
{
    int e = 0;
    for (u32 k = 0; k < v.nfat; k++) {
        if (!v.mirror && k != (u32)v.active) continue;
        for (u32 s = 0; s < v.fatsz; s++) if (fdirty[s]) e |= wr_raw(v.res + k * v.fatsz + s, 1, fat + s * SS);
    }
    memset(fdirty, 0, v.fatsz + 1);
    settle();
    return e;
}
static int put_start(u32 lba, u32 off, u32 c)               /* the starting cluster in a directory entry */
{
    u8 s[SS];
    if (rd_raw(lba, 1, s)) return -1;
    p16(s + off + 26, c);
    if (v.type == 32) p16(s + off + 20, c >> 16);
    return wr_raw(lba, 1, s);
}
static void add_move(u32 from, u32 to) { mv[n_mv].from = from; mv[n_mv++].to = to; win[to] |= 2; }

/* The batch of moves (every "to" is free on the disk). */
static void do_moves(void)
{
    static u8 b[SS * 128];
    u32 most = 128 / v.spc;
    int e = 0;
    if (!n_mv) return;
    for (u32 i = 0; i < n_mv; ) {                                    /* 1. */
        u32 k = 1;
        while (i + k < n_mv && k < most && mv[i + k].from == mv[i].from + k && mv[i + k].to == mv[i].to + k) k++;
        if (rd_raw(clba(mv[i].from), k * v.spc, b)) fatal("Part of %s cannot be read. Run SCANDISK %s /SURFACE to repair the drive. No files were lost.", path((int)owner[mv[i].from] - 1), target);
        if (wr_raw(clba(mv[i].to), k * v.spc, b)) fatal("Cannot write to %s. The drive may be write-protected or failing. No files were lost.", target);
        i += k;
    }
    for (u32 i = 0; i < n_mv; i++) newof[mv[i].from] = mv[i].to;
    for (u32 i = 0; i < n_mv; i++) {                                 /* a directory's "." in its copy */
        int o = (int)owner[mv[i].from] - 1;
        if (nd[o].isdir && nd[o].start == mv[i].from) e |= put_start(clba(mv[i].to), 0, mv[i].to);
    }
    settle();
    #define NEW(c) (valid(c) && newof[c] ? newof[c] : (c))
    for (u32 i = 0; i < n_mv && !e; i++) { u32 x = get(mv[i].from); put(mv[i].to, NEW(x)); }     /* 2. */
    if (!e) e |= put_fat();
    if (e) fatal("Cannot write to %s. The drive may be write-protected or failing. No files were lost; run SCANDISK to recover unused space.", target);
    for (u32 i = 0; i < n_mv; i++) { u32 p = pred[mv[i].from]; if (p && !newof[p]) put(p, mv[i].to); }   /* 3. */
    for (u32 i = 0; i < n_mv; i++) {
        u32 f = mv[i].from, t = mv[i].to, p = pred[f], x = get(f);
        pred[t] = NEW(p);
        if (valid(x) && !newof[x]) pred[x] = t;
        owner[t] = owner[f];
    }
    static u32 *started, n_started;
    n_started = 0;
    started = mem(started, n_mv * 4);
    for (u32 i = 0; i < n_mv; i++) { int o = (int)owner[mv[i].to] - 1; if (nd[o].start == mv[i].from) { nd[o].start = mv[i].to; started[n_started++] = (u32)o; } }
    e |= put_fat();
    /* The entries are where the directories are now: in the copies, when those
       are being moved too (an old one goes on pointing at the old clusters). */
    for (u32 i = 0; i < n_started; i++) { struct node *n = &nd[started[i]]; e |= put_start(ent_lba(n->dir, n->idx), n->idx % 16 * 32, n->start); }
    for (u32 i = 0; i < n_started; i++) if (nd[started[i]].isdir)
        for (int k = 1; k < n_nd; k++) if (nd[k].isdir && nd[k].dir == (int)started[i]) e |= put_start(ent_lba(k, 1), 32, nd[started[i]].start);
    settle();
    if (e) fatal("Cannot write to %s. The drive may be failing. Run SCANDISK now, then copy your files to another drive.", target);
    for (u32 i = 0; i < n_mv; i++) { u32 f = mv[i].from; put(f, 0); owner[f] = 0; pred[f] = 0; newof[f] = 0; }   /* 4. */
    if (put_fat()) fatal("Cannot write to %s. The drive may be failing. Run SCANDISK now, then copy your files to another drive.", target);
    for (u32 i = 0; i < n_mv; i++) win[mv[i].to] &= (u8)~2;
    moved_total += n_mv;
    n_mv = 0;
}

/* ---- the screen ---- */
static u32 frag, files;                                     /* fragmented files and directories, of how many */
static u32 done_to = 2;                                     /* clusters before this one are finished */
#ifdef __DJGPP__
#define MW 74
#define MAPN (MW * 12)
static void map(void)
{
    u32 per = (v.nclus + MAPN - 1) / MAPN;
    if (!gui) return;
    for (u32 k = 0; k < MAPN; k++) {
        u32 a = 2 + k * per, b = a + per, used = 0, x = 0, now = 0;
        if (b > v.nclus + 2) b = v.nclus + 2;
        for (u32 c = a; c < b; c++) { if (get(c)) used = 1; if (win[c]) now = 1; if (get(c) && fixed_at(c)) x = 1; }
        ScreenPutChar(a >= b ? ' ' : x ? 'X' : used ? 0xFE : 0xFA, now ? (BROWN << 4) | WHITE : BG | (x ? LIGHTGRAY : used ? (a < done_to ? LIGHTGREEN : WHITE) : LIGHTGRAY), 3 + (int)k % MW, 4 + (int)k / MW);
    }
    at(3, 17, BG | WHITE, "%c", 0xFE); at(5, 17, BG | LIGHTGRAY, "In use");
    at(15, 17, BG | LIGHTGREEN, "%c", 0xFE); at(17, 17, BG | LIGHTGRAY, "Optimized");
    at(30, 17, BG | LIGHTGRAY, "%c Free", 0xFA);
    at(40, 17, BG | LIGHTGRAY, "X Unmovable");
    at(55, 17, BG | LIGHTGRAY, "%c = %u cluster%s  ", 0xFE, per, per == 1 ? "" : "s");
}
static void main_screen(void) { if (gui) { fill(0, 3, 80, 21, ' ', BG); map(); } }
#else
static void map(void) {}
static void main_screen(void) {}
#endif
static void working(u32 done, u32 total, int id)            /* Esc is looked at here, between batches: it is safe to stop */
{
#ifdef __DJGPP__
    if (!gui) return;
    static u32 last;
    u32 now = (u32)(uclock() * 4 / UCLOCKS_PER_SEC);
    int k = input(0);
    if (k == CLICK) k = my != 24 ? 0 : mx >= 1 && mx < 10 ? 'P' : mx >= 12 && mx < 22 ? 27 : 0;
    if (k == 'p' || k == 'P') { static const char *const b[] = { "Continue" }; msgbox("Paused", "Defragmentation is paused.", b, 1); }
    if (k == 27) {
        static const char *const b[] = { "Continue", "Quit" };
        if (msgbox("Quit", "Stop defragmenting? It is safe to stop now. Your files will remain intact.", b, 2) == 1) leave(2);
    }
    if (now == last && done < total) return;
    last = now;
    int p = total ? (int)((u64)done * 100 / total) : 0;
    u32 s = (u32)(uclock() / UCLOCKS_PER_SEC) - t_start;
    map();
    fill(3, 19, 66, 1, 0xDB, BG | DARKGRAY);
    fill(3, 19, p * 66 / 100, 1, 0xDB, BG | LIGHTCYAN);
    at(72, 19, BG | WHITE, "%3d%%", p);
    at(3, 21, BG | LIGHTGRAY, "Time: %02u:%02u    %-54.54s", s / 60, s % 60, id >= 0 ? path(id) : "");
#else
    (void)done; (void)total; (void)id;
#endif
}

/* ---- what is where ---- */
static void look(void)
{
    frag = files = 0;
    for (int i = 0; i < n_nd; i++) {
        u32 n = 0, br = 0, p = 0;
        for (u32 c = nd[i].start; valid(c); c = get(c)) { pred[c] = p; if (p && c != p + 1) br = 1; p = c; n++; }
        ncl[i] = n;
        if (i && n) { files++; frag += br; }
    }
}
static int is_frag(int i) { for (u32 c = nd[i].start, x; valid(x = get(c)); c = x) if (x != c + 1) return 1; return 0; }

static void keep(int i) { stay[i] = 1; }
static void keep_open(int i) { keep(i); for (i = nd[i].dir; i; i = nd[i].dir) keep(i); }   /* and the directories to it */
static void unmovable(void)
{
    static const char *const sys[] = { "KERNEL.SYS", "IO.SYS", "MSDOS.SYS", "IBMBIO.COM", "IBMDOS.COM", "IBMDOS.SYS", "386SPART.PAR", "WIN386.SWP", "CWSDPMI.SWP" };
    static const char *const img[] = { ".ISO", ".CUE", ".BIN", ".IMG", ".IMA", ".NRG" };
    memset(stay, 0, (size_t)n_nd);
    keep(0);
    for (int i = 1; i < n_nd; i++) {
        const char *x = strchr(nd[i].name, '.');
        if (nd[i].attr & 6 && !nd[i].isdir) keep(i);
        for (unsigned k = 0; k < sizeof sys / sizeof *sys; k++) if (!strcmp(nd[i].name, sys[k])) keep(i);
        if (x && !nd[i].isdir) for (unsigned k = 0; k < sizeof img / sizeof *img; k++) if (!strcmp(x, img[k])) keep(i);
    }
#ifdef __DJGPP__
    if (target[1] != ':') return;
    static u8 b[8192 + 1];
    int drive = target[0] - 'A';
    __dpmi_regs r;
    /* DOS's open files (FreeDOS): the system file tables, by name */
    memset(&r, 0, sizeof r);
    r.h.ah = 0x52;
    __dpmi_int(0x21, &r);
    u32 lol = (u32)r.x.es * 16 + r.x.bx, t = 0;
    dosmemget(lol + 4, 4, &t);
    for (int guard = 0; (t & 0xFFFF) != 0xFFFF && t && guard < 64; guard++) {
        u32 at = (t >> 16) * 16 + (t & 0xFFFF);
        u8 h[6], e[0x3B];
        dosmemget(at, 6, h);
        for (int k = 0; k < g16(h + 4) && k < 255; k++) {
            dosmemget(at + 6 + k * 0x3B, sizeof e, e);
            if (!g16(e) || g16(e) == 0xFFFF || (e[5] & 0x80) || (e[5] & 0x3F) != drive) continue;
            for (int i = 1; i < n_nd; i++) {
                char q[13]; int z = 0;
                for (int j = 0; j < 8 && e[0x20 + j] != ' '; j++) q[z++] = (char)e[0x20 + j];
                if (e[0x28] != ' ') { q[z++] = '.'; for (int j = 8; j < 11 && e[0x20 + j] != ' '; j++) q[z++] = (char)e[0x20 + j]; }
                q[z] = 0;
                if (!strcmp(q, nd[i].name)) keep_open(i);
            }
        }
        t = g32(h);
    }
    /* vmdos: the open files of its own DOS (shell=kernel), by cluster */
    memset(&r, 0, sizeof r);
    r.x.ax = 0x565A; r.x.cx = drive; r.x.dx = 2048;
    r.x.es = __tb >> 4; r.x.di = __tb & 15;
    if (vmapi(&r)) {
        if (r.x.bx != 0x564D) fatal("This version of DEFRAG requires a newer version of vmdos. Upgrade vmdos, restart, and try again.");
        if (r.x.cx > 2048) fatal("Too many files are open. Close other programs and try again.");
        int n = r.x.cx;
        dosmemget(__tb, n * 4, b);
        for (int k = 0; k < n; k++) { u32 c = g32(b + k * 4); if (valid(c) && owner[c]) keep_open((int)owner[c] - 1); }
        /* mounted images, whatever their names: in VMCD's and VMFD's lists */
        for (int k = 0; k < 2; k++) {
            memset(&r, 0, sizeof r);
            dosmemput("$", 1, __tb);
            r.x.ax = k ? 0x5646 : 0x5644; r.x.bx = k ? 0 : 2;
            r.x.es = __tb >> 4; r.x.di = __tb & 15;
            vmapi(&r);
            dosmemget(__tb, 8192, b); b[8192] = 0;
            for (u8 *p = b; *p; p++) *p = (u8)toupper(*p);
            for (int i = 1; i < n_nd; i++) if (!nd[i].isdir && !stay[i] && strstr((char *)b, nd[i].name)) keep(i);
        }
    }
#endif
}

/* ---- /QUICK ---- */
static u32 room(u32 n)                                      /* n free clusters in a row, or 0 */
{
    static u32 from = 2;
    u32 end = v.nclus + 2, run = 0;
    for (int pass = 0; pass < 2; pass++) {
        run = 0;
        for (u32 c = pass ? 2 : from; c < end; c++) {
            if (get(c) || win[c]) { run = 0; continue; }
            if (++run == n) { from = c + 1; return c + 1 - n; }
        }
    }
    return 0;
}
static u32 quick(void)                                      /* files there was no room for */
{
    u32 left = 0, did_n = 0, total = frag;
    for (int pass = 0, moved = 1; pass < 4 && moved; pass++) {
        left = 0; moved = 0;
        for (int i = 1; i < n_nd; i++) {
            if (stay[i] || !ncl[i] || !is_frag(i)) continue;
            u32 to = room(ncl[i]), c = nd[i].start;
            if (!to) { left++; continue; }
            for (u32 k = 0; k < ncl[i]; k++) win[to + k] |= 1;
            for (u32 k = 0; k < ncl[i]; ) {
                for (; k < ncl[i] && n_mv < batch; k++) { u32 x = get(c); add_move(c, to + k); c = x; }
                do_moves();
                working(did_n, total, i);
            }
            for (u32 k = 0; k < ncl[i]; k++) win[to + k] = 0;
            did_n++; moved = 1;
        }
    }
    return left;
}

/* ---- /FULL ----
   The plan: which file goes where, from the start of the drive, around what
   can't be moved: into what is left before it goes the next file that fits. */
static struct ext { u32 slot, len, before; int id; int first; } *plan;   /* before: the slot of the file's cluster before these */
static u32 n_plan;
static void plan_add(int id, u32 slot, u32 len, u32 before)
{
    if (!(n_plan & 1023)) plan = mem(plan, (n_plan + 1024) * sizeof *plan);
    plan[n_plan].id = id; plan[n_plan].slot = slot; plan[n_plan].len = len; plan[n_plan].before = before; plan[n_plan++].first = !before;
}
static u32 make_plan(void)                                  /* clusters in it */
{
    int *item = mem(0, (size_t)n_nd * sizeof *item), n = 0, head = 0;
    for (int d = 1; d >= 0; d--) for (int i = 1; i < n_nd; i++) if (nd[i].isdir == d && !stay[i] && ncl[i]) item[n++] = i;
    u32 *seg = 0, n_seg = 0, end = v.nclus + 2, sum = 0;             /* start, length, the longest from it on */
    for (u32 c = 2; c < end; ) {
        if (fixed_at(c)) { c++; continue; }
        u32 a = c;
        while (c < end && !fixed_at(c)) c++;
        if (!(n_seg & 255)) seg = mem(seg, (n_seg + 256) * 12);
        seg[n_seg * 3] = a; seg[n_seg * 3 + 1] = c - a; n_seg++;
    }
    for (u32 k = n_seg, m = 0; k-- > 0; ) { if (seg[k * 3 + 1] > m) m = seg[k * 3 + 1]; seg[k * 3 + 2] = m; }
    int part = -1; u32 part_left = 0, part_last = 0, least = 1;
    for (u32 k = 0; k < n_seg; k++) {
        u32 at_ = seg[k * 3], r = seg[k * 3 + 1], ahead = k + 1 < n_seg ? seg[(k + 1) * 3 + 2] : 0;
        while (r) {
            if (part >= 0) {                                         /* the rest of one too big for any place */
                u32 z = part_left < r ? part_left : r;
                plan_add(part, at_, z, part_last);
                part_last = at_ + z - 1; at_ += z; r -= z; part_left -= z; sum += z;
                if (!part_left) part = -1;
                continue;
            }
            while (head < n && item[head] < 0) head++;
            if (head == n) break;
            u32 big = ncl[item[head]];
            if (big > r && big > ahead) { part = item[head]; part_left = big; part_last = 0; item[head] = -1; continue; }
            if (r < least) break;
            u32 low = ~0u;
            int j = head;
            for (; j < n; j++) if (item[j] >= 0) { if (ncl[item[j]] <= r) break; if (ncl[item[j]] < low) low = ncl[item[j]]; }
            if (j == n) { if (low != ~0u) least = low; break; }
            plan_add(item[j], at_, ncl[item[j]], 0);
            at_ += ncl[item[j]]; r -= ncl[item[j]]; sum += ncl[item[j]];
            item[j] = -1;
        }
    }
    free(item); free(seg);
    return sum;
}
static u32 out_at;
static u32 spare(void)                                      /* a free cluster outside the window, from the drive's end down */
{
    for (u32 k = 0; k < v.nclus; k++) {
        if (out_at < 2 || out_at >= v.nclus + 2) out_at = v.nclus + 1;
        u32 c = out_at--;
        if (!get(c) && !win[c]) return c;
    }
    return 0;
}
static u32 full(void)
{
    u32 total = make_plan(), at_ = 0, off = 0, done = 0;
    u32 *want = mem(0, batch * 4), *is = mem(0, batch * 4);
    while (at_ < n_plan) {
        u32 n = 0, a0 = at_, o0 = off;
        for (u32 a = at_, o = off; a < n_plan && n < batch; ) { want[n++] = plan[a].slot + o; if (++o == plan[a].len) { a++; o = 0; } }
        for (u32 j = 0; j < n; j++) win[want[j]] |= 1;
        for (;;) {
            /* which cluster belongs in each place, as the chains are now */
            u32 a = a0, o = o0, prev = 0, wrong = 0, open_ = 0;
            for (u32 j = 0; j < n; j++) {
                struct ext *x = &plan[a];
                if (!j && (o || !x->first)) prev = o ? x->slot + o - 1 : x->before;
                if (!o) prev = x->first ? 0 : j && plan[a - 1].id == x->id ? prev : x->before;
                is[j] = prev ? get(prev) : nd[x->id].start;
                prev = is[j];
                if (is[j] != want[j]) { wrong++; if (!get(want[j])) open_++; }
                if (++o == x->len) { a++; o = 0; }
            }
            if (!wrong) break;
            if (open_ * 4 >= wrong) {                                /* into the places that are free */
                for (u32 j = 0; j < n; j++) if (is[j] != want[j] && !get(want[j])) add_move(is[j], want[j]);
            } else {                                                 /* what is in the way, out of it */
                for (u32 j = 0; j < n; j++) if (is[j] != want[j] && get(want[j])) { u32 t = spare(); if (!t) break; add_move(want[j], t); }
                if (!n_mv) {                                         /* no room outside: one place at a time still works */
                    for (u32 j = 0; j < n; j++) if (is[j] != want[j] && !get(want[j])) add_move(is[j], want[j]);
                    if (!n_mv) for (u32 j = 0; j < n && !n_mv; j++) if (is[j] != want[j]) for (u32 q = 0; q < n; q++) if (!get(want[q])) { add_move(want[j], want[q]); break; }
                }
            }
            if (!n_mv) fatal("There is not enough free space on %s to optimize it.", target);
            do_moves();
            working(done, total, plan[a0].id);
        }
        for (u32 j = 0; j < n; j++) win[want[j]] = 0;
        done += n;
        done_to = want[n - 1] + 1;
        for (u32 j = 0; j < n; j++) if (++off == plan[at_].len) { at_++; off = 0; }
        working(done, total, plan[a0].id);
    }
    free(want); free(is);
    return 0;
}

static void info_sector(void)                               /* FAT32: the free count, and where to look first */
{
    u8 s[SS];
    if (v.type != 32 || !v.info || v.info >= v.res || rd_raw(v.info, 1, s) || g32(s) != 0x41615252 || g32(s + 484) != 0x61417272) return;
    u32 c = 2;
    while (c < v.nclus + 1 && get(c)) c++;
    p32(s + 488, count_free()); p32(s + 492, c);
    wr_raw(v.info, 1, s);
}
static void recheck(void) { quiet = 1; found = fixed = unfixed = 0; check(); quiet = 0; }

int main(int c, char **a)
{
    static char here[3] = "C:";
    int mode = 0;                                                    /* 1 full, 2 quick */
    for (int i = 1; i < c; i++) {
        const char *s = a[i];
        if ((s[0] == '/' || s[0] == '-') && s[1]) {
            char o[16];
            int k = 0;
            for (s++; *s && k < 15; s++) o[k++] = (char)toupper((u8)*s);
            o[k] = 0;
            if (!strcmp(o, "FULL")) { mode = 1; continue; }
            if (!strcmp(o, "QUICK")) { mode = 2; continue; }
            if (!strcmp(o, "CHECKONLY")) { o_check = 1; continue; }
            if (!strcmp(o, "TEXT")) { o_text = 1; continue; }
#ifndef __DJGPP__
            if (a[i][0] == '/') { target = a[i]; continue; }
#endif
        } else { target = a[i]; continue; }
        printf("Reorganizes the files on a FAT drive so that each one is in one piece.\n\n"
               "DEFRAG [d: | image file] [/FULL | /QUICK | /CHECKONLY] [/TEXT]\n\n"
               "  d:          The drive to defragment (default: the current drive)\n"
               "  /FULL       Defragments files and moves all free space together\n"
               "  /QUICK      Defragments files only (faster)\n"
               "  /CHECKONLY  Shows how fragmented the drive is without making any changes\n"
               "  /TEXT       Uses plain text output\n\n"
               "Close all other programs first. Defragmenting does not speed up solid-state\n"
               "drives or USB flash drives, and adds to their wear.\n");
        return 3;
    }
#ifdef __DJGPP__
    __dpmi_regs r;
    if (!target) { unsigned d; _dos_getdrive(&d); here[0] = (char)('A' + d - 1); target = here; }
    memset(&r, 0, sizeof r);
    r.x.ax = 0x1600;
    __dpmi_int(0x2F, &r);
    if (r.h.al && r.h.al != 0x80) { printf("DEFRAG cannot run while Windows is running. Exit Windows and try again.\n"); return 3; }
#else
    if (!target) { printf("DEFRAG: No image file was specified.\n"); return 3; }
    o_text = 1;
#endif
    if (target[0] && target[1] == ':' && !target[2]) { here[0] = (char)toupper((u8)target[0]); target = here; }
    if (o_text && !mode && !o_check) { printf("DEFRAG: Specify /FULL, /QUICK or /CHECKONLY with /TEXT.\n"); return 3; }
#ifdef __DJGPP__
    if (!o_text && isatty(1)) {
        gui = 1; textmode(C80); _setcursortype(_NOCURSOR);
        mint(0, &r); mouse = r.x.ax == 0xFFFF;
        t_start = (u32)(uclock() / UCLOCKS_PER_SEC);
        hint = "It is safe to stop at any time";
        draw();
        at(3, 2, BG | WHITE, "Drive %.60s   ", target);
        at(3, 5, BG | LIGHTGRAY, "Checking the drive for errors...");
    }
    if (!gui && !mode && !o_check) { printf("DEFRAG: Specify /FULL, /QUICK or /CHECKONLY.\n"); return 3; }
#endif
    if (!o_check && out_on_target()) fatal("The output of DEFRAG cannot be saved on the drive being defragmented. Send it to another drive.");
    fd = open(target, o_check ? O_RDONLY : O_RDWR);
    if (fd < 0) fatal("Cannot open %s. It may not exist, or it may not be a FAT drive. CD-ROM and network drives cannot be defragmented.", target);
    if (!gui) printf("Checking %s for errors...\n", target);
    recheck();
    if (found - info_wrong > 0) fatal("Errors were found on %s. Run SCANDISK to repair the drive before defragmenting it.", target);
    pred = mem(0, ((size_t)v.nclus + 2) * 4); newof = mem(0, ((size_t)v.nclus + 2) * 4); win = mem(0, v.nclus + 2);
    ncl = mem(0, (size_t)n_nd * 4); stay = mem(0, (size_t)n_nd);
    memset(pred, 0, ((size_t)v.nclus + 2) * 4); memset(newof, 0, ((size_t)v.nclus + 2) * 4); memset(win, 0, v.nclus + 2);
    look();
    unmovable();
    batch = (4u << 20) / v.cs;
    if (batch > 4096) batch = 4096;
    mv = mem(0, (batch + 1) * sizeof *mv);
    u32 frag0 = frag, files0 = files, pct = files ? frag * 100 / files : 0;
    if (frag && !pct) pct = 1;
    char t[700];
    main_screen();
    snprintf(t, sizeof t, "%u of %u files and directories on %s are fragmented (%u%%).", frag0, files0, target, pct);
    if (o_check) { report(t, CYAN); leave(0); }
    if (!count_free()) fatal("There is no free space on %s. Delete some files and try again.", target);
    if (!mode) {
        static const char *const b[] = { "Full", "Quick", "Exit" };
        int n = (int)strlen(t);
        snprintf(t + n, sizeof t - n, "\n\nFull: defragment files and move all free space together.\nQuick: defragment files only.%s\n\nClose all other programs before you continue.",
                 frag0 ? "" : "\n\nThis drive does not need to be defragmented.");
        int k = msgbox("Defragment", t, b, 3);
        if (k == 2) leave(0);
        mode = k + 1;
    } else if (!gui) printf("%s\nDefragmenting...\n", t);
#ifdef __DJGPP__
    /* The current directory: DOS remembers its cluster (FreeDOS), so it is
       the root meanwhile, and looked up again after. */
    static char cwd[80];
    int dn = target[1] == ':' ? target[0] - 'A' + 1 : 0;
    if (dn) {
        memset(&r, 0, sizeof r);
        r.h.ah = 0x47; r.h.dl = dn; r.x.ds = __tb >> 4; r.x.si = __tb & 15;
        __dpmi_int(0x21, &r);
        char p[84];
        dosmemget(__tb, 67, p + 3); p[70] = 0; p[0] = target[0]; p[1] = ':'; p[2] = '\\';
        strcpy(cwd, p);
        dosmemput("X:\\", 4, __tb); dosmemput(target, 1, __tb);
        memset(&r, 0, sizeof r); r.h.ah = 0x3B; r.x.ds = __tb >> 4; r.x.dx = __tb & 15; __dpmi_int(0x21, &r);
    }
#endif
    u32 left = mode == 1 ? full() : quick();
    info_sector();
    settle();
    working(1, 1, -1);
    recheck();
    int bad = found - info_wrong > 0;
    look();
    done_to = mode == 1 ? v.nclus + 2 : done_to;
    map();
#ifdef __DJGPP__
    if (dn) { dosmemput(cwd, strlen(cwd) + 1, __tb); memset(&r, 0, sizeof r); r.h.ah = 0x3B; r.x.ds = __tb >> 4; r.x.dx = __tb & 15; __dpmi_int(0x21, &r); }
#endif
    if (bad) snprintf(t, sizeof t, "%s was defragmented, but errors were found on it afterward. Run SCANDISK now.", target);
    else {
        int n = snprintf(t, sizeof t, "%s has been defragmented. No errors were found when the drive was checked afterward.\n\nFragmented before: %u\nFragmented now: %u", target, frag0, frag);
        if (frag && left) snprintf(t + n, sizeof t - n, "\n\n%u file%s could not be defragmented because there is not enough free space in one piece. Try DEFRAG /FULL.", left, left == 1 ? "" : "s");
        else if (frag) snprintf(t + n, sizeof t - n, "\n\nThe remaining files cannot be moved safely, or are too large to fit around files that cannot be moved.");
    }
    report(t, bad ? RED : GREEN);
    leave(bad ? 2 : 0);
    return 0;
}
