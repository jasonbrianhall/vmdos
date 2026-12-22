/* exFAT partitions on vmdos's disks as 9P2000.L shares, for VMDOSNET under
   FreeDOS (VMDOSNET X: XF1 [/RW]): as lx9p.c does for Linux's file systems,
   fs9p.cpp hands its requests here, and has the caches, the short and long
   names and the redirector. The exFAT code is vmdos's own, from Microsoft's
   published specification.

   - Read-only unless asked (/RW). A volume left dirty (not ejected, a crash)
     is refused read-write: CHKDSK, or Linux's fsck.exfat, first.
   - Writes go straight to the disk. The order keeps a crash harmless: the
     allocation bitmap, then the FAT, then the directory entry that uses
     them: at worst clusters are lost, never shared. A file's new length is
     written when it is closed, or after each megabyte. The volume is marked
     dirty while something changes and clean again after.
   - A file stays in one piece ("NoFatChain") while the clusters after it
     are free; else it gets a FAT chain.
   - Names are UTF-16: shown in code page 437, {U+XXXX} for what it hasn't.
   - Times are local ones on disk, as DOS's: taken as they are. */
#include <stdbool.h>
#include "kernel.h"

int kh_xf_get(int i, int *dev, int *num, u64 *start, u64 *size, char *disk, int disk_n);
int kh_lx_scan(void);
u32 kh_lx_gen(int dev);
int kh_lx_rw(int dev, u32 gen, u64 lba, u32 n, void *buf, int write);
void kh_lx_mounted(int dev, u64 start, u64 size, int letter, int rw);
int kh_lx_in_drive(int dev, u64 start);
void kh_rtc(int *y, int *mo, int *d, int *h, int *mi, int *s);

int xf9p_open(int n, int rw, int letter, int *rw_out, char *name, int name_n);
void xf9p_close(int h);
void xf9p_serve(int h, const u8 *tx, u8 *rx, u32 cap);
void xf9p_quiesce(void);

enum { E_PERM = 1, E_NOENT = 2, E_IO = 5, E_BADF = 9, E_NOMEM = 12, E_ACCES = 13, E_BUSY = 16, E_EXIST = 17,
       E_NOTDIR = 20, E_ISDIR = 21, E_INVAL = 22, E_FBIG = 27, E_NOSPC = 28, E_ROFS = 30, E_NAMETOOLONG = 36,
       E_NOTEMPTY = 39, E_OPNOTSUPP = 95 };
enum { A_RO = 1, A_HID = 2, A_SYS = 4, A_DIR = 0x10, A_ARC = 0x20 };
#define EOC 0xFFFFFFFFu
#define NVOL 4
#define NFID 512
#define NOPEN 64
#define PMAX 512                        /* a path, names in DOS form, '/' between them */
#define ROOTLOC 1u                      /* (a root's "place", which no entry has) */

struct chain { u32 first; bool nfc; u64 len; };        /* clusters: in one piece, or by the FAT; len: bytes of them */
struct node {                           /* a file or directory, as its entry set says */
    struct chain dir;                   /* the directory it is in */
    u32 off, nent;                      /* its entry set there: bytes from the start, entries */
    u16 attr;
    u32 ctime, mtime, atime;            /* DOS format */
    struct chain c;                     /* its clusters; c.len: a multiple of the cluster size */
    u64 size, valid;                    /* past valid, zeros not on the disk */
};
struct ofile { int refs; bool dirty; struct node n; u64 flushed; u32 lidx, lclu; };     /* an open file, once however many fids; last place in the chain */
struct fid { bool used, isdir, dopen; u32 num; struct ofile *f; char path[PMAX]; };
struct vol {
    bool used, rw, dirty;
    int dev, refs;
    u32 gen;
    u64 start, size;
    u32 bps, csize, ncl, root;          /* bytes a sector, a cluster; clusters; the root's first */
    u64 fat, heap;                      /* in 512-byte sectors from the partition's start */
    struct chain bm;                    /* the allocation bitmap's own clusters */
    u8 *bits; u32 bits_n, nfree, hint;
    char name[48];
    u64 sec_lba; bool sec_ok; u8 sec[512];             /* the last single sector */
    struct fid fids[NFID];
    struct ofile files[NOPEN];
};
static struct vol *vols[NVOL];
static u16 *upc;                        /* the up-case table: 64K, the volumes' own are all alike */
static u8 *bounce;                      /* a run of zeros, and cluster copies */
#define BOUNCE 65536u

static void copy_str(char *d, const char *s) { while ((*d++ = *s++)) ; }     /* (the one strcpy there is, kdos's, is in pages the heap may have) */
/* ------------------------------------------------------------- the disk */
static int rw512(struct vol *v, u64 lba, u32 n, void *b, int wr)
{
    if (lba + n > v->size) return E_IO;
    return kh_lx_rw(v->dev, v->gen, v->start + lba, n, b, wr) ? E_IO : 0;
}
static int sec_get(struct vol *v, u64 lba)
{
    if (v->sec_ok && v->sec_lba == lba) return 0;
    v->sec_ok = false;
    if (rw512(v, lba, 1, v->sec, 0)) return E_IO;
    v->sec_lba = lba; v->sec_ok = true;
    return 0;
}
static int sec_put(struct vol *v) { return rw512(v, v->sec_lba, 1, v->sec, 1) ? (v->sec_ok = false, E_IO) : 0; }
/* bytes at (512-sector base) + off */
static int bytes(struct vol *v, u64 base, u64 off, u8 *b, u32 n, int wr)
{
    base += off >> 9; u32 o = (u32)off & 511;
    while (n) {
        u32 k = 512 - o;
        if (!o && n >= 512) {
            k = n & ~511u; if (k > 65536) k = 65536;
            if (v->sec_ok && v->sec_lba >= base && v->sec_lba < base + k / 512) v->sec_ok = false;
            if (rw512(v, base, k / 512, b, wr)) return E_IO;
        } else {
            if (k > n) k = n;
            if (sec_get(v, base)) return E_IO;
            if (wr) { memcpy(v->sec + o, b, k); if (sec_put(v)) return E_IO; } else memcpy(b, v->sec + o, k);
        }
        b += k; n -= k; base += (o + k) >> 9; o = 0;
    }
    return 0;
}
static bool good(struct vol *v, u32 c) { return c >= 2 && c - 2 < v->ncl; }
static u64 clu_lba(struct vol *v, u32 c) { return v->heap + (u64)(c - 2) * (v->csize >> 9); }
static u32 div_c(struct vol *v, u64 x) { return (u32)(x >> __builtin_ctz(v->csize)); }
static u64 round_c(struct vol *v, u64 x) { return (x + v->csize - 1) & ~(u64)(v->csize - 1); }

static u32 fat_get(struct vol *v, u32 c)            /* 0: an error */
{
    u32 x = 0;
    return !good(v, c) || bytes(v, v->fat, (u64)c * 4, (u8 *)&x, 4, 0) ? 0 : x;
}
static int fat_set(struct vol *v, u32 c, u32 x) { return !good(v, c) ? E_IO : bytes(v, v->fat, (u64)c * 4, (u8 *)&x, 4, 1); }

/* the idx-th cluster of a chain (0: past its end, or damaged). li, lc: the last asked, to go on from */
static u32 clu_at(struct vol *v, const struct chain *c, u32 idx, u32 *li, u32 *lc)
{
    if (!good(v, c->first)) return 0;
    if (c->nfc) return idx < div_c(v, c->len) && good(v, c->first + idx) ? c->first + idx : 0;
    u32 i = 0, k = c->first;
    if (li && *lc && *li <= idx) { i = *li; k = *lc; }
    for (; i < idx; i++) { k = fat_get(v, k); if (!good(v, k)) return 0; }
    if (li) { *li = idx; *lc = k; }
    return k;
}
static int chain_io(struct vol *v, const struct chain *c, u64 off, u8 *b, u32 n, int wr, u32 *li, u32 *lc)
{
    while (n) {
        u32 o = (u32)off & (v->csize - 1), k = v->csize - o, cl = clu_at(v, c, div_c(v, off), li, lc);
        if (!cl) return E_IO;
        if (k > n) k = n;
        if (bytes(v, clu_lba(v, cl), o, b, k, wr)) return E_IO;
        off += k; b += k; n -= k;
    }
    return 0;
}

/* VolumeFlags' dirty bit: set before the first change, cleared when all is written */
static int mark(struct vol *v, bool d)
{
    if (v->dirty == d) return 0;
    if (sec_get(v, 0)) return E_IO;
    v->sec[106] = (u8)((v->sec[106] & ~2) | (d ? 2 : 0));
    if (!d) v->sec[112] = (u8)((u64)(v->ncl - v->nfree) * 100 / v->ncl);
    if (sec_put(v)) return E_IO;
    v->dirty = d;
    return 0;
}

/* ------------------------------------------------------ the allocation */
static bool taken(struct vol *v, u32 c) { c -= 2; return v->bits[c >> 3] >> (c & 7) & 1; }
static int set_bit(struct vol *v, u32 c, bool on)       /* in memory and on the disk */
{
    u32 i = c - 2;
    if (!good(v, c) || taken(v, c) == on) return E_IO;  /* a damaged volume: stop */
    v->bits[i >> 3] ^= (u8)(1u << (i & 7));
    v->nfree += on ? (u32)-1 : 1;
    return chain_io(v, &v->bm, i >> 3, v->bits + (i >> 3), 1, 1, 0, 0);
}
static u32 find_free(struct vol *v, u32 from)
{
    if (!v->nfree) return 0;
    if (!good(v, from)) from = 2;
    for (u32 k = 0, c = from; k < v->ncl; ) {
        u32 i = c - 2;
        if (!(i & 7) && v->bits[i >> 3] == 0xFF && i + 8 <= v->ncl) { k += 8; c += 8; }
        else { if (!taken(v, c)) return c; k++; c++; }
        if (!good(v, c)) c = 2;
    }
    return 0;
}
/* one more cluster at the end of a chain */
static int grow(struct vol *v, struct chain *c, u32 *out)
{
    u32 have = div_c(v, c->len), last = 0, n;
    int e;
    if (have) {
        last = clu_at(v, c, have - 1, 0, 0);
        if (!last) return E_IO;
        n = good(v, last + 1) && !taken(v, last + 1) ? last + 1 : find_free(v, v->hint);
    } else n = find_free(v, v->hint);
    if (!n) return E_NOSPC;
    if ((e = set_bit(v, n, true))) return e;
    if (!have) { c->first = n; c->nfc = true; }
    else if (c->nfc && n != last + 1) {                 /* not in one piece any more: the FAT says where it goes */
        for (u32 i = 0; i + 1 < have; i++) if ((e = fat_set(v, c->first + i, c->first + i + 1))) return e;
        if ((e = fat_set(v, n, EOC)) || (e = fat_set(v, last, n))) return e;
        c->nfc = false;
    } else if (!c->nfc && ((e = fat_set(v, n, EOC)) || (e = fat_set(v, last, n)))) return e;
    c->len += v->csize;
    v->hint = n + 1;
    if (out) *out = n;
    return 0;
}
/* clusters past the first keep given back. The chain is cut before that; the entry that has it is written by the caller, first */
static int shrink(struct vol *v, const struct chain *old, u32 keep)
{
    u32 n = div_c(v, old->len), k = clu_at(v, old, keep, 0, 0);
    int e;
    if (keep >= n) return 0;
    if (keep && !old->nfc) { u32 l = clu_at(v, old, keep - 1, 0, 0); if (!l || !k) return E_IO; if ((e = fat_set(v, l, EOC))) return e; }
    for (u32 i = keep; i < n && good(v, k); i++) {
        u32 nx = old->nfc ? k + 1 : fat_get(v, k);
        if ((e = set_bit(v, k, false))) return e;
        if (k < v->hint) v->hint = k;
        k = nx;
    }
    return 0;
}

/* --------------------------------------------------------------- names */
static const u16 cp437[128] = {
    0x00C7,0x00FC,0x00E9,0x00E2,0x00E4,0x00E0,0x00E5,0x00E7,0x00EA,0x00EB,0x00E8,0x00EF,0x00EE,0x00EC,0x00C4,0x00C5,
    0x00C9,0x00E6,0x00C6,0x00F4,0x00F6,0x00F2,0x00FB,0x00F9,0x00FF,0x00D6,0x00DC,0x00A2,0x00A3,0x00A5,0x20A7,0x0192,
    0x00E1,0x00ED,0x00F3,0x00FA,0x00F1,0x00D1,0x00AA,0x00BA,0x00BF,0x2310,0x00AC,0x00BD,0x00BC,0x00A1,0x00AB,0x00BB,
    0x2591,0x2592,0x2593,0x2502,0x2524,0x2561,0x2562,0x2556,0x2555,0x2563,0x2551,0x2557,0x255D,0x255C,0x255B,0x2510,
    0x2514,0x2534,0x252C,0x251C,0x2500,0x253C,0x255E,0x255F,0x255A,0x2554,0x2569,0x2566,0x2560,0x2550,0x256C,0x2567,
    0x2568,0x2564,0x2565,0x2559,0x2558,0x2552,0x2553,0x256B,0x256A,0x2518,0x250C,0x2588,0x2584,0x258C,0x2590,0x2580,
    0x03B1,0x00DF,0x0393,0x03C0,0x03A3,0x03C3,0x00B5,0x03C4,0x03A6,0x0398,0x03A9,0x03B4,0x221E,0x03C6,0x03B5,0x2229,
    0x2261,0x00B1,0x2265,0x2264,0x2320,0x2321,0x00F7,0x2248,0x00B0,0x2219,0x00B7,0x221A,0x207F,0x00B2,0x25A0,0x00A0 };
static bool bad_char(u32 c) { return c < 0x20 || c == '"' || c == '*' || c == '/' || c == ':' || c == '<' || c == '>' || c == '?' || c == '\\' || c == '|'; }
static int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
static int to_dos(const u16 *s, int n, char *o, int cap)       /* its length, -1: too long */
{
    int k = 0;
    for (int i = 0; i < n; i++) {
        int d = -1;
        if (s[i] < 0x7F && !bad_char(s[i]) && !(s[i] == '{' && i + 2 < n && (s[i + 1] | 32) == 'u' && s[i + 2] == '+')) d = s[i];
        else if (s[i] >= 0x80) for (int j = 0; j < 127; j++) if (cp437[j] == s[i]) d = 0x80 + j;
        if (d >= 0) { if (k + 1 > cap) return -1; o[k++] = (char)d; continue; }
        if (k + 8 > cap) return -1;
        o[k++] = '{'; o[k++] = 'U'; o[k++] = '+';
        for (int j = 12; j >= 0; j -= 4) o[k++] = "0123456789ABCDEF"[s[i] >> j & 15];
        o[k++] = '}';
    }
    return k;
}
static int to_16(const char *s, int n, u16 *o)                 /* 255 at most; its length, -1: no name */
{
    int k = 0;
    for (int i = 0; i < n; k++) {
        u32 c = (u8)s[i], x = 0; int j;
        if (k == 255) return -1;
        if (c == '{' && i + 7 < n && (s[i + 1] | 32) == 'u' && s[i + 2] == '+' && s[i + 7] == '}') {
            for (j = 3; j < 7 && hexv(s[i + j]) >= 0; j++) x = x << 4 | (u32)hexv(s[i + j]);
            if (j == 7) { o[k] = (u16)x; i += 8; if (bad_char(x)) return -1; continue; }
        }
        if (bad_char(c)) return -1;
        o[k] = c < 0x80 ? (u16)c : cp437[c - 0x80]; i++;
    }
    return k ? k : -1;
}
static u16 name_hash(const u16 *s, int n) { u16 h = 0; for (int i = 0; i < n; i++) { u16 c = upc[s[i]]; h = (u16)((h << 15 | h >> 1) + (c & 0xFF)); h = (u16)((h << 15 | h >> 1) + (c >> 8)); } return h; }

/* ---------------------------------------------------------- directories */
static u16 g16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
static u32 g32(const u8 *p) { return g16(p) | (u32)g16(p + 2) << 16; }
static u64 g64(const u8 *p) { return g32(p) | (u64)g32(p + 4) << 32; }
static void p16(u8 *p, u16 x) { p[0] = (u8)x; p[1] = (u8)(x >> 8); }
static void p32(u8 *p, u32 x) { p16(p, (u16)x); p16(p + 2, (u16)(x >> 16)); }
static void p64(u8 *p, u64 x) { p32(p, (u32)x); p32(p + 4, (u32)(x >> 32)); }
static u16 set_sum(const u8 *e, u32 n) { u16 s = 0; for (u32 i = 0; i < n * 32; i++) if (i != 2 && i != 3) s = (u16)((s << 15 | s >> 1) + e[i]); return s; }

static u8 eset[19 * 32];                /* an entry set */
static u16 nm16[256], want16[256];
/* the next file from *off (moved past it): 1 found (n, its name in nm16, *nl long), 0 the end, -1 a disk error */
static int dir_next(struct vol *v, const struct chain *d, u32 *off, struct node *n, int *nl, u32 *li, u32 *lc)
{
    for (;;) {
        u32 at = *off, cnt, len; u8 t;
        if (at >= d->len || at >= 256u << 20) return 0;
        if (chain_io(v, d, at, eset, 32, 0, li, lc)) return -1;
        t = eset[0];
        if (!t) return 0;
        *off += 32;
        if (t != 0x85) continue;
        cnt = eset[1] + 1u;
        if (cnt < 3 || cnt > 19 || at + cnt * 32 > d->len) continue;
        if (chain_io(v, d, at + 32, eset + 32, (cnt - 1) * 32, 0, li, lc)) return -1;
        if (eset[32] != 0xC0 || set_sum(eset, cnt) != g16(eset + 2)) continue;      /* damaged: not shown */
        len = eset[35];
        if (!len || (len + 14) / 15 + 2 > cnt) continue;
        for (u32 i = 0; i < len; i++) nm16[i] = g16(eset + 64 + i / 15 * 32 + 2 + i % 15 * 2);
        *off = at + cnt * 32;
        *nl = (int)len;
        n->dir = *d; n->off = at; n->nent = cnt;
        n->attr = g16(eset + 4); n->ctime = g32(eset + 8); n->mtime = g32(eset + 12); n->atime = g32(eset + 16);
        n->c.first = g32(eset + 52); n->size = g64(eset + 56); n->valid = g64(eset + 40);
        n->c.nfc = eset[33] >> 1 & 1;
        if (n->valid > n->size) n->valid = n->size;
        if (!good(v, n->c.first) || !(eset[33] & 1)) { n->c.first = 0; n->c.nfc = false; n->size = n->attr & A_DIR ? 0 : n->size; n->valid = 0; }
        n->c.len = n->c.first ? round_c(v, n->size) : 0;
        return 1;
    }
}
static void root_node(struct vol *v, struct node *n)
{
    memset(n, 0, sizeof *n);
    n->attr = A_DIR; n->off = ROOTLOC; n->c.first = v->root;
    u32 k = v->root, i = 0;                             /* the root has no entry: its length is its chain's */
    for (; good(v, k) && i < (256u << 20 >> 9); i++) k = fat_get(v, k);
    n->c.len = n->size = n->valid = (u64)i * v->csize;
}
static bool same(const struct node *a, const struct node *b) { return a->off == b->off && a->dir.first == b->dir.first; }
static struct ofile *opened(struct vol *v, const struct node *n) { for (int i = 0; i < NOPEN; i++) if (v->files[i].refs && same(&v->files[i].n, n)) return &v->files[i]; return 0; }

/* name (DOS form, n long) in directory d: 0 or errno; an open file's is as it is now */
static int look(struct vol *v, const struct chain *d, const char *name, int n, struct node *out)
{
    u32 off = 0, li = 0, lc = 0; int l, r, w = to_16(name, n, want16);
    if (w < 0) return E_NOENT;
    while ((r = dir_next(v, d, &off, out, &l, &li, &lc)) > 0) {
        int i = 0;
        if (l != w) continue;
        while (i < l && upc[nm16[i]] == upc[want16[i]]) i++;
        if (i == l) { struct ofile *f = opened(v, out); if (f) *out = f->n; return 0; }
    }
    return r < 0 ? E_IO : E_NOENT;
}
static int find_path(struct vol *v, const char *p, struct node *n)
{
    root_node(v, n);
    while (*p) {
        const char *q = p; struct node t; int e;
        while (*q && *q != '/') q++;
        if (!(n->attr & A_DIR)) return E_NOTDIR;
        if ((e = look(v, &n->c, p, (int)(q - p), &t))) return e;
        *n = t;
        p = *q ? q + 1 : q;
    }
    return 0;
}

static u32 now_dos(u8 *ms10)
{
    int y, mo, d, h, mi, s;
    kh_rtc(&y, &mo, &d, &h, &mi, &s);
    if (ms10) *ms10 = (u8)((s & 1) * 100);
    if (y < 1980) y = 1980;
    return (u32)(y - 1980) << 25 | (u32)mo << 21 | (u32)d << 16 | (u32)h << 11 | (u32)mi << 5 | (u32)s >> 1;
}
/* a node's entry set written again: attributes, times, clusters, lengths */
static int put_node(struct vol *v, const struct node *n)
{
    u8 b[19 * 32];
    if (n->off == ROOTLOC) return 0;
    if (chain_io(v, &n->dir, n->off, b, n->nent * 32, 0, 0, 0)) return E_IO;
    if (b[0] != 0x85 || b[1] + 1u != n->nent || b[32] != 0xC0) return E_IO;
    p16(b + 4, n->attr);
    if (g32(b + 8) != n->ctime) { p32(b + 8, n->ctime); b[20] = b[22] = 0; }
    if (g32(b + 12) != n->mtime) { p32(b + 12, n->mtime); b[21] = b[23] = 0; }
    if (g32(b + 16) != n->atime) { p32(b + 16, n->atime); b[24] = 0; }
    b[33] = (u8)(n->c.first ? 1 | (n->c.nfc ? 2 : 0) : 1);
    p32(b + 52, n->c.first); p64(b + 56, n->size); p64(b + 40, n->valid);
    p16(b + 2, set_sum(b, n->nent));
    return chain_io(v, &n->dir, n->off, b, n->nent * 32, 1, 0, 0);
}
static int flush(struct vol *v, struct ofile *f)
{
    if (!f->dirty) return 0;
    int e = put_node(v, &f->n);
    if (!e) { f->dirty = false; f->flushed = f->n.size; }
    return e;
}
static int zero_clu(struct vol *v, u32 c)
{
    memset(bounce, 0, BOUNCE);
    for (u32 o = 0; o < v->csize; o += BOUNCE) if (bytes(v, clu_lba(v, c), o, bounce, v->csize - o < BOUNCE ? v->csize - o : BOUNCE, 1)) return E_IO;
    return 0;
}
/* a place for k entries in directory d (made longer if it must be): *at */
static int dir_room(struct vol *v, struct node *d, u32 k, u32 *at)
{
    u32 run = 0, off = 0, li = 0, lc = 0; u8 t; bool end = false; int e;
    for (;; off += 32) {
        if (off >= d->c.len) {
            u32 c;
            if (d->c.len + v->csize > 256u << 20) return E_NOSPC;
            if ((e = grow(v, &d->c, &c)) || (e = zero_clu(v, c))) return e;
            d->size = d->valid = d->c.len;
            if ((e = put_node(v, d))) return e;
            li = lc = 0;
        }
        if (!end && chain_io(v, &d->c, off, &t, 1, 0, &li, &lc)) return E_IO;
        if (!t) end = true;                             /* everything after is free too */
        if (end || !(t & 0x80)) { if (++run == k) { *at = off - (k - 1) * 32; return 0; } } else run = 0;
    }
}
/* an entry set for name (want16, l long) with n's contents, in directory d: n gets its place */
static int add_node(struct vol *v, struct node *d, int l, struct node *n, u8 ms10)
{
    u8 b[19 * 32]; u32 k = 2 + (u32)(l + 14) / 15, at; int e;
    u16 nm[256];
    memcpy(nm, want16, sizeof nm);
    if ((e = dir_room(v, d, k, &at))) return e;
    memset(b, 0, sizeof b);
    b[0] = 0x85; b[1] = (u8)(k - 1); p16(b + 4, n->attr); p32(b + 8, n->ctime); p32(b + 12, n->mtime); p32(b + 16, n->atime); b[20] = b[21] = ms10;
    b[32] = 0xC0; b[33] = (u8)(1 | (n->c.first && n->c.nfc ? 2 : 0)); b[35] = (u8)l; p16(b + 36, name_hash(nm, l));
    p64(b + 40, n->valid); p32(b + 52, n->c.first); p64(b + 56, n->size);
    for (u32 i = 2; i < k; i++) b[i * 32] = 0xC1;
    for (int i = 0; i < l; i++) p16(b + 64 + i / 15 * 32 + 2 + i % 15 * 2, nm[i]);
    p16(b + 2, set_sum(b, k));
    n->dir = d->c; n->off = at; n->nent = k;
    return chain_io(v, &d->c, at, b, k * 32, 1, 0, 0);
}
static int drop_node(struct vol *v, const struct node *n)       /* its entry set: not in use */
{
    u8 b[19 * 32];
    if (chain_io(v, &n->dir, n->off, b, n->nent * 32, 0, 0, 0)) return E_IO;
    for (u32 i = 0; i < n->nent; i++) b[i * 32] &= 0x7F;
    return chain_io(v, &n->dir, n->off, b, n->nent * 32, 1, 0, 0);
}

/* --------------------------------------------------------------- files */
/* room for size bytes; what was gained when it doesn't all fit is kept: *got */
static int set_len(struct vol *v, struct ofile *f, u64 size, u64 *got)
{
    int e = 0;
    while (f->n.c.len < size && !(e = grow(v, &f->n.c, 0))) f->dirty = true;
    if (got) *got = f->n.c.len;
    return e;
}
static int file_write(struct vol *v, struct ofile *f, u64 off, const u8 *b, u32 n)
{
    int e;
    f->dirty = true;
    while (f->n.valid < off) {                          /* a gap: zeros */
        u32 k = off - f->n.valid < BOUNCE ? (u32)(off - f->n.valid) : BOUNCE;
        memset(bounce, 0, k);
        if ((e = chain_io(v, &f->n.c, f->n.valid, bounce, k, 1, &f->lidx, &f->lclu))) return e;
        f->n.valid += k;
        if (f->n.size < f->n.valid) f->n.size = f->n.valid;
        tick_poll();
    }
    if (n && (e = chain_io(v, &f->n.c, off, (u8 *)b, n, 1, &f->lidx, &f->lclu))) return e;
    if (f->n.valid < off + n) f->n.valid = off + n;
    if (f->n.size < f->n.valid) f->n.size = f->n.valid;
    return 0;
}
static int truncate_to(struct vol *v, struct ofile *f, u64 size)
{
    struct chain old = f->n.c; int e; u32 keep = div_c(v, round_c(v, size));
    f->n.size = size;
    if (f->n.valid > size) f->n.valid = size;
    f->n.c.len = (u64)keep * v->csize;
    if (!keep) { f->n.c.first = 0; f->n.c.nfc = false; }
    f->lidx = f->lclu = 0;
    f->dirty = true;
    if ((e = flush(v, f))) return e;                    /* the entry lets go of them before they are free */
    return shrink(v, &old, keep);
}

/* ---------------------------------------------------------------- fids */
static struct fid *fid_get(struct vol *v, u32 num) { for (int i = 0; i < NFID; i++) if (v->fids[i].used && v->fids[i].num == num) return &v->fids[i]; return 0; }
static int idle(struct vol *v)                          /* nothing half done: the volume is clean */
{
    for (int i = 0; i < NOPEN; i++) if (v->files[i].refs && v->files[i].dirty) return 0;
    return mark(v, false);
}
static int fid_shut(struct vol *v, struct fid *x)
{
    int e = 0;
    if (x->f && --x->f->refs == 0) { x->f->refs = 1; e = flush(v, x->f); x->f->refs = 0; }
    x->f = 0; x->dopen = false;
    return e;
}
static int fid_set(struct vol *v, u32 num, const char *path, bool isdir)
{
    struct fid *x = fid_get(v, num);
    if (x) fid_shut(v, x);
    else { for (int i = 0; i < NFID && !x; i++) if (!v->fids[i].used) x = &v->fids[i]; if (!x) return E_NOMEM; }
    x->used = true; x->num = num; x->isdir = isdir; x->dopen = false; x->f = 0;
    if (path != x->path) { size_t l = strlen(path); memmove(x->path, path, l + 1); }
    return 0;
}
static int fid_open(struct vol *v, struct fid *x, const struct node *n)
{
    struct ofile *f = opened(v, n);
    if (!f) {
        for (int i = 0; i < NOPEN && !f; i++) if (!v->files[i].refs) f = &v->files[i];
        if (!f) return E_NOMEM;
        memset(f, 0, sizeof *f);
        f->n = *n; f->flushed = n->size;
    }
    f->refs++;
    x->f = f;
    return 0;
}
static int join(const char *dir, const char *name, int n, char *o)
{
    size_t l = strlen(dir);
    if (l + 1 + (size_t)n + 1 > PMAX) return E_NAMETOOLONG;
    memmove(o, dir, l);
    if (l) o[l++] = '/';
    memcpy(o + l, name, (size_t)n); o[l + (size_t)n] = 0;
    return 0;
}

/* ------------------------------------------------------------ mounting */
static int load_vol(struct vol *v)                      /* 0, or -(VMDOSNET's error) */
{
    u8 *b = v->sec; struct chain root; u32 off = 0, li = 0, lc = 0; u8 e[32]; bool bm = false, up = false;
    if (sec_get(v, 0) || memcmp(b + 3, "EXFAT   ", 8) || b[510] != 0x55 || b[511] != 0xAA) return -15;
    if (b[108] < 9 || b[108] > 12 || b[109] > 25 - b[108] || b[105] != 1 || (b[110] != 1 && b[110] != 2)) return -15;     /* version 1.x */
    u32 sh = b[108] - 9u;
    v->bps = 1u << b[108]; v->csize = 1u << (b[108] + b[109]);
    v->fat = (u64)g32(b + 80) << sh; v->heap = (u64)g32(b + 88) << sh; v->ncl = g32(b + 92); v->root = g32(b + 96);
    if (b[110] == 2 && (b[106] & 1)) v->fat += (u64)g32(b + 84) << sh;                      /* TexFAT: the second one is in use */
    bool was = b[106] & 2;
    if (g64(b + 72) << sh > v->size || !v->ncl || v->ncl > 0xFFFFFFF5u || v->heap + (u64)v->ncl * (v->csize >> 9) > v->size || !good(v, v->root)) return -15;
    if (v->rw && was) { kprintf("9p: exFAT: not cleanly ejected: check it first (CHKDSK, fsck.exfat); read-only without /RW\n"); return -16; }
    v->dirty = was;
    root.first = v->root; root.nfc = false; root.len = 256u << 20;
    for (; !(bm && up) && off < root.len; off += 32) {
        if (chain_io(v, &root, off, e, 32, 0, &li, &lc)) return -15;
        if (!e[0]) break;
        if (e[0] == 0x81 && !bm && !(e[1] & 1)) {
            u32 need = (v->ncl + 7) / 8;
            v->bm.first = g32(e + 20); v->bm.nfc = false; v->bm.len = round_c(v, g64(e + 24));
            if (g64(e + 24) < need || need > 16u << 20) return -15;
            if (v->bits && v->bits_n < need) { phys_release(v->bits, (v->bits_n + 4095) & ~4095u); v->bits = 0; }
            if (!v->bits) { v->bits_n = need; v->bits = phys_try_alloc((need + 4095) & ~4095u); if (!v->bits) return -5; }
            u32 bl = 0, bc = 0;
            for (u32 o = 0; o < need; o += BOUNCE) { if (chain_io(v, &v->bm, o, v->bits + o, need - o < BOUNCE ? need - o : BOUNCE, 0, &bl, &bc)) return -15; tick_poll(); }
            bm = true;
        }
        if (e[0] == 0x82 && !up) {                      /* the up-case table, compressed: FFFFh n: n that are themselves */
            struct chain c = { g32(e + 20), false, round_c(v, g64(e + 24)) }; u32 n = (u32)g64(e + 24), i = 0, sum = 0, ul = 0, uc = 0;
            if (n > 131072 || n & 1) return -15;
            for (u32 k = 0; k < 65536; k++) upc[k] = (u16)k;
            for (u32 o = 0; o < n; o += 512) {
                u8 t[512]; u32 k = n - o < 512 ? n - o : 512; static bool skip;
                if (!o) skip = false;
                if (chain_io(v, &c, o, t, k, 0, &ul, &uc)) return -15;
                for (u32 q = 0; q < k; q++) sum = (sum << 31 | sum >> 1) + t[q];
                for (u32 q = 0; q < k; q += 2) { u16 x = g16(t + q); if (skip) { i += x; skip = false; } else if (x == 0xFFFF) skip = true; else if (i < 65536) upc[i++] = x; }
            }
            if (sum != g32(e + 4)) return -15;
            up = true;
        }
    }
    if (!bm || !up) return -15;
    v->nfree = 0; v->hint = 2;
    for (u32 c = 0; c < v->ncl; c++) v->nfree += !(v->bits[c >> 3] >> (c & 7) & 1);
    return 0;
}
/* XFn (1 on, as VMDOSNET lists them) as a share: a handle (0 on), or -(VMDOSNET's error), as lx9p_open */
int xf9p_open(int n, int rw, int letter, int *rw_out, char *name, int name_n)
{
    int dev, num, e, h = -1; u64 start, size; char disk[64];
    struct vol *v;
    kh_lx_scan();
    if (n < 1 || kh_xf_get(n - 1, &dev, &num, &start, &size, disk, sizeof disk)) return -13;
    if (!upc && !(upc = phys_try_alloc(131072))) return -5;
    if (!bounce && !(bounce = phys_try_alloc(BOUNCE))) return -5;
    for (int i = 0; i < NVOL; i++) {
        v = vols[i];
        if (v && v->used && v->dev == dev && v->start == start) {
            if (rw && !v->rw) return -14;               /* another drive has it read-only */
            v->refs++; *rw_out = v->rw; snprintf(name, (size_t)name_n, "%s", v->name);
            return i;
        }
        if (h < 0 && (!v || !v->used)) h = i;
    }
    if (h < 0 || kh_lx_in_drive(dev, start)) return -14;
    if (!vols[h] && !(vols[h] = phys_try_alloc((sizeof *v + 4095) & ~4095u))) return -5;
    v = vols[h];
    { u8 *b = v->bits; u32 k = v->bits_n; static bool fresh[NVOL]; if (!fresh[h]) { b = 0; k = 0; fresh[h] = true; } memset(v, 0, sizeof *v); v->bits = b; v->bits_n = k; }
    v->dev = dev; v->start = start; v->size = size; v->gen = kh_lx_gen(dev); v->rw = rw != 0;
    if ((e = load_vol(v))) return e;
    v->used = true; v->refs = 1;
    snprintf(v->name, sizeof v->name, "XF%d (exFAT)", n);
    snprintf(name, (size_t)name_n, "%s", v->name);
    *rw_out = v->rw;
    kh_lx_mounted(dev, start, size, letter, v->rw);     /* INT 13h: hands off */
    kprintf("9p: XF%d: exFAT, partition %d of %s, %u KB clusters, %s\n", n, num, disk, v->csize >> 10, v->rw ? "read-write" : "read-only");
    return h;
}
void xf9p_close(int h)
{
    struct vol *v = h >= 0 && h < NVOL ? vols[h] : 0;
    if (!v || !v->used || --v->refs > 0) return;
    for (int i = 0; i < NFID; i++) if (v->fids[i].used) { fid_shut(v, &v->fids[i]); v->fids[i].used = false; }
    if (v->rw) idle(v);
    kh_lx_mounted(v->dev, v->start, v->size, 0, 0);
    v->used = false;
}
static int serving;
void xf9p_quiesce(void)                                 /* power-off, reboot */
{
    if (serving) { kprintf("9p: exFAT: in the middle of a request\n"); return; }
    for (int i = 0; i < NVOL; i++) if (vols[i] && vols[i]->used && vols[i]->rw) {
        struct vol *v = vols[i];
        for (int k = 0; k < NOPEN; k++) if (v->files[k].refs) flush(v, &v->files[k]);
        idle(v);
    }
}

/* ------------------------------------------------------------ messages */
enum { Rlerror = 7, Tstatfs = 8, Tlopen = 12, Tlcreate = 14, Trename = 20, Tgetattr = 24, Tsetattr = 26, Treaddir = 40, Tfsync = 50,
       Tmkdir = 72, Trenameat = 74, Tunlinkat = 76, Tversion = 100, Tauth = 102, Tattach = 104, Tflush = 108, Twalk = 110, Tread = 116,
       Twrite = 118, Tclunk = 120, Tremove = 122 };
enum { L_ACCMODE = 3, L_EXCL = 0x80, L_TRUNC = 0x200 };
enum { SA_MODE = 1, SA_SIZE = 8, SA_ATIME = 0x10, SA_MTIME = 0x20, SA_ATIME_SET = 0x80, SA_MTIME_SET = 0x100 };

struct out { u8 *b; u32 n, cap; bool over; };
static void o8(struct out *o, u8 x) { if (o->n + 1 > o->cap) { o->over = true; return; } o->b[o->n++] = x; }
static void o16(struct out *o, u16 x) { o8(o, (u8)x); o8(o, (u8)(x >> 8)); }
static void o32(struct out *o, u32 x) { o16(o, (u16)x); o16(o, (u16)(x >> 16)); }
static void o64(struct out *o, u64 x) { o32(o, (u32)x); o32(o, (u32)(x >> 32)); }
static void oqid(struct out *o, struct vol *v, const struct node *n)
{
    o8(o, n->attr & A_DIR ? 0x80 : 0); o32(o, n->mtime);
    o64(o, n->off == ROOTLOC ? 1 : (u64)n->dir.first << 28 | n->off >> 5);
}
static u64 days(u32 y, u32 m, u32 d) { if (m <= 2) { y--; m += 12; } return 365ull * y + y / 4 - y / 100 + y / 400 + (153 * (m - 3) + 2) / 5 + d - 1 - 719468; }
static u64 unix_of(u32 t)
{
    u32 mo = t >> 21 & 15, d = t >> 16 & 31;
    if (!mo || mo > 12 || !d) return 315532800;         /* 1980 */
    return days((t >> 25) + 1980, mo, d) * 86400 + (t >> 11 & 31) * 3600 + (t >> 5 & 63) * 60 + (t & 31) * 2;
}
static u32 dos_of(u64 s)
{
    if (s < 315532800) return 1u << 21 | 1u << 16;
    u32 t = (u32)(s > 4354819198u ? 4354819198u : s), dy = t / 86400, r = t % 86400, z = dy + 719468, era = z / 146097, doe = z - era * 146097;
    u32 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    u32 d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9, y = yoe + era * 400 + (m <= 2);
    return (y - 1980) << 25 | m << 21 | d << 16 | (r / 3600) << 11 | (r / 60 % 60) << 5 | (r % 60) / 2;
}
static int gname(const u8 *tx, u32 len, u32 *at, const char **s)       /* a name in a message: its length, -1: a bad one */
{
    if (*at + 2 > len) return -1;
    u32 n = g16(tx + *at);
    if (*at + 2 + n > len || !n || n > PMAX) return -1;
    *s = (const char *)tx + *at + 2; *at += 2 + n;
    for (u32 i = 0; i < n; i++) if ((*s)[i] == '/' || !(*s)[i]) return -1;
    if ((*s)[0] == '.' && (n == 1 || (n == 2 && (*s)[1] == '.'))) return -1;
    return (int)n;
}
static char pb1[PMAX], pb2[PMAX];

void xf9p_serve(int h, const u8 *tx, u8 *rx, u32 cap)
{
    u32 len = g32(tx), at; u8 type = tx[4]; u16 tag = g16(tx + 5);
    struct out o = { rx, 7, cap, false };
    struct vol *v = h >= 0 && h < NVOL && vols[h] && vols[h]->used ? vols[h] : 0;
    struct fid *x = 0; struct node n, d; const char *s; int e = 0, l;
    bool changes = type == Tlcreate || type == Tmkdir || type == Tunlinkat || type == Tremove || type == Trename || type == Trenameat || type == Tsetattr || type == Twrite;
    serving++;
    if (!v || len < 7 || cap < 64) { e = E_IO; goto done; }
    if (type != Tversion && type != Tattach && type != Tauth && type != Tflush) {
        if (len < 11 || !(x = fid_get(v, g32(tx + 7)))) { e = E_BADF; goto done; }
    }
    if (changes && !v->rw) { if (type == Tremove) { fid_shut(v, x); x->used = false; } e = E_ROFS; goto done; }
    if (changes && (e = mark(v, true))) goto done;
    switch (type) {
    case Tversion: {
        u32 ms = len >= 11 ? g32(tx + 7) : 8192;
        for (int i = 0; i < NFID; i++) if (v->fids[i].used) { fid_shut(v, &v->fids[i]); v->fids[i].used = false; }
        o32(&o, ms > cap ? cap : ms); o16(&o, 8); for (s = "9P2000.L"; *s; s++) o8(&o, (u8)*s);
        break; }
    case Tattach:
        if (len < 15) { e = E_INVAL; break; }
        root_node(v, &n);
        if (!(e = fid_set(v, g32(tx + 7), "", true))) oqid(&o, v, &n);
        break;
    case Tflush: break;
    case Tclunk: e = fid_shut(v, x); x->used = false; break;
    case Tfsync: if (x->f) e = flush(v, x->f); break;
    case Twalk: {
        u32 cnt = g16(tx + 15), k; at = 17;
        if (len < 17 || cnt > 16) { e = E_INVAL; break; }
        copy_str(pb1, x->path);
        if ((e = find_path(v, pb1, &n))) break;
        o16(&o, 0);
        for (k = 0; k < cnt; k++) {
            if ((l = gname(tx, len, &at, &s)) < 0) { e = E_NOENT; break; }
            if (!(n.attr & A_DIR)) { e = E_NOTDIR; break; }
            if ((e = look(v, &n.c, s, l, &d)) || (e = join(pb1, s, l, pb1))) break;
            n = d; oqid(&o, v, &n);
        }
        if (e && !k) break;
        if (!e) e = fid_set(v, g32(tx + 11), pb1, (n.attr & A_DIR) != 0); else e = 0;
        p16(rx + 7, (u16)k);
        break; }
    case Tgetattr:
        if (x->f) n = x->f->n; else if ((e = find_path(v, x->path, &n))) break;
        o64(&o, 0x7FF); oqid(&o, v, &n);
        o32(&o, n.attr & A_DIR ? 040755 : n.attr & A_RO ? 0100444 : 0100644); o32(&o, 0); o32(&o, 0); o64(&o, 1); o64(&o, 0);
        o64(&o, n.attr & A_DIR ? 0 : n.size); o64(&o, v->csize); o64(&o, n.c.len >> 9);
        { u32 t[3] = { n.atime, n.mtime, n.ctime }; for (int i = 0; i < 3; i++) { o64(&o, unix_of(t[i])); o64(&o, 0); } }
        for (int i = 0; i < 4; i++) o64(&o, 0);
        break;
    case Tlopen: {
        u32 fl = len >= 15 ? g32(tx + 11) : 0; bool wr = (fl & L_ACCMODE) || (fl & L_TRUNC);
        if ((e = find_path(v, x->path, &n)) || (e = fid_shut(v, x))) break;
        if (n.attr & A_DIR) { if (wr) { e = E_ISDIR; break; } x->dopen = true; }
        else {
            if (wr && !v->rw) { e = E_ROFS; break; }
            if (wr && (n.attr & A_RO)) { e = E_ACCES; break; }
            if ((e = fid_open(v, x, &n))) break;
            if ((fl & L_TRUNC) && x->f->n.size) { if ((e = mark(v, true)) || (e = truncate_to(v, x->f, 0))) break; x->f->n.mtime = now_dos(0); x->f->dirty = true; }
        }
        oqid(&o, v, &n); o32(&o, 0);
        break; }
    case Tlcreate: case Tmkdir: {
        u8 ms; u32 fl = 0; at = 11;
        if ((l = gname(tx, len, &at, &s)) < 0) { e = E_INVAL; break; }
        if (type == Tlcreate && at + 4 <= len) fl = g32(tx + at);
        if ((e = find_path(v, x->path, &d)) || (e = join(x->path, s, l, pb1))) break;
        if (!(d.attr & A_DIR)) { e = E_NOTDIR; break; }
        e = look(v, &d.c, s, l, &n);
        if (!e) {
            if (type == Tmkdir || (fl & L_EXCL) || (n.attr & A_DIR)) { e = E_EXIST; break; }
            if (n.attr & A_RO) { e = E_ACCES; break; }
            if ((e = fid_set(v, x->num, pb1, false)) || (e = fid_open(v, x, &n)) || (e = truncate_to(v, x->f, 0))) break;
        } else {
            if (e != E_NOENT) break;
            int w = to_16(s, l, want16);
            if (w < 0) { e = E_INVAL; break; }
            memset(&n, 0, sizeof n);
            n.ctime = n.mtime = n.atime = now_dos(&ms); n.attr = type == Tmkdir ? A_DIR : A_ARC;
            if (type == Tmkdir) {
                u32 c;
                if ((e = grow(v, &n.c, &c)) || (e = zero_clu(v, c))) break;
                n.size = n.valid = n.c.len;
            }
            if ((e = add_node(v, &d, w, &n, ms))) { if (n.c.first) shrink(v, &n.c, 0); break; }
            if (type == Tlcreate && ((e = fid_set(v, x->num, pb1, false)) || (e = fid_open(v, x, &n)))) break;
        }
        oqid(&o, v, type == Tlcreate ? &x->f->n : &n); if (type == Tlcreate) o32(&o, 0);
        break; }
    case Tread: {
        u64 off = g64(tx + 11); u32 want = g32(tx + 19), k = 0, z;
        if (len < 23 || !x->f) { e = E_BADF; break; }
        struct ofile *f = x->f;
        if (want > cap - 11) want = cap - 11;
        if (off < f->n.size) {
            if (want > f->n.size - off) want = (u32)(f->n.size - off);
            if (off < f->n.valid) { k = f->n.valid - off < want ? (u32)(f->n.valid - off) : want; if ((e = chain_io(v, &f->n.c, off, rx + 11, k, 0, &f->lidx, &f->lclu))) break; }
            z = want - k; memset(rx + 11 + k, 0, z);
        } else want = 0;
        o32(&o, want); o.n += want;
        break; }
    case Twrite: {
        u64 off = g64(tx + 11), got; u32 k = g32(tx + 19);
        if (len < 23 || !x->f) { e = E_BADF; break; }
        if (k > len - 23) { e = E_INVAL; break; }
        struct ofile *f = x->f;
        if (off + k > (u64)v->ncl * v->csize) { e = E_NOSPC; break; }
        if ((e = set_len(v, f, off + k, &got))) {       /* the disk is full: what fits */
            if (e != E_NOSPC || got <= off) { truncate_to(v, f, f->n.size); break; }       /* the clusters it got go back */
            k = (u32)(got - off); e = 0;
        }
        if ((e = file_write(v, f, off, tx + 23, k))) break;
        f->n.mtime = now_dos(0); f->n.attr |= A_ARC;
        if (f->n.size - f->flushed >= 1u << 20 && (e = flush(v, f))) break;
        o32(&o, k);
        break; }
    case Tsetattr: {
        u32 valid = g32(tx + 11), mode = g32(tx + 15); struct ofile tmp, *f = x->f;
        if (len < 67) { e = E_INVAL; break; }
        if (!f) { if ((e = find_path(v, x->path, &n))) break; if (!(f = opened(v, &n))) { memset(&tmp, 0, sizeof tmp); tmp.n = n; tmp.flushed = n.size; f = &tmp; } }
        if (f->n.off == ROOTLOC) break;
        if (valid & SA_SIZE) {
            u64 z = g64(tx + 27);
            if (f->n.attr & A_DIR) { e = E_ISDIR; break; }
            if (z > (u64)v->ncl * v->csize) { e = E_NOSPC; break; }
            if (z < f->n.size) e = truncate_to(v, f, z);
            else if (z > f->n.size) { u64 was = f->n.size; if ((e = set_len(v, f, z, 0))) { truncate_to(v, f, was); break; } f->n.size = z; }      /* past valid: zeros by themselves */
            if (e) break;
            f->n.mtime = now_dos(0);
        }
        if (valid & SA_MODE) f->n.attr = (u16)((f->n.attr & ~A_RO) | (mode & 0200 ? 0 : A_RO));
        if (valid & SA_ATIME) f->n.atime = valid & SA_ATIME_SET ? dos_of(g64(tx + 35)) : now_dos(0);
        if (valid & SA_MTIME) f->n.mtime = valid & SA_MTIME_SET ? dos_of(g64(tx + 51)) : now_dos(0);
        f->dirty = true; e = flush(v, f);
        break; }
    case Treaddir: {
        u64 off = g64(tx + 11); u32 max = g32(tx + 19), p = (u32)off, li = 0, lc = 0; int r;
        if (len < 23 || !x->dopen) { e = E_BADF; break; }
        if (max > cap - 11) max = cap - 11;
        if ((e = find_path(v, x->path, &d))) break;
        o32(&o, 0);
        struct out q = { rx + 11, 0, max, false };
        while ((r = dir_next(v, &d.c, &p, &n, &l, &li, &lc)) > 0) {
            char dn[256]; int k = to_dos(nm16, l, dn, 255); u32 m = q.n;
            if (k <= 0) continue;
            oqid(&q, v, &n); o64(&q, p); o8(&q, n.attr & A_DIR ? 4 : 8); o16(&q, (u16)k);
            for (int i = 0; i < k; i++) o8(&q, (u8)dn[i]);
            if (q.over) { q.n = m; break; }
        }
        if (r < 0) { e = E_IO; break; }
        p32(rx + 7, q.n); o.n += q.n;
        break; }
    case Tunlinkat: case Tremove: {
        u32 fl = 0; bool any = false; at = 11;
        if (type == Tunlinkat) {
            if ((l = gname(tx, len, &at, &s)) < 0 || at + 4 > len) { e = E_INVAL; break; }
            fl = g32(tx + at);
            if ((e = join(x->path, s, l, pb1))) break;
        } else { copy_str(pb1, x->path); e = fid_shut(v, x); x->used = false; if (e) break; }
        if (!pb1[0]) { e = E_BUSY; break; }
        if ((e = find_path(v, pb1, &n))) break;
        if (opened(v, &n)) { e = E_BUSY; break; }
        if (n.attr & A_DIR) {
            u32 p = 0; struct node t; int r;
            if (type == Tunlinkat && !(fl & 0x200)) { e = E_ISDIR; break; }
            if ((r = dir_next(v, &n.c, &p, &t, &l, 0, 0)) < 0) { e = E_IO; break; }
            any = r > 0;
        } else if (fl & 0x200) { e = E_NOTDIR; break; }
        if (any) { e = E_NOTEMPTY; break; }
        if (!(e = drop_node(v, &n)) && n.c.first) e = shrink(v, &n.c, 0);
        break; }
    case Trename: case Trenameat: {
        struct fid *y; struct node t; struct ofile *f; static char old[PMAX], part[PMAX], np[PMAX]; at = 11;
        if (type == Trenameat) {
            if ((l = gname(tx, len, &at, &s)) < 0 || at + 4 > len) { e = E_INVAL; break; }
            y = fid_get(v, g32(tx + at)); at += 4;
            if ((e = join(x->path, s, l, old))) break;
        } else { if (len < 17) { e = E_INVAL; break; } y = fid_get(v, g32(tx + 11)); at = 15; copy_str(old, x->path); }
        if (!y) { e = E_BADF; break; }
        if ((l = gname(tx, len, &at, &s)) < 0) { e = E_INVAL; break; }
        if ((e = join(y->path, s, l, pb2))) break;
        if (!old[0]) { e = E_BUSY; break; }
        if ((e = find_path(v, old, &n)) || (e = find_path(v, y->path, &d))) break;
        if (!(d.attr & A_DIR)) { e = E_NOTDIR; break; }
        if (n.attr & A_DIR) {                           /* not into itself, whatever the case of the names */
            const char *p = y->path; bool in = false;
            for (;;) { const char *q = p; while (*q && *q != '/') q++; memcpy(part, y->path, (size_t)(q - y->path)); part[q - y->path] = 0; if (part[0] && !find_path(v, part, &t) && same(&t, &n)) in = true; if (!*q) break; p = q + 1; }
            if (in) { e = E_INVAL; break; }
        }
        e = look(v, &d.c, s, l, &t);
        if (!e && !same(&t, &n)) { e = E_EXIST; break; }        /* DOS doesn't replace a file */
        if (e && e != E_NOENT) break;
        int w = to_16(s, l, want16);
        if (w < 0) { e = E_INVAL; break; }
        f = opened(v, &n); t = n;
        if ((e = add_node(v, &d, w, &n, 0)) || (e = drop_node(v, &t))) break;
        if (f) { f->n.dir = n.dir; f->n.off = n.off; f->n.nent = n.nent; }
        { size_t ol = strlen(old);                      /* fids at it, and under it */
          for (int i = 0; i < NFID; i++) {
            struct fid *z = &v->fids[i];
            if (!z->used || strncmp(z->path, old, ol) || (z->path[ol] && z->path[ol] != '/')) continue;
            if (strlen(pb2) + strlen(z->path + ol) + 1 > PMAX) continue;
            copy_str(np, pb2); copy_str(np + strlen(np), z->path + ol); copy_str(z->path, np);
          } }
        break; }
    case Tstatfs:
        o32(&o, 0x2011BAB0); o32(&o, v->csize); o64(&o, v->ncl); o64(&o, v->nfree); o64(&o, v->nfree); o64(&o, 0); o64(&o, 0); o64(&o, v->start); o32(&o, 255);
        break;
    default: e = E_OPNOTSUPP;
    }
    if (v->rw && v->dirty) { int r = idle(v); if (!e) e = r; }
done:
    if (!e && o.over) e = E_IO;
    if (e) { p32(rx, 11); rx[4] = Rlerror; p16(rx + 5, tag); p32(rx + 7, (u32)e); }
    else { p32(rx, o.n); rx[4] = (u8)(type + 1); p16(rx + 5, tag); }
    serving--;
}
