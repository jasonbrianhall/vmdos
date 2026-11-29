/* Linux file systems (ext2, ext3, ext4) on vmdos's disks as 9P2000.L
   shares, for VMDOSNET under FreeDOS, in virtual-8086 mode and in VMHV's
   virtual machine alike (VMDOSNET V: LX2 [/RW]). fs9p.cpp, the 9P client
   that makes a share a DOS drive, hands its requests here instead of to
   virtio-9p or TCP, and gets the answers back at once: its caches, short
   and long names and VMHV's redirector hook are the same as for any share.

   The file systems are the ones the shell=kernel EXT4 command has
   (kh_lx_scan, kdos_host.c), read through lwext4 as there
   (kdos/drive_ext4.cpp). That copy of lwext4 is in kdos.o, whose pages are
   the heap's without shell=kernel, so this file has its own: lwext4 and
   this server are linked into one object with only lx9p_* left global
   (Makefile), with the few C library calls lwext4 makes answered here.

   As the EXT4 drives: read-only unless asked (/RW: through lwext4's
   journal, one transaction per request, nothing cached for writing); a
   journal Linux left to replay is replayed read-write and refused
   read-only; names are shown in code page 437 with {U+XXXX} for what it
   hasn't (and taken back); symbolic links are followed, an absolute one
   from the file system's root; devices, FIFOs and sockets are left out;
   new files and directories get their directory's owner. Times: ext4's
   are UTC; fs9p takes a share's as the PC clock's, so ext4tz= (as for
   EXT4) says how far the PC clock is ahead of UTC. A partition is in one
   drive system at a time: EXT4's or here, and E2FSCK, MKE2FS and INT 13h
   can't write to it meanwhile (kh_lx_mounted). */
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>

#include <ext4.h>
#include <ext4_inode.h>
#include <ext4_super.h>

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;

/* the monitor's */
int kh_lx_scan(void);
int kh_lx_get(int i, int *dev, int *num, u64 *start, u64 *size, char *label, char *disk, int disk_n);
u32 kh_lx_gen(int dev);
int kh_lx_rw(int dev, u32 gen, u64 lba, u32 n, void *buf, int write);
void kh_lx_mounted(int dev, u64 start, u64 size, int letter, int rw);
int kh_lx_in_drive(int dev, u64 start);
const char *kh_cmdline(void);
void kh_rtc(int *y, int *mo, int *d, int *h, int *mi, int *s);
void kprintf(const char *fmt, ...);
void *phys_try_alloc(u32 bytes);
__attribute__((noreturn)) void panic(const char *fmt, ...);

int lx9p_open(int n, int rw, int letter, int *rw_out, char *name, int name_n);
void lx9p_close(int h);
void lx9p_serve(int h, const u8 *tx, u8 *rx, u32 cap);
void lx9p_quiesce(void);

/* ---------------- what lwext4 (and this file) needs of a C library: the
   monitor has memcpy, strlen, strncmp, strstr, snprintf; the rest are here,
   local to this object, not kdos's (whose pages may be the heap's) ---------------- */
#define ARENA (1u << 20)
struct blk { u32 size, free; struct blk *next, *prev; };
static struct blk *arenas[64];
static int narenas;
void *malloc(size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (!n) n = 16;
    for (int pass = 0; pass < 2; pass++) {
        for (int k = 0; k < narenas; k++)
            for (struct blk *b = arenas[k]; b; b = b->next) {
                if (!b->free || b->size < n) continue;
                if (b->size >= n + sizeof(struct blk) + 32) {
                    struct blk *r = (struct blk *)((char *)(b + 1) + n);
                    r->size = b->size - (u32)n - (u32)sizeof(struct blk); r->free = 1;
                    r->next = b->next; r->prev = b; if (b->next) b->next->prev = r;
                    b->next = r; b->size = (u32)n;
                }
                b->free = 0;
                return b + 1;
            }
        if (narenas == 64) return NULL;
        u32 bytes = n + sizeof(struct blk) > ARENA ? ((u32)(n + sizeof(struct blk) + 4095) & ~4095u) : ARENA;
        struct blk *a = phys_try_alloc(bytes);
        if (!a) return NULL;
        a->size = bytes - (u32)sizeof(struct blk); a->free = 1; a->next = a->prev = NULL;
        arenas[narenas++] = a;
    }
    return NULL;
}
void free(void *p)
{
    if (!p) return;
    struct blk *b = (struct blk *)p - 1;
    b->free = 1;
    if (b->next && b->next->free) {
        b->size += (u32)sizeof(struct blk) + b->next->size;
        b->next = b->next->next; if (b->next) b->next->prev = b;
    }
    if (b->prev && b->prev->free) {
        struct blk *a = b->prev;
        a->size += (u32)sizeof(struct blk) + b->size;
        a->next = b->next; if (a->next) a->next->prev = a;
    }
}
void *calloc(size_t a, size_t b)
{
    void *p = malloc(a * b);
    if (p) memset(p, 0, a * b);
    return p;
}
int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (u8)*a - (u8)*b;
}
char *strchr(const char *s, int c)
{
    for (;; s++) { if (*s == (char)c) return (char *)s; if (!*s) return NULL; }
}
char *strrchr(const char *s, int c)
{
    const char *r = NULL;
    for (;; s++) { if (*s == (char)c) r = s; if (!*s) return (char *)r; }
}
char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) ; return r; }
char *strncpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}
void qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *))
{
    char *b = base;                                   /* shell sort: a directory block's entries */
    for (size_t gap = n / 2; gap; gap /= 2)
        for (size_t i = gap; i < n; i++)
            for (size_t j = i; j >= gap && cmp(b + (j - gap) * sz, b + j * sz) > 0; j -= gap)
                for (size_t k = 0; k < sz; k++) {
                    char t = b[(j - gap) * sz + k];
                    b[(j - gap) * sz + k] = b[j * sz + k];
                    b[j * sz + k] = t;
                }
}
void __assert_fail(const char *a, const char *f, unsigned l, const char *fn)
{
    (void)fn;
    panic("lwext4 (VMDOSNET LX): %s, %s:%u", a, f, l);   /* rather than write on */
}

/* ---------------- names: Linux's UTF-8 <-> code page 437 (as drive_ext4.cpp) ---------------- */
static const u16 cp437[128] = {
    0x00C7,0x00FC,0x00E9,0x00E2,0x00E4,0x00E0,0x00E5,0x00E7,0x00EA,0x00EB,0x00E8,0x00EF,0x00EE,0x00EC,0x00C4,0x00C5,
    0x00C9,0x00E6,0x00C6,0x00F4,0x00F6,0x00F2,0x00FB,0x00F9,0x00FF,0x00D6,0x00DC,0x00A2,0x00A3,0x00A5,0x20A7,0x0192,
    0x00E1,0x00ED,0x00F3,0x00FA,0x00F1,0x00D1,0x00AA,0x00BA,0x00BF,0x2310,0x00AC,0x00BD,0x00BC,0x00A1,0x00AB,0x00BB,
    0x2591,0x2592,0x2593,0x2502,0x2524,0x2561,0x2562,0x2556,0x2555,0x2563,0x2551,0x2557,0x255D,0x255C,0x255B,0x2510,
    0x2514,0x2534,0x252C,0x251C,0x2500,0x253C,0x255E,0x255F,0x255A,0x2554,0x2569,0x2566,0x2560,0x2550,0x256C,0x2567,
    0x2568,0x2564,0x2565,0x2559,0x2558,0x2552,0x2553,0x256B,0x256A,0x2518,0x250C,0x2588,0x2584,0x258C,0x2590,0x2580,
    0x03B1,0x00DF,0x0393,0x03C0,0x03A3,0x03C3,0x00B5,0x03C4,0x03A6,0x0398,0x03A9,0x03B4,0x221E,0x03C6,0x03B5,0x2229,
    0x2261,0x00B1,0x2265,0x2264,0x2320,0x2321,0x00F7,0x2248,0x00B0,0x2219,0x00B7,0x221A,0x207F,0x00B2,0x25A0,0x00A0 };

static int to437(u32 cp)
{
    for (int i = 0; i < 127; i++) if (cp437[i] == cp) return 0x80 + i;
    return -1;
}
static bool dos_bad(u32 c) { return c < 0x20 || c == 0x7F || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|'; }

static const char hexd[] = "0123456789ABCDEF";
/* a Linux name (n bytes) in its DOS form, into o (cap bytes): its length, or -1 too long */
static int name_to_dos(const char *s, u32 n, char *o, u32 cap)
{
    u32 k = 0;
    for (u32 i = 0; i < n;) {
        u8 c = (u8)s[i];
        u32 cp, len;
        if (c < 0x80) { cp = c; len = 1; }
        else if (c >= 0xC2 && c <= 0xDF && i + 1 < n && (s[i+1] & 0xC0) == 0x80) { cp = (c & 0x1Fu) << 6 | (s[i+1] & 0x3F); len = 2; }
        else if (c >= 0xE0 && c <= 0xEF && i + 2 < n && (s[i+1] & 0xC0) == 0x80 && (s[i+2] & 0xC0) == 0x80) {
            cp = (c & 0x0Fu) << 12 | (s[i+1] & 0x3Fu) << 6 | (s[i+2] & 0x3F); len = 3;
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) { cp = 0xDC00 + c; len = 1; }
        } else if (c >= 0xF0 && c <= 0xF4 && i + 3 < n && (s[i+1] & 0xC0) == 0x80 && (s[i+2] & 0xC0) == 0x80 && (s[i+3] & 0xC0) == 0x80) {
            cp = (c & 0x07u) << 18 | (s[i+1] & 0x3Fu) << 12 | (s[i+2] & 0x3Fu) << 6 | (s[i+3] & 0x3F); len = 4;
            if (cp < 0x10000 || cp > 0x10FFFF) { cp = 0xDC00 + c; len = 1; }
        } else { cp = 0xDC00 + c; len = 1; }
        i += len;
        int d;
        if (cp == '{' && i + 1 < n && (s[i] == 'U' || s[i] == 'u') && s[i+1] == '+') d = -1;
        else if (cp < 0x80 && !dos_bad(cp)) d = (int)cp;
        else if (cp >= 0x80 && (cp < 0xDC80 || cp > 0xDCFF)) d = to437(cp);
        else d = -1;
        if (d >= 0) { if (k + 1 > cap) return -1; o[k++] = (char)d; continue; }
        int digits = cp > 0xFFFF ? 5 : 4;
        if (k + 4 + (u32)digits > cap) return -1;
        o[k++] = '{'; o[k++] = 'U'; o[k++] = '+';
        for (int j = digits - 1; j >= 0; j--) o[k++] = hexd[(cp >> (4 * j)) & 15];
        o[k++] = '}';
    }
    return (int)k;
}

static int put_utf8(char *o, u32 k, u32 cap, u32 cp)
{
    u8 b[4]; int n;
    if (cp >= 0xDC80 && cp <= 0xDCFF) { b[0] = (u8)(cp - 0xDC00); n = 1; }
    else if (cp < 0x80) { b[0] = (u8)cp; n = 1; }
    else if (cp < 0x800) { b[0] = (u8)(0xC0 | cp >> 6); b[1] = (u8)(0x80 | (cp & 0x3F)); n = 2; }
    else if (cp < 0x10000) { b[0] = (u8)(0xE0 | cp >> 12); b[1] = (u8)(0x80 | (cp >> 6 & 0x3F)); b[2] = (u8)(0x80 | (cp & 0x3F)); n = 3; }
    else { b[0] = (u8)(0xF0 | cp >> 18); b[1] = (u8)(0x80 | (cp >> 12 & 0x3F)); b[2] = (u8)(0x80 | (cp >> 6 & 0x3F)); b[3] = (u8)(0x80 | (cp & 0x3F)); n = 4; }
    if (k + (u32)n > cap) return -1;
    memcpy(o + k, b, (size_t)n);
    return n;
}
static int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
/* a name in DOS form (n bytes) to Linux's, into o (cap): its length, or -1 */
static int name_to_linux(const char *s, u32 n, char *o, u32 cap)
{
    u32 k = 0;
    for (u32 i = 0; i < n;) {
        u8 c = (u8)s[i];
        if (c == '{' && i + 2 < n && (s[i+1] == 'U' || s[i+1] == 'u') && s[i+2] == '+') {
            u32 cp = 0, j = i + 3;
            while (j < i + 9 && j < n && hexv(s[j]) >= 0) cp = cp << 4 | (u32)hexv(s[j++]);
            if (j >= i + 7 && j < n && s[j] == '}' && cp <= 0x10FFFF) {
                int w = put_utf8(o, k, cap, cp);
                if (w < 0) return -1;
                k += (u32)w; i = j + 1;
                continue;
            }
        }
        int w = put_utf8(o, k, cap, c < 0x80 ? c : cp437[c - 0x80]);
        if (w < 0) return -1;
        k += (u32)w; i++;
    }
    return (int)k;
}

/* ---------------- times ---------------- */
static long tz_sec;                                   /* how far the PC clock is ahead of UTC (ext4tz=) */
static void tz_init(void)
{
    const char *c = kh_cmdline(), *p = c ? strstr(c, "ext4tz=") : NULL;
    tz_sec = 0;
    if (!p) return;
    p += 7;
    int sign = 1;
    if (*p == '-') { sign = -1; p++; } else if (*p == '+') p++;
    int v = 0, nd = 0;
    while (*p >= '0' && *p <= '9' && nd < 4) { v = v * 10 + (*p++ - '0'); nd++; }
    tz_sec = sign * (nd > 2 ? (v / 100 * 3600L + v % 100 * 60L) : v * 3600L);
}
/* the PC clock, as seconds since 1970 */
static u32 rtc_secs(void)
{
    int y, mo, d, h, mi, s;
    kh_rtc(&y, &mo, &d, &h, &mi, &s);
    if (mo <= 2) { y--; mo += 12; }
    u32 era = (u32)y / 400, yoe = (u32)y - era * 400;
    u32 doy = (153 * (u32)(mo - 3) + 2) / 5 + (u32)d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    u32 days = era * 146097 + doe - 719468;
    return days * 86400 + (u32)h * 3600 + (u32)mi * 60 + (u32)s;
}
static u32 now_utc(void) { return (u32)((long)rtc_secs() - tz_sec); }
static u64 to_pc(u32 t) { long v = (long)t + tz_sec; return v < 0 ? 0 : (u64)(u32)v; }
static u32 from_pc(u64 t) { return (u32)((long)(u32)t - tz_sec); }

/* ---------------- the file systems ---------------- */
enum { E_PERM = 1, E_NOENT = 2, E_IO = 5, E_BADF = 9, E_NOMEM = 12, E_ACCES = 13, E_BUSY = 16, E_EXIST = 17,
       E_NOTDIR = 20, E_ISDIR = 21, E_INVAL = 22, E_NOSPC = 28, E_ROFS = 30, E_NAMETOOLONG = 36,
       E_NOTEMPTY = 39, E_LOOP = 40, E_OPNOTSUPP = 95 };
#define NFS CONFIG_EXT4_MOUNTPOINTS_COUNT
#define PMAX 1024                                     /* a path in the file system, UTF-8, no leading '/' */
#define NFID 512

struct fid {
    u32 num;
    char *path;                                       /* symbolic links followed; "" the root */
    bool isdir, fopen, dopen, wrote;
    ext4_file f;
    ext4_dir d;
    u32 mt_set;                                       /* the mtime a write last gave it */
};
struct fs {
    bool used, rw, journal, jstopped;
    int dev, refs;
    u64 start, size;
    char mp[8], bdname[8], name[48];
    struct ext4_sblock *sb;
    struct ext4_blockdev bd;
    struct ext4_blockdev_iface ifc;
    u8 ph[512];
    u32 gen;
    struct fid *fids[NFID];
    u32 msize;
};
static struct fs fss[NFS];

static int bd_open(struct ext4_blockdev *b) { (void)b; return EOK; }
static int bd_close(struct ext4_blockdev *b) { (void)b; return EOK; }
static int bd_read(struct ext4_blockdev *b, void *buf, uint64_t blk, uint32_t n)
{
    struct fs *f = b->bdif->p_user;
    return kh_lx_rw(f->dev, f->gen, blk, n, buf, 0) ? EIO : EOK;
}
static int bd_write(struct ext4_blockdev *b, const void *buf, uint64_t blk, uint32_t n)
{
    struct fs *f = b->bdif->p_user;
    return kh_lx_rw(f->dev, f->gen, blk, n, (void *)buf, 1) ? EIO : EOK;
}

static void fs_down(struct fs *f)
{
    if (f->sb) {
        if (f->rw && f->journal && !f->jstopped) ext4_journal_stop(f->mp);
        ext4_umount(f->mp);
        f->sb = NULL;
    }
    ext4_device_unregister(f->bdname);
}

/* LXn (1 on, as EXT4 numbers them) as a share: a handle (0 on), or -(VMDOSNET's error):
   13 no such one, 14 in a drive already, 15 lwext4 can't read it, 16 its journal
   needs replaying (/RW), 17 no file system on it yet. *rw_out: read-write after all? */
int lx9p_open(int n, int rw, int letter, int *rw_out, char *name, int name_n)
{
    static bool tz_done;
    if (!tz_done) { tz_init(); tz_done = true; }
    int cnt = kh_lx_scan();
    if (n < 1 || n > cnt) return -13;
    int dev, num; u64 start, size; char label[17], disk[64];
    int g = kh_lx_get(n - 1, &dev, &num, &start, &size, label, disk, sizeof disk);
    if (g < 0) return -13;
    if (g > 0) return -17;
    for (int i = 0; i < NFS; i++)
        if (fss[i].used && fss[i].dev == dev && fss[i].start == start) {
            if (rw && !fss[i].rw && fss[i].refs) return -14;    /* another drive has it read-only */
            if (fss[i].refs) { fss[i].refs++; *rw_out = fss[i].rw; snprintf(name, (size_t)name_n, "%s", fss[i].name); return i; }
            fs_down(&fss[i]);
            kh_lx_mounted(fss[i].dev, fss[i].start, fss[i].size, 0, 0);
            fss[i].used = false;
        }
    if (kh_lx_in_drive(dev, start)) return -14;          /* the shell's EXT4 has it */
    int h = -1;
    for (int i = 0; i < NFS; i++) if (!fss[i].used) { h = i; break; }
    if (h < 0) return -14;
    struct fs *f = &fss[h];
    memset(f, 0, sizeof *f);
    f->dev = dev; f->start = start; f->size = size; f->gen = kh_lx_gen(dev);
    snprintf(f->bdname, sizeof f->bdname, "n%d", h);
    snprintf(f->mp, sizeof f->mp, "/n%d/", h);
    f->ifc.open = bd_open; f->ifc.bread = bd_read; f->ifc.bwrite = bd_write; f->ifc.close = bd_close;
    f->ifc.ph_bsize = 512; f->ifc.ph_bcnt = start + size; f->ifc.ph_bbuf = f->ph; f->ifc.p_user = f;
    f->bd.bdif = &f->ifc;
    f->bd.part_offset = start * 512; f->bd.part_size = size * 512;
    if (ext4_device_register(&f->bd, f->bdname) != EOK) return -14;
    int r = ext4_mount(f->bdname, f->mp, true);             /* read-only first, to see what it is */
    if (r != EOK) {
        kprintf("9p: LX%d: %s\n", n, r == ENOTSUP ? "it uses ext4 features lwext4 doesn't have (inline data, encryption, casefold, large_dir, bigalloc?)"
                                                    : "not a file system lwext4 can read");
        ext4_device_unregister(f->bdname);
        return -15;
    }
    ext4_get_sblock(f->mp, &f->sb);
    u32 inc = ext4_get32(f->sb, features_incompatible), roc = ext4_get32(f->sb, features_read_only);
    f->journal = ext4_sb_feature_com(f->sb, EXT4_FCOM_HAS_JOURNAL);
    bool recover = f->journal && (inc & EXT4_FINCOM_RECOVER);
    if (rw && (roc & ~CONFIG_SUPPORTED_FRO_COM)) { rw = 0; kprintf("9p: LX%d: read-only: it uses features lwext4 can't write\n", n); }
    if (rw && (ext4_get16(f->sb, state) & EXT4_SUPERBLOCK_STATE_ERROR_FS)) { rw = 0; kprintf("9p: LX%d: read-only: Linux found errors in it (run fsck)\n", n); }
    if (!rw && recover) {
        kprintf("9p: LX%d: Linux didn't shut down cleanly: its journal needs replaying (/RW does)\n", n);
        fs_down(f);
        return -16;
    }
    if (rw) {
        ext4_umount(f->mp); f->sb = NULL;
        if (ext4_mount(f->bdname, f->mp, false) != EOK) { ext4_device_unregister(f->bdname); return -15; }
        ext4_get_sblock(f->mp, &f->sb);
        if (f->journal && (ext4_recover(f->mp) != EOK || ext4_journal_start(f->mp) != EOK)) {
            kprintf("9p: LX%d: its journal can't be replayed or started\n", n);
            ext4_umount(f->mp); f->sb = NULL;
            ext4_device_unregister(f->bdname);
            return -15;
        }
    }
    f->rw = rw != 0;
    f->used = true;
    f->refs = 1;
    kh_lx_mounted(dev, start, size, letter, f->rw);        /* E2FSCK, MKE2FS, INT 13h, EXT4: hands off */
    char lb[40] = "";
    memcpy(label, f->sb->volume_name, 16); label[16] = 0;
    if (label[0]) { int k = name_to_dos(label, (u32)strlen(label), lb + 1, 30); if (k > 0) { lb[0] = ' '; lb[k + 1] = 0; } }
    snprintf(f->name, sizeof f->name, "LX%d%s (%s)", n, lb,
             f->journal ? (ext4_sb_feature_incom(f->sb, EXT4_FINCOM_EXTENTS) ? "ext4" : "ext3") : "ext2");
    snprintf(name, (size_t)name_n, "%s", f->name);
    *rw_out = f->rw;
    kprintf("9p: LX%d is %s, partition %d of %s, %s\n", n, f->name, num, disk, f->rw ? "read-write" : "read-only");
    return h;
}

static void fid_drop(struct fs *f, int i);
void lx9p_close(int h)
{
    if (h < 0 || h >= NFS || !fss[h].used) return;
    struct fs *f = &fss[h];
    if (--f->refs > 0) return;
    for (int i = 0; i < NFID; i++) if (f->fids[i]) fid_drop(f, i);
    fs_down(f);
    kh_lx_mounted(f->dev, f->start, f->size, 0, 0);
    f->used = false;
}

/* Power-off, reboot: the journals stopped, so Linux finds the file systems
   clean. Should the machine stay on, the next change starts one again. */
static int serving;                                   /* in lx9p_serve (a reboot from a timer tick) */
void lx9p_quiesce(void)
{
    if (serving) { kprintf("9p: in the middle of a request: the journals left for Linux to replay\n"); return; }
    for (int i = 0; i < NFS; i++)
        if (fss[i].used && fss[i].rw && fss[i].journal && !fss[i].jstopped) {
            ext4_journal_stop(fss[i].mp);
            fss[i].jstopped = true;
        }
}

/* ---------------- paths ---------------- */
static char ap_buf[PMAX + 16], ap_buf2[PMAX + 16];
static const char *ap(struct fs *f, const char *rel, char *b) { snprintf(b, PMAX + 16, "%s%s", f->mp, rel); return b; }

struct st { u32 ino, mode, uid, gid, nlink, at, mt, ct; u64 size, blocks; };
static int lst(struct fs *f, const char *rel, struct st *s)
{
    struct ext4_inode in;
    u32 ino;
    int r = ext4_raw_inode_fill(ap(f, rel, ap_buf), &ino, &in);
    if (r != EOK) return r == ENOTDIR ? E_NOTDIR : E_NOENT;
    s->ino = ino;
    s->mode = ext4_inode_get_mode(f->sb, &in);
    s->size = ext4_inode_get_size(f->sb, &in);
    s->uid = ext4_inode_get_uid(&in); s->gid = ext4_inode_get_gid(&in);
    s->nlink = ext4_inode_get_links_cnt(&in);
    s->blocks = ext4_inode_get_blocks_count(f->sb, &in);
    s->at = ext4_inode_get_access_time(&in); s->mt = ext4_inode_get_modif_time(&in); s->ct = ext4_inode_get_change_inode_time(&in);
    return 0;
}
static u32 ty(const struct st *s) { return s->mode & EXT4_INODE_MODE_TYPE_MASK; }

/* cur (a resolved path, PMAX) + more ("a/b", Linux's names; changed): cur
   with it walked, symbolic links followed (the last one too if follow_last);
   0 or errno. The last name need not be there if may_miss (cur is then its path). */
static char rest_buf[2 * PMAX], link_buf[PMAX];
static int walk_path(struct fs *f, char *cur, const char *more, bool follow_last, bool may_miss, struct st *out)
{
    size_t rl = strlen(more);
    if (rl >= sizeof rest_buf) return E_NAMETOOLONG;
    memcpy(rest_buf, more, rl + 1);
    char *rest = rest_buf;
    int hops = 0;
    struct st s;
    if (lst(f, cur, &s)) return E_NOENT;
    while (*rest) {
        char *sl = strchr(rest, '/');
        size_t n = sl ? (size_t)(sl - rest) : strlen(rest);
        char comp[256];
        if (n > 255) return E_NAMETOOLONG;
        memcpy(comp, rest, n); comp[n] = 0;
        rest += sl ? n + 1 : n;
        if (!n || !strcmp(comp, ".")) continue;
        if (ty(&s) != EXT4_INODE_MODE_DIRECTORY) return E_NOTDIR;
        if (!strcmp(comp, "..")) {
            char *p = strrchr(cur, '/');
            if (p) *p = 0; else cur[0] = 0;
            lst(f, cur, &s);
            continue;
        }
        size_t cl = strlen(cur);
        if (cl + 1 + n + 1 > PMAX) return E_NAMETOOLONG;
        if (cl) cur[cl++] = '/';
        memcpy(cur + cl, comp, n + 1);
        int e = lst(f, cur, &s);
        if (e) {
            if (may_miss && !*rest) { s.mode = 0; break; }
            return e;
        }
        if (ty(&s) == EXT4_INODE_MODE_SOFTLINK && (follow_last || *rest)) {
            if (++hops > 16) return E_LOOP;
            size_t k = 0;
            if (ext4_readlink(ap(f, cur, ap_buf), link_buf, sizeof link_buf - 1, &k) != EOK || !k) return E_NOENT;
            link_buf[k] = 0;
            cur[cl ? cl - 1 : 0] = 0;                          /* back to the link's directory */
            if (link_buf[0] == '/') cur[0] = 0;               /* from this file system's root */
            size_t left = strlen(rest);
            if (k + 1 + left + 1 > sizeof rest_buf) return E_NAMETOOLONG;
            memmove(rest_buf + k + 1, rest, left + 1);
            memcpy(rest_buf, link_buf, k);
            rest_buf[k] = left ? '/' : 0;
            rest = rest_buf;
            lst(f, cur, &s);
        }
    }
    if (out) *out = s;
    return 0;
}

/* ---------------- fids ---------------- */
static struct fid *fid_get(struct fs *f, u32 num)
{
    for (int i = 0; i < NFID; i++) if (f->fids[i] && f->fids[i]->num == num) return f->fids[i];
    return NULL;
}
static void fid_close(struct fid *x)
{
    if (x->fopen) ext4_fclose(&x->f);
    if (x->dopen) ext4_dir_close(&x->d);
    x->fopen = x->dopen = false;
}
static void fid_drop(struct fs *f, int i)
{
    struct fid *x = f->fids[i];
    fid_close(x);
    free(x->path);
    free(x);
    f->fids[i] = NULL;
}
static void fid_del(struct fs *f, u32 num)
{
    for (int i = 0; i < NFID; i++) if (f->fids[i] && f->fids[i]->num == num) { fid_drop(f, i); return; }
}
/* num with path (copied): 0 or errno */
static int fid_set(struct fs *f, u32 num, const char *path, bool isdir)
{
    size_t l = strlen(path);
    char *p = malloc(l + 1);
    if (!p) return E_NOMEM;
    memcpy(p, path, l + 1);
    struct fid *x = fid_get(f, num);
    if (x) { fid_close(x); free(x->path); }
    else {
        int i = 0;
        while (i < NFID && f->fids[i]) i++;
        if (i == NFID || !(x = calloc(1, sizeof *x))) { free(p); return E_NOMEM; }
        f->fids[i] = x;
        x->num = num;
    }
    x->path = p; x->isdir = isdir; x->wrote = false; x->mt_set = 0;
    return 0;
}
static bool busy(struct fs *f, u32 ino)
{
    for (int i = 0; i < NFID; i++) if (f->fids[i] && f->fids[i]->fopen && f->fids[i]->f.inode == ino) return true;
    return false;
}
/* paths under old (it, and inside it) are under nw now */
static void fids_renamed(struct fs *f, const char *old, const char *nw)
{
    size_t ol = strlen(old), nl = strlen(nw);
    for (int i = 0; i < NFID; i++) {
        struct fid *x = f->fids[i];
        if (!x || strncmp(x->path, old, ol) || (x->path[ol] && x->path[ol] != '/')) continue;
        size_t tl = strlen(x->path + ol);
        char *p = malloc(nl + tl + 1);
        if (!p) continue;
        memcpy(p, nw, nl); memcpy(p + nl, x->path + ol, tl + 1);
        free(x->path); x->path = p;
    }
}

/* ---------------- messages ---------------- */
enum { Rlerror = 7, Tstatfs = 8, Tlopen = 12, Tlcreate = 14, Trename = 20, Treadlink = 22, Tgetattr = 24,
       Tsetattr = 26, Txattrwalk = 30, Treaddir = 40, Tfsync = 50, Tmkdir = 72, Trenameat = 74, Tunlinkat = 76,
       Tversion = 100, Tauth = 102, Tattach = 104, Tflush = 108, Twalk = 110, Tread = 116, Twrite = 118,
       Tclunk = 120, Tremove = 122 };
enum { L_ACCMODE = 3, L_WRONLY = 1, L_RDWR = 2, L_CREAT = 0x40, L_EXCL = 0x80, L_TRUNC = 0x200 };
enum { SA_MODE = 1, SA_SIZE = 8, SA_ATIME = 0x10, SA_MTIME = 0x20, SA_ATIME_SET = 0x80, SA_MTIME_SET = 0x100 };

static inline u16 g16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
static inline u32 g32(const u8 *p) { return g16(p) | (u32)g16(p + 2) << 16; }
static inline u64 g64(const u8 *p) { return g32(p) | (u64)g32(p + 4) << 32; }
static inline void p16(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static inline void p32(u8 *p, u32 v) { p16(p, (u16)v); p16(p + 2, (u16)(v >> 16)); }
static inline void p64(u8 *p, u64 v) { p32(p, (u32)v); p32(p + 4, (u32)(v >> 32)); }

struct out { u8 *b; u32 n, cap; bool over; };
static void o8(struct out *o, u8 v) { if (o->n + 1 > o->cap) { o->over = true; return; } o->b[o->n++] = v; }
static void o16(struct out *o, u16 v) { if (o->n + 2 > o->cap) { o->over = true; return; } p16(o->b + o->n, v); o->n += 2; }
static void o32(struct out *o, u32 v) { if (o->n + 4 > o->cap) { o->over = true; return; } p32(o->b + o->n, v); o->n += 4; }
static void o64(struct out *o, u64 v) { if (o->n + 8 > o->cap) { o->over = true; return; } p64(o->b + o->n, v); o->n += 8; }
static void oqid(struct out *o, const struct st *s)
{
    u32 t = ty(s);
    o8(o, t == EXT4_INODE_MODE_DIRECTORY ? 0x80 : t == EXT4_INODE_MODE_SOFTLINK ? 0x02 : 0);
    o32(o, s->mt); o64(o, s->ino);
}

/* a string of a message at *at (advanced), as a Linux name: its length, or -1 */
static int gname(const u8 *tx, u32 len, u32 *at, char *o, u32 cap)
{
    if (*at + 2 > len) return -1;
    u32 n = g16(tx + *at);
    if (*at + 2 + n > len) return -1;
    const char *s = (const char *)tx + *at + 2;
    *at += 2 + n;
    for (u32 i = 0; i < n; i++) if (s[i] == '/' || !s[i]) return -1;
    int k = name_to_linux(s, n, o, cap - 1);
    if (k < 0) return -1;
    o[k] = 0;
    return k;
}

/* the path of name in directory dir (cap PMAX): 0 or errno */
static int child(const char *dir, const char *name, char *o)
{
    size_t dl = strlen(dir), nl = strlen(name);
    if (!nl || !strcmp(name, ".") || !strcmp(name, "..")) return E_INVAL;
    if (dl + 1 + nl + 1 > PMAX) return E_NAMETOOLONG;
    memcpy(o, dir, dl);
    if (dl) o[dl++] = '/';
    memcpy(o + dl, name, nl + 1);
    return 0;
}

/* a new file or directory: its directory's owner, mode, the times now */
static void new_owner(struct fs *f, const char *p, const char *parent, u32 mode)
{
    u32 uid = 0, gid = 0, t = now_utc(), m;
    if (ext4_owner_get(ap(f, parent, ap_buf2), &uid, &gid) == EOK) ext4_owner_set(ap(f, p, ap_buf), uid, gid);
    if (ext4_mode_get(ap(f, p, ap_buf), &m) == EOK) ext4_mode_set(ap_buf, (m & EXT4_INODE_MODE_TYPE_MASK) | (mode & 07777));
    ext4_atime_set(ap_buf, t); ext4_mtime_set(ap_buf, t); ext4_ctime_set(ap_buf, t); ext4_crtime_set(ap_buf, t);
}

static int err_of(int r) { return r == EOK ? 0 : r; }    /* lwext4's are Linux's errno values */

/* zeros from the end of the open file to at */
static int fill_to(ext4_file *fh, u64 at)
{
    static const u8 zero[4096];
    u64 fs = ext4_fsize(fh);
    if (ext4_fseek(fh, (int64_t)fs, SEEK_SET) != EOK) return E_IO;
    while (fs < at) {
        size_t k = at - fs > sizeof zero ? sizeof zero : (size_t)(at - fs), w = 0;
        int r = ext4_fwrite(fh, zero, k, &w);
        if (r != EOK || w != k) return r != EOK ? r : E_NOSPC;
        fs += w;
    }
    return 0;
}

static char pbuf[PMAX], pbuf2[PMAX], nbuf[PMAX], nbuf2[PMAX];
static char dname[1024];

/* one request: its answer into rx (cap bytes) */
void lx9p_serve(int h, const u8 *tx, u8 *rx, u32 cap)
{
    u32 len = g32(tx);
    u8 type = tx[4];
    u16 tag = g16(tx + 5);
    struct out o = { rx, 7, cap, false };
    int e = 0;
    serving++;
    struct fs *f = h >= 0 && h < NFS && fss[h].used ? &fss[h] : NULL;
    if (!f || len < 7 || cap < 64) { e = E_IO; goto fail; }
    if (f->jstopped && type != Tread && type != Treaddir && type != Tgetattr && type != Twalk && type != Tclunk &&
        type != Tstatfs && type != Tversion && type != Tattach) {
        if (ext4_journal_start(f->mp) != EOK) { e = E_IO; goto fail; }
        f->jstopped = false;
    }

    switch (type) {
    case Tversion: {
        u32 ms = len >= 11 ? g32(tx + 7) : 8192;
        if (ms > cap) ms = cap;
        f->msize = ms;
        for (int i = 0; i < NFID; i++) if (f->fids[i]) fid_drop(f, i);
        o32(&o, ms);
        o16(&o, 8); for (const char *v = "9P2000.L"; *v; v++) o8(&o, (u8)*v);
        break;
    }
    case Tattach: {
        struct st s;
        if (len < 15) { e = E_INVAL; break; }
        if ((e = lst(f, "", &s)) || (e = fid_set(f, g32(tx + 7), "", true))) break;
        oqid(&o, &s);
        break;
    }
    case Tauth: e = E_OPNOTSUPP; break;
    case Tflush: break;
    case Tclunk: fid_del(f, g32(tx + 7)); break;
    case Twalk: {
        struct fid *x = fid_get(f, g32(tx + 7));
        u32 nf = g32(tx + 11), at = 17;
        u16 nw = g16(tx + 15);
        if (!x) { e = E_BADF; break; }
        if (nw > 16) { e = E_INVAL; break; }
        strcpy(pbuf, x->path);
        bool isdir = x->isdir;
        u32 at_n = o.n;
        o16(&o, 0);
        int k = 0;
        for (; k < nw; k++) {
            struct st s;
            if (gname(tx, len, &at, nbuf, sizeof nbuf) < 0) { e = E_NOENT; break; }
            if (!strcmp(nbuf, "..") || !strcmp(nbuf, ".")) { e = E_NOENT; break; }   /* fs9p never sends them */
            if ((e = walk_path(f, pbuf, nbuf, true, false, &s))) break;
            u32 t = ty(&s);
            if (t != EXT4_INODE_MODE_DIRECTORY && t != EXT4_INODE_MODE_FILE) { e = E_NOENT; break; }
            isdir = t == EXT4_INODE_MODE_DIRECTORY;
            oqid(&o, &s);
        }
        if (k < nw && !k) break;                             /* the first: an error */
        e = 0;
        p16(rx + at_n, (u16)k);
        if (k == nw && (e = fid_set(f, nf, pbuf, isdir))) break;
        break;
    }
    case Tgetattr: {
        struct fid *x = fid_get(f, g32(tx + 7));
        struct st s;
        if (!x) { e = E_BADF; break; }
        if ((e = lst(f, x->path, &s))) break;
        o64(&o, 0x7FF);
        oqid(&o, &s);
        o32(&o, s.mode); o32(&o, s.uid); o32(&o, s.gid); o64(&o, s.nlink); o64(&o, 0);
        o64(&o, s.size); o64(&o, 4096); o64(&o, s.blocks);
        o64(&o, to_pc(s.at)); o64(&o, 0); o64(&o, to_pc(s.mt)); o64(&o, 0); o64(&o, to_pc(s.ct)); o64(&o, 0);
        o64(&o, 0); o64(&o, 0); o64(&o, 0); o64(&o, 0);
        break;
    }
    case Tlopen: {
        struct fid *x = fid_get(f, g32(tx + 7));
        u32 fl = g32(tx + 11);
        struct st s;
        if (!x) { e = E_BADF; break; }
        if ((e = lst(f, x->path, &s))) break;
        fid_close(x);
        if (ty(&s) == EXT4_INODE_MODE_DIRECTORY) {
            if ((fl & L_ACCMODE) != 0) { e = E_ISDIR; break; }
            snprintf(ap_buf2, sizeof ap_buf2, "%s%s%s", f->mp, x->path, x->path[0] ? "/" : "");
            if ((e = err_of(ext4_dir_open(&x->d, ap_buf2)))) break;
            x->dopen = true;
        } else {
            bool wr = (fl & L_ACCMODE) != 0 || (fl & L_TRUNC);
            if (wr && !f->rw) { e = E_ROFS; break; }
            if ((e = err_of(ext4_fopen(&x->f, ap(f, x->path, ap_buf2), wr ? "r+b" : "rb")))) break;
            x->fopen = true;
            if ((fl & L_TRUNC) && ext4_fsize(&x->f)) {
                if ((e = err_of(ext4_ftruncate(&x->f, 0)))) break;
                x->wrote = true;
                lst(f, x->path, &s);
            }
        }
        oqid(&o, &s); o32(&o, 0);
        break;
    }
    case Tlcreate: {
        struct fid *x = fid_get(f, g32(tx + 7));
        u32 at = 11;
        struct st s;
        if (!x) { e = E_BADF; break; }
        if (gname(tx, len, &at, nbuf, sizeof nbuf) < 0 || at + 12 > len) { e = E_INVAL; break; }
        u32 fl = g32(tx + at), mode = g32(tx + at + 4);
        if (!f->rw) { e = E_ROFS; break; }
        if ((e = child(x->path, nbuf, pbuf))) break;
        bool existed = !lst(f, pbuf, &s);
        if (existed && (fl & L_EXCL)) { e = E_EXIST; break; }
        if (existed && ty(&s) != EXT4_INODE_MODE_FILE) { e = E_EXIST; break; }
        fid_close(x);
        ext4_file fh;
        if ((e = err_of(ext4_fopen(&fh, ap(f, pbuf, ap_buf2), "w+b")))) break;
        if (!existed) new_owner(f, pbuf, x->path, mode & 0777);
        if ((e = fid_set(f, x->num, pbuf, false))) { ext4_fclose(&fh); break; }
        x = fid_get(f, g32(tx + 7));
        x->f = fh; x->fopen = true; x->wrote = true;
        if ((e = lst(f, pbuf, &s))) break;
        oqid(&o, &s); o32(&o, 0);
        break;
    }
    case Tread: {
        struct fid *x = fid_get(f, g32(tx + 7));
        u64 off = g64(tx + 11);
        u32 n = g32(tx + 19), got = 0;
        if (!x || !x->fopen) { e = E_BADF; break; }
        if (n > cap - 11) n = cap - 11;
        u64 fs = ext4_fsize(&x->f);
        if (off < fs) {
            size_t want = fs - off < n ? (size_t)(fs - off) : n, r = 0;
            if (ext4_fseek(&x->f, (int64_t)off, SEEK_SET) != EOK || ext4_fread(&x->f, rx + 11, want, &r) != EOK) { e = E_IO; break; }
            got = (u32)r;
        }
        o32(&o, got);
        o.n += got;
        break;
    }
    case Twrite: {
        struct fid *x = fid_get(f, g32(tx + 7));
        u64 off = g64(tx + 11);
        u32 n = g32(tx + 19);
        size_t w = 0;
        if (!x || !x->fopen) { e = E_BADF; break; }
        if (!f->rw) { e = E_ROFS; break; }
        if (23 + n > len) { e = E_INVAL; break; }
        if (off > ext4_fsize(&x->f) && (e = fill_to(&x->f, off))) break;
        if (ext4_fseek(&x->f, (int64_t)off, SEEK_SET) != EOK) { e = E_IO; break; }
        int r = n ? ext4_fwrite(&x->f, tx + 23, n, &w) : EOK;
        if (r != EOK && !w) { e = r; break; }              /* short: the disk is full */
        x->wrote = true;
        u32 t = now_utc();
        if (t != x->mt_set) {                              /* the time it changed, as Linux would */
            ext4_mtime_set(ap(f, x->path, ap_buf2), t); ext4_ctime_set(ap_buf2, t);
            x->mt_set = t;
        }
        o32(&o, (u32)w);
        break;
    }
    case Tsetattr: {
        struct fid *x = fid_get(f, g32(tx + 7));
        u32 valid = g32(tx + 11), mode = g32(tx + 15);
        u64 size = g64(tx + 27), at_s = g64(tx + 35), mt_s = g64(tx + 51);
        struct st s;
        if (!x) { e = E_BADF; break; }
        if (len < 67) { e = E_INVAL; break; }
        if (!f->rw) { e = E_ROFS; break; }
        if ((e = lst(f, x->path, &s))) break;
        const char *p = ap(f, x->path, ap_buf2);
        u32 now = now_utc();
        if (valid & SA_MODE) {
            u32 m = s.mode & 07777, want = mode & 07777;
            if ((want & 0200) != (m & 0200))                 /* DOS's read-only: the write bits, as EXT4 does */
                m = !(want & 0200) ? m & ~0222u : m | 0200 | (m & 0040 ? 0020 : 0) | (m & 0004 && (m & 0002) ? 0002 : 0);
            if ((e = err_of(ext4_mode_set(p, ty(&s) | m)))) break;
        }
        if (valid & SA_SIZE) {
            if (ty(&s) != EXT4_INODE_MODE_FILE) { e = E_ISDIR; break; }
            ext4_file tmp, *fh = &x->f;
            if (!x->fopen) { if ((e = err_of(ext4_fopen(&tmp, p, "r+b")))) break; fh = &tmp; }
            if (size < ext4_fsize(fh)) e = err_of(ext4_ftruncate(fh, size));
            else if (size > ext4_fsize(fh)) e = fill_to(fh, size);
            if (fh == &tmp) ext4_fclose(&tmp);
            if (e) break;
            if (!(valid & SA_MTIME)) ext4_mtime_set(p, now);
        }
        if (valid & SA_ATIME) ext4_atime_set(p, (valid & SA_ATIME_SET) ? from_pc(at_s) : now);
        if (valid & SA_MTIME) {
            u32 t = (valid & SA_MTIME_SET) ? from_pc(mt_s) : now;
            ext4_mtime_set(p, t);
            x->mt_set = now;                               /* a later write in this second leaves it */
        }
        ext4_ctime_set(p, now);
        break;
    }
    case Treaddir: {
        struct fid *x = fid_get(f, g32(tx + 7));
        u64 off = g64(tx + 11);
        u32 n = g32(tx + 19);
        if (!x || !x->dopen) { e = E_BADF; break; }
        if (n > cap - 11) n = cap - 11;
        x->d.next_off = off;
        u32 at_n = o.n;
        o32(&o, 0);
        struct out d = { rx + 11, 0, n, false };
        for (;;) {
            u64 here = x->d.next_off;
            const ext4_direntry *de = ext4_dir_entry_next(&x->d);
            if (!de) break;
            if (!de->inode || !de->name_length) continue;
            u32 nl = de->name_length;
            if ((nl == 1 && de->name[0] == '.') || (nl == 2 && de->name[0] == '.' && de->name[1] == '.')) continue;
            struct st s;
            memcpy(nbuf, de->name, nl); nbuf[nl] = 0;
            strcpy(pbuf, x->path);
            if (walk_path(f, pbuf, nbuf, true, false, &s)) continue;          /* a dangling link */
            u32 t = ty(&s);
            if (t != EXT4_INODE_MODE_DIRECTORY && t != EXT4_INODE_MODE_FILE) continue;   /* devices, FIFOs, sockets */
            int dl = name_to_dos(nbuf, nl, dname, 255);
            if (dl <= 0) continue;
            u32 mark = d.n;
            oqid(&d, &s);
            o64(&d, x->d.next_off);
            o8(&d, t == EXT4_INODE_MODE_DIRECTORY ? 4 : 8);
            o16(&d, (u16)dl);
            for (int i = 0; i < dl; i++) o8(&d, (u8)dname[i]);
            if (d.over) { d.n = mark; x->d.next_off = here; break; }        /* next time */
        }
        p32(rx + at_n, d.n);
        o.n += d.n;
        break;
    }
    case Tmkdir: {
        struct fid *x = fid_get(f, g32(tx + 7));
        u32 at = 11;
        struct st s;
        if (!x) { e = E_BADF; break; }
        if (gname(tx, len, &at, nbuf, sizeof nbuf) < 0 || at + 8 > len) { e = E_INVAL; break; }
        if (!f->rw) { e = E_ROFS; break; }
        if ((e = child(x->path, nbuf, pbuf))) break;
        if (!lst(f, pbuf, &s)) { e = E_EXIST; break; }
        if ((e = err_of(ext4_dir_mk(ap(f, pbuf, ap_buf2))))) break;
        new_owner(f, pbuf, x->path, g32(tx + at) & 0777);
        if ((e = lst(f, pbuf, &s))) break;
        oqid(&o, &s);
        break;
    }
    case Tunlinkat: case Tremove: {
        struct fid *x = fid_get(f, g32(tx + 7));
        u32 at = 11, fl = 0;
        struct st s;
        if (!x) { e = E_BADF; break; }
        if (type == Tunlinkat) {
            if (gname(tx, len, &at, nbuf, sizeof nbuf) < 0 || at + 4 > len) { e = E_INVAL; break; }
            fl = g32(tx + at);
            if ((e = child(x->path, nbuf, pbuf))) break;
        } else strcpy(pbuf, x->path);
        if (type == Tremove) fid_del(f, g32(tx + 7));        /* gone, whatever happens */
        if (!f->rw) { e = E_ROFS; break; }
        if (!pbuf[0]) { e = E_BUSY; break; }
        if ((e = lst(f, pbuf, &s))) break;
        const char *p = ap(f, pbuf, ap_buf2);
        if (ty(&s) == EXT4_INODE_MODE_DIRECTORY) {
            if (type == Tunlinkat && !(fl & 0x200)) { e = E_ISDIR; break; }
            ext4_dir d;                                       /* ext4_dir_rm takes everything in it */
            snprintf(ap_buf, sizeof ap_buf, "%s/", p);
            if ((e = err_of(ext4_dir_open(&d, ap_buf)))) break;
            const ext4_direntry *de;
            bool empty = true;
            while ((de = ext4_dir_entry_next(&d)))
                if (de->inode && !(de->name_length == 1 && de->name[0] == '.') && !(de->name_length == 2 && de->name[0] == '.' && de->name[1] == '.')) { empty = false; break; }
            ext4_dir_close(&d);
            if (!empty) { e = E_NOTEMPTY; break; }
            for (int i = 0; i < NFID; i++)                   /* a listing open on it */
                if (f->fids[i] && f->fids[i]->dopen && !strcmp(f->fids[i]->path, pbuf)) fid_close(f->fids[i]);
            e = err_of(ext4_dir_rm(p));
        } else {
            if (type == Tunlinkat && (fl & 0x200)) { e = E_NOTDIR; break; }
            if (busy(f, s.ino)) { e = E_BUSY; break; }       /* lwext4 would free an open file's blocks */
            e = err_of(ext4_fremove(p));
        }
        break;
    }
    case Trenameat: case Trename: {
        struct fid *x = fid_get(f, g32(tx + 7)), *y;
        u32 at = 11;
        struct st s, s2;
        if (!x) { e = E_BADF; break; }
        if (type == Trenameat) {
            if (gname(tx, len, &at, nbuf, sizeof nbuf) < 0 || at + 4 > len) { e = E_INVAL; break; }
            y = fid_get(f, g32(tx + at)); at += 4;
            if ((e = child(x->path, nbuf, pbuf))) break;
        } else {
            y = fid_get(f, g32(tx + 11)); at = 15;
            strcpy(pbuf, x->path);
        }
        if (!y) { e = E_BADF; break; }
        if (gname(tx, len, &at, nbuf2, sizeof nbuf2) < 0) { e = E_INVAL; break; }
        if ((e = child(y->path, nbuf2, pbuf2))) break;
        if (!f->rw) { e = E_ROFS; break; }
        if (!pbuf[0]) { e = E_BUSY; break; }
        if ((e = lst(f, pbuf, &s))) break;
        if (!lst(f, pbuf2, &s2)) {
            if (s2.ino != s.ino) { e = E_EXIST; break; }     /* DOS doesn't replace a file */
            if (!strcmp(pbuf, pbuf2)) break;
        }
        size_t l = strlen(pbuf);                             /* not into itself */
        if (ty(&s) == EXT4_INODE_MODE_DIRECTORY && !strncmp(pbuf2, pbuf, l) && pbuf2[l] == '/') { e = E_INVAL; break; }
        if ((e = err_of(ext4_frename(ap(f, pbuf, ap_buf2), ap(f, pbuf2, ap_buf))))) break;
        ext4_ctime_set(ap_buf, now_utc());
        fids_renamed(f, pbuf, pbuf2);
        break;
    }
    case Tstatfs: {
        struct ext4_mount_stats ms;
        if ((e = err_of(ext4_mount_point_stats(f->mp, &ms)))) break;
        o32(&o, 0xEF53); o32(&o, ms.block_size);
        o64(&o, ms.blocks_count); o64(&o, ms.free_blocks_count); o64(&o, ms.free_blocks_count);
        o64(&o, ms.inodes_count); o64(&o, ms.free_inodes_count); o64(&o, f->start); o32(&o, 255);
        break;
    }
    case Tfsync: break;                                  /* written already: no write-back cache */
    case Treadlink: case Txattrwalk: default:
        e = E_OPNOTSUPP;
        break;
    }
    if (!e && !o.over) {
        p32(rx, o.n); rx[4] = (u8)(type + 1); p16(rx + 5, tag);
        serving--;
        return;
    }
    if (!e) e = E_IO;
fail:
    p32(rx, 11); rx[4] = Rlerror; p16(rx + 5, tag); p32(rx + 7, (u32)e);
    serving--;
}
