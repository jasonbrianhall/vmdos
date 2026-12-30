/* SCANDISK: checks a FAT12/16/32 drive and repairs it.
     SCANDISK [d: | image] [/SURFACE] [/AUTOFIX [/NOSAVE]] [/CHECKONLY] [/TEXT]
   vmdos's own (nothing of Microsoft's in it), on the disk layer of FSCK
   (third_party/fsck/src/devio.c: INT 21h AX=7305h, or an image file).

   Stages: boot sector; the FATs (against each other); directories and files
   (names, long names, chains, cross-links, sizes); lost clusters and the free
   count; with /SURFACE or when asked, every cluster read.

   Nothing is written while it looks: the FAT, the directory sectors and the
   cluster copies a repair needs are kept in memory and written together at
   the end, so quitting before that changes nothing. Data is kept where it
   can be: what is cut off a file, and lost chains, become FILEnnnn.CHK in the
   root (whole lost directories DIRnnnn.CHK); a file cross-linked with another
   gets its own copy of the shared clusters. Then the drive is checked again.

   Exit: 0 no errors, 1 errors, all repaired, 2 errors left, 3 not checked.
   Build: tools/build-scandisk.sh (DJGPP; "host": Linux, for images, text only) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <ctype.h>
#include <fcntl.h>
#ifdef __DJGPP__
#include <conio.h>
#include <dpmi.h>
#include <dos.h>
#include <time.h>
#include <unistd.h>
#endif
#include "devio.h"

typedef uint8_t u8; typedef uint16_t u16; typedef unsigned int u32; typedef uint64_t u64;
#define SS 512u
#define EOC 0x0FFFFFFFu
#define BAD 0x0FFFFFF7u

static int g16(const u8 *p) { return p[0] | p[1] << 8; }
static u32 g32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static void p16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void p32(u8 *p, u32 v) { p16(p, v); p16(p + 2, v >> 16); }

/* ---- options, counts, the screen ---- */
static int o_check, o_auto, o_nosave, o_surface, o_text, quiet;
static int found, fixed, unfixed, all_yes;
static const char *target;
static int fd = -1;
static void leave(int code) __attribute__((noreturn));

static const char *const stage_name[] = { "Boot sector", "File allocation tables", "Directories and files", "Lost clusters and free space", "Surface scan" };
static int stage = -1;

#ifdef __DJGPP__
static int gui;
#define BG (BLUE << 4)
static void at(int x, int y, int attr, const char *f, ...)
{
    char b[256]; va_list a;
    va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
    for (int i = 0; b[i] && x + i < 80; i++) ScreenPutChar((u8)b[i], attr, x + i, y);
}
static void fill(int x, int y, int w, int h, int c, int attr) { for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) ScreenPutChar(c, attr, x + i, y + j); }
static int mouse, mx, my;
static void mint(int ax, __dpmi_regs *r) { memset(r, 0, sizeof *r); r->x.ax = ax; __dpmi_int(0x33, r); }
static void pointer(int on) { __dpmi_regs r; if (mouse) mint(on ? 1 : 2, &r); }
#define CLICK 0x200                                         /* at mx, my */
static int input(int wait)                                  /* a key (0x100 | scan code for arrows and such), CLICK, or 0 */
{
    static int down;
    int k = 0;
    if (wait) pointer(1);
    do {
        if (kbhit()) { k = getch(); if (!k || k == 0xE0) k = 0x100 | getch(); break; }
        if (mouse) {
            __dpmi_regs r;
            mint(3, &r);
            int b = r.x.bx & 1;
            if (b && !down) { mx = r.x.cx / 8; my = r.x.dx / 8; k = CLICK; }
            down = b;
        }
        if (wait && !k) __dpmi_yield();
    } while (wait && !k);
    if (wait) pointer(0);
    return k;
}
#define BTN (CYAN << 4)
#define BAR (LIGHTGRAY << 4)
static u32 t_start;
static void bottom(void)
{
    fill(0, 24, 80, 1, ' ', BAR);
    at(1, 24, BTN | WHITE, " P Pause ");
    at(12, 24, BTN | WHITE, " Esc Quit ");
    at(26, 24, BAR, "No changes are made until the check finishes");
}
static void draw(void)
{
    fill(0, 0, 80, 25, ' ', BG | LIGHTGRAY);
    fill(0, 0, 80, 1, ' ', BTN | WHITE);
    at(2, 0, BTN | WHITE, "SCANDISK");
    at(78 - (int)strlen("vmdos"), 0, BTN | BLACK, "vmdos");
    at(3, 2, BG | WHITE, "Checking %.60s", target);
    bottom();
}
static void counts(void)
{
    u32 s = (u32)((uclock() / UCLOCKS_PER_SEC) - t_start);
    at(50, 6, BG | LIGHTGRAY, "Time       %02u:%02u", s / 60, s % 60);
    at(50, 8, BG | (found ? YELLOW : LIGHTGRAY), "Problems   %d", found);
    at(50, 9, BG | (fixed ? LIGHTGREEN : LIGHTGRAY), "To fix     %d", fixed);
}
/* A question. tone: the title bar's color. The last button is Esc's. */
static int tone = CYAN;
static int msgbox(const char *title, const char *text, const char *const *btn, int nb)
{
    static u8 save[80 * 25 * 2];
    int w = 68, x = 6, lines = 1, col = 0, bw = 0;
    char out[14][64];
    memset(out, 0, sizeof out);
    for (const char *p = text; *p && lines < 14; ) {              /* wrapped at blanks */
        if (*p == '\n') { lines++; col = 0; p++; continue; }
        int n = (int)strcspn(p, " \n");
        if (n > 60) n = 60;
        if (col + n > 60) { lines++; col = 0; if (lines > 14) { lines = 14; break; } }
        memcpy(out[lines - 1] + col, p, n); col += n; p += n;
        while (*p == ' ') { if (col < 61) out[lines - 1][col++] = ' '; p++; }
    }
    int h = lines + 6, y = (25 - h) / 2, sel = 0, a = BAR, bx[5], k;
    for (int i = 0; i < nb; i++) bw += (int)strlen(btn[i]) + 6;
    for (int i = 0, q = x + (w - bw + 2) / 2; i < nb; i++) { bx[i] = q; q += (int)strlen(btn[i]) + 6; }
    ScreenRetrieve(save);
    for (int j = 1; j <= h; j++) for (int i = 2; i < w + 2; i++) if (y + j < 25 && x + i < 80) ScreenPutChar(save[((y + j) * 80 + x + i) * 2], DARKGRAY, x + i, y + j);
    fill(x, y, w, h, ' ', a);
    fill(x, y, w, 1, ' ', tone << 4 | WHITE);
    at(x + 2, y, tone << 4 | WHITE, "%s", title);
    for (int i = 0; i < lines; i++) at(x + 4, y + 2 + i, a, "%s", out[i]);
    for (;;) {
        for (int i = 0; i < nb; i++) {
            int t = i == sel ? GREEN << 4 | WHITE : BLUE << 4 | WHITE;       /* (backgrounds past LIGHTGRAY blink) */
            at(bx[i], y + h - 2, t, "  %s  ", btn[i]);
            at(bx[i] + 2, y + h - 2, (t & 0xF0) | YELLOW, "%c", btn[i][0]);
        }
        k = input(1);
        if (k == CLICK) {
            int hit = -1;
            for (int i = 0; i < nb; i++) if (my == y + h - 2 && mx >= bx[i] && mx < bx[i] + (int)strlen(btn[i]) + 4) hit = i;
            if (hit >= 0) { sel = hit; break; }
            continue;
        }
        if (k == 0x14B || k == 0x10F) sel = (sel + nb - 1) % nb;
        else if (k == 0x14D || k == 9) sel = (sel + 1) % nb;
        else if (k == 27) { sel = nb - 1; break; }
        else if (k == 13 || k == ' ') break;
        else if (k < 0x100) {
            int i;
            for (i = 0; i < nb; i++) if (toupper(k) == btn[i][0]) break;
            if (i < nb) { sel = i; break; }
        }
    }
    ScreenUpdate(save);
    tone = CYAN;
    return sel;
}
#else
#define gui 0
static int tone;
#define RED 0
#define GREEN 0
#define BROWN 0
static int msgbox(const char *t, const char *x, const char *const *b, int n) { (void)t; (void)x; (void)b; return n - 1; }
#endif

static void set_stage(int s)
{
    if (quiet) return;
    stage = s;
#ifdef __DJGPP__
    if (gui) {
        fill(0, 4, 80, 19, ' ', BG);
        for (int i = 0; i < 5; i++) {
            if (i == 4 && !o_surface) continue;
            at(5, 6 + i * 2, BG | (i < s ? LIGHTGREEN : YELLOW), "%c", i < s ? 0xFB : i == s ? 0x10 : 0xFA);
            at(8, 6 + i * 2, BG | (i == s ? WHITE : i < s ? LIGHTGRAY : CYAN), "%s", stage_name[i]);
        }
        counts();
        return;
    }
#endif
    if (s < 5) printf("%s ...\n", stage_name[s]);
}
static void progress(u32 done, u32 total, const char *what)
{
#ifdef __DJGPP__
    if (!gui || quiet) return;
    int k = input(0);
    if (k == CLICK) k = my != 24 ? 0 : mx >= 1 && mx < 10 ? 'P' : mx >= 12 && mx < 22 ? 27 : 0;
    if (toupper(k & 0xFF) == 'P' && k < 0x100) { static const char *const b[] = { "Continue" }; msgbox("Paused", "The check is paused.", b, 1); }
    if (k == 27) {
        static const char *const b[] = { "Go on", "Quit" };
        if (msgbox("Quit", stage == 4 ? "Stop the surface scan? Any bad sectors found so far will not be repaired." : "Stop checking this drive? No repairs from this check have been made.", b, 2) == 1) leave(3);
    }
    static u32 last_t;
    static int last = -1, last_s = -1;
    u32 now = (u32)(uclock() * 8 / UCLOCKS_PER_SEC);
    int p = total ? (int)((u64)done * 100 / total) : 0;
    if (p > 100) p = 100;
    if (p == last && now == last_t && stage == last_s) return;    /* the screen 8 times a second at most */
    last = p; last_t = now; last_s = stage;
    counts();
    fill(5, 20, 64, 1, 0xDB, BG | DARKGRAY);
    fill(5, 20, p * 64 / 100, 1, 0xDB, BG | LIGHTCYAN);
    at(71, 20, BG | WHITE, "%3d%%", p);
    if (what) at(5, 22, BG | LIGHTGRAY, "%-70.70s", what);
#else
    (void)done; (void)total; (void)what;
#endif
}

/* A problem: 1 when it is to be repaired. */
static int problem(const char *fix, const char *f, ...)
{
    char b[500]; va_list a;
    va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
    found++;
    if (quiet) { unfixed++; return 0; }
    int yes;
    if (gui) {
        if (o_check || all_yes) yes = !o_check;
        else {
            static const char *const btn[] = { "Fix it", "Don't fix", "Always fix", "Quit" };
            char t[800];
            snprintf(t, sizeof t, "%s\n\nRepair: %s.", b, fix);
            tone = BROWN;
            int k = msgbox("Problem found", t, btn, 4);
            if (k == 3) leave(3);
            if (k == 2) all_yes = 1;
            yes = k != 1;
        }
    } else {
        printf("  %s\n", b);
        if (o_check) yes = 0;
        else if (o_auto || all_yes) { yes = 1; printf("    Repair: %s.\n", fix); }
        else {
            char l[20];
            printf("    Repair (%s)? [Y]es, [N]o, [A]ll, [Q]uit: ", fix); fflush(stdout);
            if (!fgets(l, sizeof l, stdin)) l[0] = 'Q';
            int c = toupper((u8)l[0]);
            if (c == 'Q') leave(3);
            if (c == 'A') all_yes = 1;
            yes = c == 'A' || c == 'Y';
        }
    }
    if (yes) fixed++; else unfixed++;
    return yes;
}
static void fatal(const char *f, ...)
{
    char b[300]; va_list a;
    va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
    static const char *const ok[] = { "Quit" };
    if (gui) { tone = RED; msgbox("Unable to check this drive", b, ok, 1); } else fprintf(stderr, "SCANDISK: %s\n", b);
    leave(3);
}
static void *mem(void *old, size_t n)
{
    void *p = realloc(old, n ? n : 1);
    if (!p) fatal("There is not enough memory to check a drive this large. No changes were made.");
    return p;
}

/* ---- sectors, with what is to be written kept in memory ---- */
struct ov { u32 lba; struct ov *next; u8 d[SS]; };
static struct ov *ovh[1024];
static int rd_raw(u32 lba, u32 n, void *b)
{
#ifdef SCANDISK_TEST                                       /* SCANBAD=lba: that sector can't be read */
    const char *e = getenv("SCANBAD");
    if (e && (u32)atol(e) >= lba && (u32)atol(e) < lba + n) return -1;
#endif
    return pread(fd, b, (size_t)n * SS, (dev_off_t)lba * SS) == (ssize_t)(n * SS) ? 0 : -1;
}
static int wr_raw(u32 lba, u32 n, const void *b) { return pwrite(fd, b, (size_t)n * SS, (dev_off_t)lba * SS) == (ssize_t)(n * SS) ? 0 : -1; }
static struct ov *ov_find(u32 lba) { struct ov *o = ovh[lba & 1023]; while (o && o->lba != lba) o = o->next; return o; }
static int rd(u32 lba, u32 n, u8 *b)
{
    int e = rd_raw(lba, n, b);
    if (e) for (u32 i = 0; i < n; i++) if (rd_raw(lba + i, 1, b + i * SS)) memset(b + i * SS, 0, SS);
    for (u32 i = 0; i < n; i++) { struct ov *o = ov_find(lba + i); if (o) memcpy(b + i * SS, o->d, SS); }
    return e;
}
static u8 *change(u32 lba)                                  /* the sector, to be changed */
{
    struct ov *o = ov_find(lba);
    if (!o) {
        o = mem(0, sizeof *o);
        rd(lba, 1, o->d);
        o->lba = lba; o->next = ovh[lba & 1023]; ovh[lba & 1023] = o;
    }
    return o->d;
}

/* ---- the volume ---- */
static struct { u32 spc, res, nfat, nroot, total, fatsz, rootclus, info, data, rootsec, nclus, cs; int type, media, active, mirror; } v;
static u8 *fat, *fdirty;                                    /* the FAT; which of its sectors changed */
static u32 *owner, freehint;                                /* cluster -> node + 1 */
static struct copy { u32 from, to; } *copies;
static u32 n_copies;

struct node { int dir; u32 idx, start, size, nlfn; u8 attr, isdir; char name[13]; };
static struct node *nd;
static int n_nd, cap_nd;

static int valid(u32 c) { return c >= 2 && c < v.nclus + 2; }
static u32 fraw(u32 c)
{
    if (v.type == 32) return g32(fat + c * 4) & 0x0FFFFFFF;
    if (v.type == 16) return (u32)g16(fat + c * 2);
    u32 x = (u32)g16(fat + c + c / 2);
    return c & 1 ? x >> 4 : x & 0xFFF;
}
static u32 get(u32 c)                                       /* 0 free, BAD, EOC, else what's there */
{
    u32 x = fraw(c), top = v.type == 32 ? 0x0FFFFFFF : v.type == 16 ? 0xFFFF : 0xFFF;
    if (x >= top - 7) return EOC;
    if (x == top - 8) return BAD;
    return x;
}
static void put(u32 c, u32 x)
{
    u32 o;
    if (v.type == 32) { o = c * 4; p32(fat + o, (g32(fat + o) & 0xF0000000u) | (x & 0x0FFFFFFF)); }
    else if (v.type == 16) { o = c * 2; p16(fat + o, x); }
    else { o = c + c / 2; u32 w = (u32)g16(fat + o); p16(fat + o, c & 1 ? (w & 0xF) | (x & 0xFFF) << 4 : (w & 0xF000) | (x & 0xFFF)); fdirty[(o + 1) / SS] = 1; }
    fdirty[o / SS] = 1;
}
static u32 clba(u32 c) { return v.data + (c - 2) * v.spc; }
static u32 alloc(int id)
{
    for (u32 k = 0; k < v.nclus; k++) {
        u32 c = 2 + (freehint + k) % v.nclus;
        if (!get(c) && !owner[c]) { put(c, EOC); owner[c] = (u32)id + 1; freehint = c - 1; return c; }
    }
    return 0;
}
static void add_copy(u32 from, u32 to)
{
    if (!(n_copies & 255)) copies = mem(copies, (n_copies + 256) * sizeof *copies);
    copies[n_copies].from = from; copies[n_copies++].to = to;
}

static const char *path(int id)
{
    static char r[2][300];
    static int w;
    char *b = r[w ^= 1], *p = b + 299;
    *p = 0;
    if (!id) return "the root directory";
    for (; id; id = nd[id].dir) {
        int n = (int)strlen(nd[id].name);
        if (p - b < n + 5) { p -= 3; memcpy(p, "...", 3); break; }
        p -= n; memcpy(p, nd[id].name, n); *--p = '\\';
    }
    return p;
}

/* entry idx of directory node dir: where it is (0: past its end) */
static u32 ent_lba(int dir, u32 idx)
{
    u32 s = idx / 16;
    if (!dir && v.type != 32) return idx < v.nroot ? v.rootsec + s : 0;
    u32 c = nd[dir].start, steps = 0;
    for (u32 k = s / v.spc; k; k--) { c = get(c); if (!valid(c) || ++steps > v.nclus) return 0; }
    return clba(c) + s % v.spc;
}
static u8 *ent(int dir, u32 idx) { u32 l = ent_lba(dir, idx); return l ? change(l) + idx % 16 * 32 : 0; }
static void set_start(int id, u32 c) { nd[id].start = c; u8 *e = ent(nd[id].dir, nd[id].idx); p16(e + 26, c); if (v.type == 32) p16(e + 20, c >> 16); }
static void set_size(int id, u32 s) { nd[id].size = s; p32(ent(nd[id].dir, nd[id].idx) + 28, s); }
static void drop(int id)                                    /* the entry and its long name */
{
    for (u32 k = 0; k <= nd[id].nlfn; k++) *ent(nd[id].dir, nd[id].idx - k) = 0xE5;
    nd[id].isdir = 0;
}

/* Chains to end here, once every file was looked at: another one may go on
   through the same clusters, and needs what comes after. */
static u32 *cuts, n_cuts;
static void cut_later(u32 c) { if (!(n_cuts & 255)) cuts = mem(cuts, (n_cuts + 256) * 4); cuts[n_cuts++] = c; }
static void do_cuts(void) { for (u32 i = 0; i < n_cuts; i++) put(cuts[i], EOC); n_cuts = 0; }

/* The clusters of node id: its chain followed, claimed and put right. How
   many are its own; for a directory 0 means it is not to be read. */
static u32 chain(int id)
{
    struct node *n = &nd[id];
    int dir = n->isdir;
    u32 need = dir ? 0xFFFFFFFFu : (u32)(((u64)n->size + v.cs - 1) / v.cs), c = n->start, prev = 0, cnt = 0, extra = 0;
    if (!c) {
        if (dir) { if (problem("remove the directory entry", "The directory %s has no starting cluster.", path(id))) drop(id); n->isdir = 0; return 0; }
        if (n->size && problem("set the file size to 0", "%s is listed as %u bytes, but has no data on the disk.", path(id), n->size)) set_size(id, 0);
        return 0;
    }
    if (!valid(c) || !get(c) || get(c) == BAD) {
        if (dir) { if (problem("remove the directory entry", "The directory %s starts at an invalid or unused cluster (%u).", path(id), c)) drop(id); n->isdir = 0; return 0; }
        if (problem("set the file size to 0", "%s starts at an invalid or unused cluster (%u), so its data cannot be found.", path(id), c)) { set_start(id, 0); set_size(id, 0); }
        return 0;
    }
    if (!dir && !n->size) {
        if (owner[c] ? problem("clear the starting cluster", "%s is empty, but points to clusters used by another file.", path(id))
                     : problem("detach the clusters and treat them as lost clusters", "%s is empty, but has disk space assigned to it.", path(id))) { set_start(id, 0); return 0; }
        need = 0xFFFFFFFFu;
    }
    for (;;) {
        if (owner[c]) {
            int o = (int)owner[c] - 1;
            if (o == id) {                                          /* (prev is set: it came round) */
                if (problem("end the chain at the point where it repeats", "The cluster chain for %s loops back on itself.", path(id))) put(prev, EOC);
                break;
            }
            if (dir) {
                if (problem(prev ? "end the directory before the shared cluster" : "remove the directory entry", "The directory %s and %s are cross-linked at cluster %u.", path(id), path(o), c)) {
                    if (prev) put(prev, EOC); else drop(id);
                }
                if (!prev) { n->isdir = 0; return 0; }
                break;
            }
            if (problem("give each file its own copy of the shared data. Check both files afterward, because one of them is probably damaged",
                        "%s and %s are cross-linked at cluster %u.", path(id), path(o), c)) {
                u32 d = c;
                while (cnt < need) {
                    u32 t = alloc(id);
                    if (!t) break;                                  /* the disk is full: cut here */
                    add_copy(d, t);
                    if (prev) put(prev, t); else set_start(id, t);
                    prev = t; cnt++;
                    d = get(d);
                    if (!valid(d) || !get(d) || get(d) == BAD) break;
                }
                if (prev) put(prev, EOC); else set_start(id, 0);
            } else return cnt;                                      /* (its length can't be judged) */
            break;
        }
        owner[c] = (u32)id + 1; cnt++; prev = c;
        u32 x = get(c);
        if (x == EOC) break;
        if (!valid(x) || !get(x) || get(x) == BAD) {
            if (problem("end the chain at that point", "The cluster chain for %s is broken after %u cluster%s.", path(id), cnt, cnt == 1 ? "" : "s")) put(c, EOC);
            break;
        }
        if (cnt == need && !extra) {
            if (problem("detach the extra clusters and treat them as lost clusters", "%s has more disk space assigned to it than its size (%u bytes) requires.", path(id), n->size)) { cut_later(c); break; }
            extra = 1;
        }
        c = x;
    }
    if (!dir && n->size && (u64)cnt * v.cs < n->size) {
        if (problem("correct the file size", "%s is listed as %u bytes, but only %u bytes are on the disk.", path(id), n->size, cnt * v.cs)) set_size(id, cnt * v.cs);
    }
    return cnt;
}

static int add_node(int dir, u32 idx, const u8 *e, u32 nlfn)
{
    if (n_nd == cap_nd) { cap_nd = cap_nd ? cap_nd * 2 : 1024; nd = mem(nd, (size_t)cap_nd * sizeof *nd); }
    struct node *n = &nd[n_nd];
    memset(n, 0, sizeof *n);
    n->dir = dir; n->idx = idx; n->nlfn = nlfn; n->attr = e[11];
    n->start = (u32)g16(e + 26) | (v.type == 32 ? (u32)g16(e + 20) << 16 : 0);
    n->size = g32(e + 28);
    n->isdir = (e[11] & 0x10) != 0;
    int k = 0;
    for (int i = 0; i < 8 && e[i] != ' '; i++) n->name[k++] = (char)(i || e[0] != 5 ? e[i] : 0xE5);
    if (e[8] != ' ') { n->name[k++] = '.'; for (int i = 8; i < 11 && e[i] != ' '; i++) n->name[k++] = (char)e[i]; }
    return n_nd++;
}

static int bad_name(const u8 *e)
{
    if (e[0] == ' ' || e[0] == '.') return 1;
    for (int i = 0; i < 11; i++) if ((e[i] < 32 && !(i == 0 && e[i] == 5)) || e[i] == 0x7F || strchr("\"*./:<>?\\|", e[i])) return 1;
    return 0;
}
static u8 lsum(const u8 *n) { u8 s = 0; for (int i = 0; i < 11; i++) s = (u8)((s >> 1 | s << 7) + n[i]); return s; }

struct nm { u8 n[11]; u32 idx, nlfn; };
static int nmcmp(const void *a, const void *b) { int r = memcmp(a, b, 11); return r ? r : ((const struct nm *)a)->idx < ((const struct nm *)b)->idx ? -1 : 1; }

/* A directory: all of its entries looked at, a node for each file and directory. */
static u32 did;                                             /* clusters gone through (the progress bar) */
static u32 used_total;
static void directory(int id)
{
    u32 n, sect;
    u8 *b;
    if (!id && v.type != 32) {
        sect = (v.nroot + 15) / 16; b = mem(0, sect * SS); n = v.nroot;
        if (rd(v.rootsec, sect, b)) problem("treat the unreadable part as empty", "Part of the root directory cannot be read.");
    } else {
        u32 cl = 0, c = nd[id].start, lim = 0;
        for (; valid(c) && owner[c] == (u32)id + 1 && lim <= v.nclus; c = get(c), lim++) cl++;
        if ((u64)cl * v.cs > 65536u * 32) cl = 65536u * 32 / v.cs;    /* DOS's most */
        if (!cl) return;
        b = mem(0, (size_t)cl * v.cs);
        c = nd[id].start;
        int e = 0;
        for (u32 k = 0; k < cl; k++, c = get(c)) e |= rd(clba(c), v.spc, b + k * v.cs);
        if (e) problem("treat the unreadable part as empty", "Part of the directory %s cannot be read.", path(id));
        n = cl * v.cs / 32;
    }
    u32 i = 0;
    if (id) {
        int d0 = !memcmp(b, ".          ", 11), d1 = !memcmp(b + 32, "..         ", 11);
        if (!d0 && !d1) {
            u64 cl = (u64)n * 32;
            if (problem("convert it to a file. Any files it contained will be recovered as lost clusters",
                        "%s is listed as a directory, but does not contain valid directory data.", path(id))) {
                u8 *e = ent(nd[id].dir, nd[id].idx);
                e[11] &= (u8)~0x10;
                nd[id].isdir = 0;
                set_size(id, (u32)cl);
            }
            free(b);
            return;
        }
        u32 up = nd[id].dir ? nd[nd[id].dir].start : 0;
        for (int k = 0; k < 2; k++) {
            u8 *e = b + k * 32;
            u32 is = (u32)g16(e + 26) | (v.type == 32 ? (u32)g16(e + 20) << 16 : 0), want = k ? up : nd[id].start;
            if ((k ? d1 : d0) && is == want && (e[11] & 0x10)) continue;
            if (problem("correct the entry", "The \"%s\" entry in %s does not point to %s.", k ? ".." : ".", path(id), k ? "its parent directory" : "the directory itself")) {
                u8 *w = ent(id, (u32)k);
                if (!(k ? d1 : d0)) { memset(w, 0, 32); memset(w, ' ', 11); w[0] = '.'; if (k) w[1] = '.'; }
                w[11] = 0x10; p16(w + 26, want); p16(w + 20, v.type == 32 ? want >> 16 : 0); p32(w + 28, 0);
            }
        }
        i = 2;
    }
    struct nm *names = 0;
    int label = 0;
    u32 n_names = 0, *orphan = 0, n_orphan = 0, run = 0;
    int ord = 0; u8 sum = 0;                                         /* the long name under way: run entries before i, next ordinal */
    #define ORPHAN() do { for (u32 q = 0; q < run; q++) { if (!(n_orphan & 255)) orphan = mem(orphan, (n_orphan + 256) * 4); orphan[n_orphan++] = i - run + q; } run = 0; ord = 0; } while (0)
    for (; i < n; i++) {
        const u8 *e = b + i * 32;
        if (!e[0]) {                                                 /* the end: for DOS, whatever comes after */
            u32 good = 0, bad = 0, last = i;
            for (u32 q = i; q < n; q++) {
                const u8 *x = b + q * 32;
                if (!x[0] || x[0] == 0xE5) { for (int z = 1; !x[0] && z < 32; z++) if (x[z]) { bad++; last = q; break; } continue; }
                last = q;
                if ((x[11] & 0x3F) == 0x0F) continue;
                u32 st = (u32)g16(x + 26) | (v.type == 32 ? (u32)g16(x + 20) << 16 : 0);
                if (!bad_name(x) && !(x[11] & 0xC8) && (st ? valid(st) && get(st) && !owner[st] : !g32(x + 28))) good++; else bad++;
            }
            if (last > i && good > bad) {
                if (!problem("restore the hidden entries", "Damage in %s is hiding %u director%s that should be listed.", path(id), good, good == 1 ? "y entry" : "y entries")) break;
                for (u32 q = i; q < last; q++) if (!b[q * 32]) { b[q * 32] = 0xE5; *ent(id, q) = 0xE5; }
                i--;
                continue;
            }
            if (last > i && problem("clear the leftover data", "%s has leftover data after its last entry. DOS ignores it, but other operating systems may not.", path(id)))
                for (u32 q = i; q <= last; q++) memset(ent(id, q), 0, 32);
            break;
        }
        if (e[0] == 0xE5) { ORPHAN(); continue; }
        if ((e[11] & 0x3F) == 0x0F) {
            int o = e[0] & 0x3F;
            if (e[0] & 0x40) { ORPHAN(); ord = o; sum = e[13]; }
            else if (!run || o != ord || e[13] != sum) { ORPHAN(); ord = -1; }
            run++;
            ord = ord > 0 && !g16(e + 26) && !e[12] ? ord - 1 : -1;
            continue;
        }
        if (!id && !label && (e[11] & 0xDF) == 8 && !g16(e + 26) && !g32(e + 28) && !bad_name(e)) { ORPHAN(); label = 1; continue; }   /* the volume label */
        if (run && (ord != 0 || lsum(e) != sum)) ORPHAN();
        if (bad_name(e) || (e[11] & 0xC8)) {
            u32 nl = run;
            run = 0; ord = 0;
            if (problem("remove the entry. Any data it used will be treated as lost clusters", "%s contains a damaged entry (number %u).", path(id), i))
                for (u32 q = 0; q <= nl; q++) *ent(id, i - q) = 0xE5;
            continue;
        }
        if (!(n_names & 255)) names = mem(names, (n_names + 256) * sizeof *names);
        memcpy(names[n_names].n, e, 11); names[n_names].idx = i; names[n_names++].nlfn = run;
        int k = add_node(id, i, e, run);
        run = 0; ord = 0;
        if (nd[k].isdir && nd[k].size && problem("set the size to 0", "The directory %s has an invalid size.", path(k))) set_size(k, 0);
        if (!(n_nd & 15)) progress(did, used_total, path(k));
        int was = nd[k].isdir;
        did += chain(k);
        if (was && !nd[k].isdir) n_names--;                          /* taken out: its name is free */
    }
    ORPHAN();
    if (n_orphan && problem("remove them", "%s contains %u invalid long file name entr%s.", path(id), n_orphan, n_orphan == 1 ? "y" : "ies"))
        for (u32 q = 0; q < n_orphan; q++) *ent(id, orphan[q]) = 0xE5;
    if (n_names > 1) {
        qsort(names, n_names, sizeof *names, nmcmp);
        u32 num = 0, uniq = n_names;
        for (u32 q = 1; q < uniq; q++) {
            if (memcmp(names[q].n, names[q - 1].n, 11)) continue;
            u8 nn[11];
            memcpy(nn, names[q].n, 11);
            for (;; num++) {
                char x[8];
                u32 z;
                snprintf(x, sizeof x, "%03u", num % 1000); memcpy(nn + 8, x, 3);
                for (z = 0; z < n_names && memcmp(names[z].n, nn, 11); z++) ;
                if (z == n_names || num > 999) break;
            }
            if (num > 999) break;
            if (problem("rename the second entry", "%s contains two entries named %.8s %.3s.", path(id), names[q].n, names[q].n + 8)) {
                for (u32 z = 1; z <= names[q].nlfn; z++) *ent(id, names[q].idx - z) = 0xE5;
                memcpy(ent(id, names[q].idx), nn, 11);
            }
            num++;
        }
    }
    free(names); free(orphan); free(b);
}
static int walked;
static void walk(void) { for (; walked < n_nd; walked++) if (!walked || nd[walked].isdir) directory(walked); do_cuts(); }

/* ---- lost chains ---- */
static u32 root_cur;
static int root_add(const char *name11, u8 attr, u32 start, u32 size)   /* its node, or -1: no room */
{
    for (;; root_cur++) {
        if (root_cur >= 65535) return -1;
        u32 l = ent_lba(0, root_cur);
        if (!l) {
            if (v.type != 32) return -1;
            u32 c = nd[0].start, x, t = alloc(0);
            if (!t) return -1;
            while (valid(x = get(c))) c = x;
            put(c, t);
            for (u32 k = 0; k < v.spc; k++) memset(change(clba(t) + k), 0, SS);
            l = ent_lba(0, root_cur);
        }
        u8 s[SS];
        rd(l, 1, s);
        u8 was = s[root_cur % 16 * 32];
        if (was && was != 0xE5) continue;
        u8 *e = ent(0, root_cur);
        memset(e, 0, 32);
        memcpy(e, name11, 11); e[11] = attr;
        p16(e + 24, 0x21); p16(e + 26, start); if (v.type == 32) p16(e + 20, start >> 16);
        p32(e + 28, size);
        if (!was) { u8 *z = ent_lba(0, root_cur + 1) ? ent(0, root_cur + 1) : 0; if (z) *z = 0; }   /* the end mark moves on */
        return add_node(0, root_cur++, e, 0);
    }
}
static int chk_no;
static void chk_first(void)                                 /* past the FILEnnnn.CHK and DIRnnnn.CHK there are */
{
    chk_no = 0;
    for (int i = 1; i < n_nd; i++) {
        const char *s = nd[i].name;
        int k = !strncmp(s, "FILE", 4) ? 4 : !strncmp(s, "DIR", 3) ? 3 : 0;
        if (!nd[i].dir && k && isdigit((u8)s[k]) && strstr(s, ".CHK") && atoi(s + k) >= chk_no) chk_no = atoi(s + k) + 1;
    }
}
static int is_lost(u32 c) { return !owner[c] && get(c) && get(c) != BAD; }
static u32 lost_dir_up(u32 c, int *isdir)
{
    u8 s[SS];
    *isdir = 0;
    if (rd(clba(c), 1, s) || memcmp(s, ".          ", 11) || memcmp(s + 32, "..         ", 11) || !(s[11] & 0x10) || !(s[43] & 0x10)) return 0;
    if (((u32)g16(s + 26) | (v.type == 32 ? (u32)g16(s + 20) << 16 : 0)) != c) return 0;
    *isdir = 1;
    return (u32)g16(s + 58) | (v.type == 32 ? (u32)g16(s + 52) << 16 : 0);
}
static u32 cut(u32 c, u32 mark)                             /* a lost chain, ended where it stops being one */
{
    u32 n = 0;
    for (;;) {
        owner[c] = mark; n++;
        u32 x = get(c);
        if (x == EOC) return n;
        if (!valid(x) || !is_lost(x)) { put(c, EOC); return n; }
        c = x;
    }
}
static void lost(void)
{
    u32 n = 0, chains = 0, end = v.nclus + 2;
    u8 *next = mem(0, end / 8 + 1);                                  /* a lost cluster before it leads here */
    memset(next, 0, end / 8 + 1);
    for (u32 c = 2; c < end; c++) if (is_lost(c)) { n++; u32 x = get(c); if (valid(x)) next[x / 8] |= (u8)(1u << (x & 7)); }
    for (u32 c = 2; c < end; c++) if (is_lost(c) && !(next[c / 8] >> (c & 7) & 1)) chains++;
    if (!n) { free(next); return; }
    if (!chains) chains = 1;
    int keep = 1, go = 0;
    char t[260];
    snprintf(t, sizeof t, "Found %u lost cluster%s in %u chain%s (%u KB). This space is marked as in use, but does not belong to any file.", n, n == 1 ? "" : "s", chains, chains == 1 ? "" : "s", (u32)((u64)n * v.cs / 1024));
    if (!quiet && !o_check && !o_auto && !all_yes) {
        found++;
        if (gui) {
            static const char *const b[] = { "Save", "Delete", "Ignore", "Quit" };
            strcat(t, "\n\nDo you want to save the lost data as files (such as FILE0000.CHK) in the root directory, or delete it to free up space?");
            tone = BROWN;
            int k = msgbox("Lost clusters", t, b, 4);
            if (k == 3) leave(3);
            go = k < 2; keep = k == 0;
        } else {
            char l[20];
            printf("  %s\n    [S]ave as files, [D]elete, [I]gnore, [Q]uit: ", t); fflush(stdout);
            if (!fgets(l, sizeof l, stdin)) l[0] = 'Q';
            int c = toupper((u8)l[0]);
            if (c == 'Q') leave(3);
            go = c == 'S' || c == 'D'; keep = c == 'S';
        }
        if (go) fixed++; else unfixed++;
    } else { go = problem(o_nosave ? "delete the lost clusters" : "save them in the root directory as FILEnnnn.CHK or DIRnnnn.CHK", "%s", t); keep = !o_nosave; }
    if (!go) { free(next); return; }
    if (!keep) {
        for (u32 c = 2; c < end; c++) if (is_lost(c)) put(c, 0);
        free(next);
        return;
    }
    root_cur = v.type == 32 || v.nroot ? 0 : 65535;
    chk_first();
    char nm[24];
    /* Whole directories first, the topmost ones before those in them: what
       was in them gets its names back. */
    for (int again = 1, pass = 0; again && pass < 100; pass++) {
        again = 0;
        for (u32 c = 2; c < end; c++) {
            int d, d2 = 0;
            if (!is_lost(c) || (next[c / 8] >> (c & 7) & 1)) continue;
            u32 up = lost_dir_up(c, &d);
            if (!d) continue;
            if (pass < 99 && valid(up) && up != c && is_lost(up)) { lost_dir_up(up, &d2); if (d2) { again = 1; continue; } }
            snprintf(nm, sizeof nm, "DIR%04d CHK", chk_no++ % 10000);
            int k = root_add(nm, 0x10, c, 0);
            if (k < 0) goto full;
            chain(k);
            walk();
        }
    }
    for (int ring = 0; ring < 2; ring++)                             /* then the rest, circles last */
        for (u32 c = 2; c < end; c++) {
            if (!is_lost(c) || (!ring && (next[c / 8] >> (c & 7) & 1))) continue;
            snprintf(nm, sizeof nm, "FILE%04dCHK", chk_no++ % 10000);
            int k = root_add(nm, 0x20, c, 0);
            if (k < 0) goto full;
            u64 sz = (u64)cut(c, (u32)k + 1) * v.cs;
            set_size(k, sz > 0xFFFFFFFFu ? 0xFFFFFFFFu : (u32)sz);
        }
    free(next);
    return;
full:
    free(next);
    fixed--; unfixed++;
    if (!gui) printf("    The root directory is full, so some lost clusters could not be saved. Move the .CHK files to another directory, then run SCANDISK again.\n");
    else { static const char *const ok[] = { "OK" }; msgbox("Lost clusters", "The root directory is full, so some lost clusters could not be saved. Move the .CHK files to another directory, then run SCANDISK again.", ok, 1); }
}

/* ---- the boot sector and the FATs ---- */
static int parse(const u8 *b)
{
    memset(&v, 0, sizeof v);
    v.spc = b[13]; v.res = (u32)g16(b + 14); v.nfat = b[16]; v.nroot = (u32)g16(b + 17); v.media = b[21];
    v.total = g16(b + 19) ? (u32)g16(b + 19) : g32(b + 32);
    v.fatsz = g16(b + 22) ? (u32)g16(b + 22) : g32(b + 36);
    if (g16(b + 11) != 512 || !v.spc || (v.spc & (v.spc - 1)) || !v.res || !v.nfat || v.nfat > 4 || !v.fatsz || !v.total || v.media < 0xF0) return -1;
    v.rootsec = v.res + v.nfat * v.fatsz;
    v.data = v.rootsec + (v.nroot + 15) / 16;
    if (v.data >= v.total || v.fatsz > v.total) return -1;
    v.nclus = (v.total - v.data) / v.spc;
    v.cs = v.spc * SS;
    v.type = !g16(b + 22) ? 32 : v.nclus < 4085 ? 12 : 16;
    v.mirror = 1;
    if (v.type == 32) {
        v.rootclus = g32(b + 44); v.info = (u32)g16(b + 48);
        if (b[40] & 0x80) { v.mirror = 0; v.active = b[40] & 15; if ((u32)v.active >= v.nfat) return -1; }
        if (!valid(v.rootclus)) return -1;
    } else if (!v.nroot) return -1;
    u64 ents = (u64)v.fatsz * SS * 8 / (u32)v.type;
    if (v.nclus + 2 > ents) v.nclus = (u32)ents - 2;
    return v.nclus ? 0 : -1;
}
static void boot(void)
{
    static u8 b[SS], k[SS];
    int e = rd(0, 1, b);
    if (!e && !parse(b)) return;
    if (!rd(6, 1, k) && k[510] == 0x55 && k[511] == 0xAA && !memcmp(k + 0x52, "FAT32", 5) && !parse(k)) {
        if (!problem("restore the boot sector from its backup", "The boot sector is damaged, but its backup copy is good.")) fatal("The drive cannot be checked without a valid boot sector.");
        memcpy(change(0), k, SS);
        return;
    }
    fatal("%s is not a FAT12, FAT16 or FAT32 drive with 512-byte sectors, or its boot sector is damaged.", target);
}
static u32 fat_errors(void)
{
    u32 n = 0;
    for (u32 c = 2; c < v.nclus + 2; c++) { u32 x = get(c); if (x && x != EOC && x != BAD && !valid(x)) n++; else if (valid(x) && !get(x)) n++; }
    return n;
}
static void fats(void)
{
    size_t len = (size_t)v.fatsz * SS;
    fat = mem(fat, len + 4); fdirty = mem(fdirty, v.fatsz + 1);
    owner = mem(owner, ((size_t)v.nclus + 2) * 4);
    memset(fdirty, 0, v.fatsz + 1); memset(owner, 0, ((size_t)v.nclus + 2) * 4);
    int bad0 = 0;
    u32 first = v.res + (u32)v.active * v.fatsz;
    for (u32 s = 0; s < v.fatsz; s += 128) { u32 k = v.fatsz - s < 128 ? v.fatsz - s : 128; bad0 |= rd(first + s, k, fat + s * SS); progress(s, v.fatsz * v.nfat, 0); }
    if (v.mirror && v.nfat > 1) {
        u8 *o = mem(0, len + 4);
        int bad1 = 0;
        for (u32 s = 0; s < v.fatsz; s += 128) { u32 k = v.fatsz - s < 128 ? v.fatsz - s : 128; bad1 |= rd(v.res + v.fatsz + s, k, o + s * SS); progress(v.fatsz + s, v.fatsz * v.nfat, 0); }
        size_t used = v.type == 32 ? ((size_t)v.nclus + 2) * 4 : v.type == 16 ? ((size_t)v.nclus + 2) * 2 : (((size_t)v.nclus + 2) * 3 + 1) / 2;
        u32 diff = 0;
        for (u32 s = 0; s < v.fatsz && s * SS < used; s++) { size_t m = used - s * SS < SS ? used - s * SS : SS; if (memcmp(fat + s * SS, o + s * SS, m)) { diff++; fdirty[s] = 1; } }
        if (diff) {
            u8 *a = fat;
            u32 e0 = fat_errors();
            fat = o;
            u32 e1 = fat_errors();
            fat = a;
            int two = (bad0 && !bad1) || (bad0 == bad1 && e1 < e0);          /* the one that holds together better */
            if (problem(two ? "use the second copy, which has fewer errors" : "use the first copy", "The two copies of the file allocation table do not match (%u sector%s differ).", diff, diff == 1 ? "" : "s")) {
                if (two) { fat = o; o = a; }
            } else memset(fdirty, 0, v.fatsz + 1);
        }
        free(o);
    } else if (bad0 && !quiet) problem("treat the unreadable part as free space", "Part of the file allocation table cannot be read.");
    if ((fat[0] | 0) != v.media) {
        if (problem("correct the media descriptor", "The media descriptor in the file allocation table is incorrect.")) { fat[0] = (u8)v.media; fdirty[0] = 1; }
    }
}

/* ---- writing ---- */
static int commit(void)
{
    int e = 0;
    static u8 b[SS * 128];
    for (u32 i = 0; i < n_copies; i++) {
        u32 f = clba(copies[i].from), t = clba(copies[i].to);
        for (u32 k = 0; k < v.spc; k++) if (rd_raw(f + k, 1, b + k * SS)) memset(b + k * SS, 0, SS);
        e |= wr_raw(t, v.spc, b);
    }
    n_copies = 0;
    for (u32 k = 0; k < v.nfat; k++) {
        if (!v.mirror && k != (u32)v.active) continue;
        for (u32 s = 0; s < v.fatsz; s++) if (fdirty[s]) e |= wr_raw(v.res + k * v.fatsz + s, 1, fat + s * SS);
    }
    memset(fdirty, 0, v.fatsz + 1);
    for (int i = 0; i < 1024; i++) while (ovh[i]) { struct ov *o = ovh[i]; e |= wr_raw(o->lba, 1, o->d); ovh[i] = o->next; free(o); }
    return e;
}

/* ---- the surface ---- */
/* The drive as a map, MAPN cells, each one some clusters: what is in them,
   and how far the scan is. */
#ifdef __DJGPP__
#define MAPW 44
#define MAPN (MAPW * 12)
static u32 map_per;
static void map_cell(u32 k, int scanned)
{
    u32 a = 2 + k * map_per, b = a + map_per, used = 0, bad = 0;
    if (b > v.nclus + 2) b = v.nclus + 2;
    if (a >= b) return;
    for (u32 c = a; c < b; c++) { u32 x = get(c); if (x == BAD) bad = 1; else if (x) used = 1; }
    ScreenPutChar(bad ? 'B' : used ? 0xFE : scanned ? 0xB1 : 0xFA, BG | (bad ? LIGHTRED : scanned ? LIGHTGREEN : used ? WHITE : LIGHTGRAY), 4 + (int)k % MAPW, 5 + (int)k / MAPW);
}
static void map_draw(void)
{
    if (!gui) return;
    fill(0, 4, 80, 19, ' ', BG);
    map_per = (v.nclus + MAPN - 1) / MAPN;
    for (u32 k = 0; k < MAPN; k++) map_cell(k, 0);
    at(52, 11, BG | WHITE, "%c", 0xFE); at(54, 11, BG | LIGHTGRAY, "in use");
    at(52, 12, BG | LIGHTGRAY, "%c", 0xFA); at(54, 12, BG | LIGHTGRAY, "free");
    at(52, 13, BG | LIGHTGREEN, "%c%c", 0xFE, 0xB1); at(55, 13, BG | LIGHTGRAY, "read, good");
    at(52, 14, BG | LIGHTRED, "B"); at(54, 14, BG | LIGHTGRAY, "bad");
    at(52, 16, BG | LIGHTGRAY, "%c = %u cluster%s", 0xFE, map_per, map_per == 1 ? "" : "s");
}
static void map_to(u32 c)                                   /* read up to cluster c */
{
    static u32 at_k;
    if (!gui) return;
    u32 k = (c - 2) / map_per;
    if (c == 2) at_k = 0;
    if (c >= v.nclus + 2) k = MAPN;
    while (at_k < k && at_k < MAPN) map_cell(at_k++, 1);
}
#else
static void map_draw(void) {}
static void map_to(u32 c) { (void)c; }
#endif
static void surface(void)
{
    static u8 b[SS * 128];
    u32 per = 128 / v.spc, end = v.nclus + 2;
    if (!per) per = 1;
    map_draw();
    for (u32 c = 2; c < end; c += per) {
        u32 k = end - c < per ? end - c : per;
        char t[60];
        snprintf(t, sizeof t, "Cluster %u of %u", c - 2, v.nclus);
        map_to(c);
        progress(c - 2, v.nclus, t);
        if (!rd_raw(clba(c), k * v.spc, b)) continue;
        for (u32 q = c; q < c + k; q++) {
            if (get(q) == BAD || !rd_raw(clba(q), v.spc, b)) continue;
            int o = (int)owner[q] - 1;
            if (o < 0) { if (problem("mark the cluster as bad so it will not be used", "Cluster %u cannot be read. It is not in use by any file.", q)) put(q, BAD); continue; }
            if (!o || nd[o].isdir) { problem("not possible. Copy your files to another drive", "Cluster %u cannot be read. It is part of the directory %s.", q, path(o)); if (!quiet && !o_check) { fixed--; unfixed++; } continue; }
            if (!problem("move the readable data to a good cluster and mark this one as bad", "Cluster %u cannot be read. It is part of %s, which may have lost some data.", q, path(o))) continue;
            u32 n = alloc(o), x = get(q), p = 0;
            if (!n) { fixed--; unfixed++; continue; }
            add_copy(q, n);
            put(n, x);
            if (nd[o].start == q) set_start(o, n);
            else { for (p = nd[o].start; valid(p) && get(p) != q; p = get(p)) ; if (valid(p)) put(p, n); }
            put(q, BAD); owner[q] = 0;
        }
    }
    map_to(end);
}

static u32 count_free(void) { u32 n = 0; for (u32 c = 2; c < v.nclus + 2; c++) n += !get(c); return n; }
static void check(void)
{
    n_nd = 0; walked = 0; did = 0; freehint = 0; n_copies = 0;
    set_stage(0);
    boot();
    set_stage(1);
    fats();
    set_stage(2);
    used_total = v.nclus - count_free();
    static const u8 rootent[32] = { [11] = 0x10 };
    add_node(0, 0, rootent, 0);
    if (v.type == 32) {
        nd[0].start = v.rootclus;
        if (!get(v.rootclus) || get(v.rootclus) == BAD) { if (problem("mark the cluster as in use", "The cluster used by the root directory is not marked as in use.")) put(v.rootclus, EOC); else fatal("The drive cannot be checked without a valid root directory."); }
        chain(0);
    }
    walk();
    set_stage(3);
    lost();
    if (v.type == 32 && v.info && v.info < v.res) {
        u8 s[SS];
        u32 n = count_free();
        if (!rd(v.info, 1, s) && g32(s) == 0x41615252 && g32(s + 484) == 0x61417272 && g32(s + 488) != n && g32(s + 488) != 0xFFFFFFFFu &&
            problem("correct the free space count", "The recorded free space is incorrect: it says %u free clusters, but there are %u. This does not affect your files.", g32(s + 488), n)) {
            u8 *w = change(v.info);
            p32(w + 488, n);
        }
    }
}

static void leave(int code)
{
    if (fd >= 0) close(fd);
#ifdef __DJGPP__
    if (gui) { textattr(LIGHTGRAY); clrscr(); _setcursortype(_NORMALCURSOR); }
#endif
    exit(code);
}
static void report(const char *t, int color)
{
    static const char *const ok[] = { "OK" };
    tone = color; (void)color;
    if (gui) msgbox("SCANDISK", t, ok, 1); else printf("\n%s\n", t);
}

int main(int c, char **a)
{
    static char here[3] = "C:";
    for (int i = 1; i < c; i++) {
        const char *s = a[i];
        if ((s[0] == '/' || s[0] == '-') && s[1]) {
            char o[16];
            int k = 0;
            for (s++; *s && k < 15; s++) o[k++] = (char)toupper((u8)*s);
            o[k] = 0;
            if (!strcmp(o, "SURFACE")) { o_surface = 1; continue; }
            if (!strcmp(o, "AUTOFIX")) { o_auto = all_yes = 1; continue; }
            if (!strcmp(o, "CHECKONLY")) { o_check = 1; continue; }
            if (!strcmp(o, "NOSAVE")) { o_nosave = 1; continue; }
            if (!strcmp(o, "TEXT")) { o_text = 1; continue; }
#ifndef __DJGPP__
            if (a[i][0] == '/') { target = a[i]; continue; }          /* a path */
#endif
        } else { target = a[i]; continue; }
        printf("Checks a FAT drive for errors and repairs them.\n\n"
               "SCANDISK [d: | image file] [/SURFACE] [/AUTOFIX [/NOSAVE]] [/CHECKONLY] [/TEXT]\n\n"
               "  d:          The drive to check (default: the current drive)\n"
               "  /SURFACE    Also scans the disk surface for bad sectors\n"
               "  /AUTOFIX    Repairs errors without asking first\n"
               "  /NOSAVE     With /AUTOFIX, deletes lost clusters instead of saving them\n"
               "  /CHECKONLY  Checks the drive without making any changes\n"
               "  /TEXT       Uses plain text output, which can be redirected to a file\n");
        return 3;
    }
    if (o_auto && o_check) { printf("SCANDISK: /AUTOFIX and /CHECKONLY cannot be used together.\n"); return 3; }
#ifdef __DJGPP__
    if (!target) { unsigned d; _dos_getdrive(&d); here[0] = (char)('A' + d - 1); target = here; }
    __dpmi_regs r;
    memset(&r, 0, sizeof r);
    r.x.ax = 0x1600;
    __dpmi_int(0x2F, &r);
    if (r.h.al && r.h.al != 0x80) { printf("SCANDISK cannot run while Windows is running. Exit Windows and try again.\n"); return 3; }
    if (!o_text && isatty(1)) { gui = 1; textmode(C80); _setcursortype(_NOCURSOR);
        mint(0, &r); mouse = r.x.ax == 0xFFFF;
        t_start = (u32)(uclock() / UCLOCKS_PER_SEC);
        draw();
    }
#else
    if (!target) { (void)here; printf("SCANDISK: No image file was specified.\n"); return 3; }
#endif
    if (target[0] && target[1] == ':' && !target[2]) { here[0] = (char)toupper((u8)target[0]); target = here; }
#ifdef __DJGPP__
    if (gui) draw();
#endif
    fd = open(target, o_check ? O_RDONLY : O_RDWR);
    if (fd < 0) fatal("Cannot open %s. It may not exist, or it may not be a FAT drive. CD-ROM and network drives cannot be checked.", target);
    if (!gui) printf("Checking %s\n", target);

    check();
    char t[700];
    int wrote = 0, err = 0, f1, x1, u1;
    if (fixed) {
        wrote = 1;
        progress(1, 1, "Saving repairs...");
        err = commit();
        f1 = found; x1 = fixed; u1 = unfixed;                         /* once more, to be sure */
        quiet = 1; found = fixed = unfixed = 0;
        check();
        int left = found;
        quiet = 0; found = f1; fixed = x1; unfixed = u1;
        if (left > unfixed) unfixed = left;
        for (int i = 0; i < 1024; i++) while (ovh[i]) { struct ov *o = ovh[i]; ovh[i] = o->next; free(o); }
    }
    if (gui && !o_surface && !o_check && !o_auto && !err) {
        static const char *const b[] = { "No", "Yes" };
        set_stage(5);
        o_surface = msgbox("Surface scan", "The file and directory check is complete.\n\nDo you want to scan the disk surface for bad sectors? This can take a long time on a large drive.", b, 2) == 1;
    }
    if (o_surface && !err) {
        int before = fixed;
        set_stage(4);
        surface();
        if (fixed > before) { wrote = 1; err = commit(); }
    }
    set_stage(5);
    if (err) snprintf(t, sizeof t, "Some repairs could not be written to %s. The drive may be write-protected or failing. Copy your files to another drive as soon as possible.", target);
    else if (!found) snprintf(t, sizeof t, "No errors were found on %s.\n\n%u files and directories checked. %u KB free.", target, n_nd - 1, (u32)((u64)count_free() * v.cs / 1024));
    else if (o_check) snprintf(t, sizeof t, "Found %d problem%s on %s. No changes were made. To repair the drive, run SCANDISK without /CHECKONLY.", found, found == 1 ? "" : "s", target);
    else if (unfixed) snprintf(t, sizeof t, "Repaired %d of %d problems on %s. Some errors remain. Run SCANDISK again to repair them.", fixed, found, target);
    else snprintf(t, sizeof t, "Found and repaired %d problem%s on %s. The drive was checked again after the repairs.%s", found, found == 1 ? "" : "s", target,
                  wrote ? "\n\nAny lost data you chose to save is in the root directory, in files or directories ending in .CHK. If you started DOS from this drive, restart your computer now." : "");
    report(t, err || (unfixed && !o_check) ? RED : found && o_check ? BROWN : GREEN);
    leave(err || unfixed ? 2 : found ? 1 : 0);
    return 0;
}
