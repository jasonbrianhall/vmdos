/* vmdos: the Linux file systems on vmdos's disks as devices for e2fsprogs
   (E2FSCK.EXE, MKE2FS.EXE), named LX1, LX2 ... as EXT4 lists them.

   vmdos finds them (INT 2Fh AX=5658h, src/kdos_host.c: lx_api): partitions
   holding an ext2/3/4 file system, and empty Linux-typed ones (MBR 83h, GPT
   "Linux filesystem"), on any disk, the one with C: too. Nothing else on a
   disk can be read or written this way, and while one is in an EXT4 drive
   vmdos refuses writes to it: "EXT4 d: /U" first.

   A DJGPP File System Extension: open("LX2") (or lx2, /dev/lx2) gives a
   file descriptor whose read, write and fstat come here, so e2fsprogs' own
   unix_io (and its size probe, mke2fs's checks, blkid) work unchanged.
   llseek and lseek are wrapped (-Wl,--wrap): DJGPP's FSEXT hook for them
   returns an int, and these are 64-bit. fsync too (a FSEXT descriptor is a
   NUL handle to DOS), and open (binary); time and gettimeofday (below).
   Also pread and daemon, which DJGPP lacks, and main:
   with no arguments it lists the devices first. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <io.h>
#include <sys/stat.h>
#include <sys/fsext.h>
#include <dpmi.h>
#include <go32.h>
#include <sys/movedata.h>
#include <sys/time.h>
#include <time.h>

#define LX_API 0x5658
#define XFER_SECS 64                       /* 32 KiB at a time */

struct lxinfo {
    unsigned long long sectors;
    int fs, letter, rw, part;
    char label[17], disk[65];
};
struct lxfd {
    int n;                                 /* LXn */
    unsigned long long size, pos;          /* bytes */
    int wr;
};

static int dos_seg, dos_sel;               /* XFER_SECS sectors and the parameter block, under 640K */

static int lx_init(void)
{
    if (dos_seg) return 0;
    int sel, seg = __dpmi_allocate_dos_memory((XFER_SECS * 512 + 16 + 15) / 16, &sel);
    if (seg == -1) { errno = ENOMEM; return -1; }
    dos_seg = seg; dos_sel = sel;
    return 0;
}

static int lx_call(int bx, int cx, int with_block)
{
    __dpmi_regs r;
    memset(&r, 0, sizeof r);
    r.x.ax = LX_API; r.x.bx = (unsigned short)bx; r.x.cx = (unsigned short)cx;
    r.x.ds = (unsigned short)dos_seg; r.x.si = XFER_SECS * 512;           /* the block after the buffer */
    r.x.es = (unsigned short)dos_seg; r.x.di = 0;                         /* info: into the buffer */
    (void)with_block;
    __dpmi_int(0x2F, &r);
    return r.x.ax;
}

/* how many there are; -1: not under vmdos */
static int lx_scan(void)
{
    if (lx_init()) return -1;
    int n = lx_call(0, 0, 0);
    return n == LX_API || n > 64 ? -1 : n;
}

static int lx_info(int n, struct lxinfo *i)
{
    unsigned char b[96];
    if (lx_call(1, n, 0)) return -1;
    dosmemget(dos_seg * 16, sizeof b, b);
    i->sectors = *(unsigned long *)b | (unsigned long long)*(unsigned long *)(b + 4) << 32;
    i->fs = b[8]; i->letter = b[9]; i->rw = b[10]; i->part = b[11];
    memcpy(i->label, b + 12, 17); i->label[16] = 0;
    memcpy(i->disk, b + 32, 64); i->disk[64] = 0;
    return 0;
}

/* sectors of LXn to or from the DOS buffer; 0, or an errno */
static int lx_rw(int n, unsigned long long lba, int count, int write)
{
    unsigned char pb[16];
    *(unsigned short *)pb = (unsigned short)n;
    *(unsigned short *)(pb + 2) = (unsigned short)count;
    *(unsigned short *)(pb + 4) = 0;
    *(unsigned short *)(pb + 6) = (unsigned short)dos_seg;
    *(unsigned long *)(pb + 8) = (unsigned long)lba;
    *(unsigned long *)(pb + 12) = (unsigned long)(lba >> 32);
    dosmemput(pb, sizeof pb, dos_seg * 16 + XFER_SECS * 512);
    switch (lx_call(write ? 3 : 2, 0, 1)) {
    case 0: return 0;
    case 1: return ENODEV;
    case 2: return ENXIO;
    case 4: return EBUSY;
    default: return EIO;
    }
}

/* "LX2", "lx2", "/dev/lx2": 2; else 0 */
static int lx_name(const char *s)
{
    if (!strncmp(s, "/dev/", 5)) s += 5;
    if (tolower((unsigned char)s[0]) != 'l' || tolower((unsigned char)s[1]) != 'x' || !isdigit((unsigned char)s[2])) return 0;
    char *e;
    long n = strtol(s + 2, &e, 10);
    return *e || n < 1 || n > 64 ? 0 : (int)n;
}

static void size_text(char *b, size_t m, unsigned long long sectors)  /* m: 24 */
{
    unsigned long long mb = sectors / 2048;
    if (mb >= 10240) snprintf(b, m, "%llu GB", mb / 1024); else snprintf(b, m, "%llu MB", mb);
}

/* the list, as EXT4 shows it */
void lx_list(FILE *f)
{
    int n = lx_scan();
    if (n < 0) { fprintf(f, "Not under vmdos: no Linux file systems to reach.\n"); return; }
    if (!n) { fprintf(f, "No Linux file system or partition on vmdos's disks.\n"); return; }
    fprintf(f, "Name  Has    Size      Label             Disk\n");
    for (int k = 1; k <= n; k++) {
        struct lxinfo i;
        char sz[24], has[16], part[16];
        if (lx_info(k, &i)) continue;
        size_text(sz, sizeof sz, i.sectors);
        if (i.fs) snprintf(has, sizeof has, "ext%d", i.fs); else strcpy(has, "-");
        if (i.part) snprintf(part, sizeof part, ", part %d", i.part); else part[0] = 0;
        fprintf(f, "LX%-3d %-6s %-9s %-17s %s%s", k, has, sz, i.label, i.disk, part);
        if (i.letter) fprintf(f, " (in %c: %s)", i.letter, i.rw ? "rw" : "ro");
        fputc('\n', f);
    }
}

/* ---- the file descriptor ---- */
static unsigned char sec[512];

static int lx_handler(__FSEXT_Fnumber func, int *rv, va_list args);
static int ours(int fd) { return __FSEXT_get_function(fd) == lx_handler; }

static long long lx_read(struct lxfd *d, void *buf, unsigned long long count)
{
    unsigned char *p = buf;
    unsigned long long done = 0;
    if (d->pos >= d->size) return 0;
    if (count > d->size - d->pos) count = d->size - d->pos;
    while (done < count) {
        unsigned long long lba = d->pos / 512;
        unsigned off = (unsigned)(d->pos % 512), k;
        int e;
        if (!off && count - done >= 512) {
            unsigned long long secs = (count - done) / 512;
            if (secs > XFER_SECS) secs = XFER_SECS;
            if ((e = lx_rw(d->n, lba, (int)secs, 0))) { errno = e; return done ? (long long)done : -1; }
            k = (unsigned)secs * 512;
            dosmemget(dos_seg * 16, k, p + done);
        } else {
            if ((e = lx_rw(d->n, lba, 1, 0))) { errno = e; return done ? (long long)done : -1; }
            dosmemget(dos_seg * 16, 512, sec);
            k = 512 - off;
            if (k > count - done) k = (unsigned)(count - done);
            memcpy(p + done, sec + off, k);
        }
        done += k; d->pos += k;
    }
    return (long long)done;
}

static long long lx_write(struct lxfd *d, const void *buf, unsigned long long count)
{
    const unsigned char *p = buf;
    unsigned long long done = 0;
    if (d->pos >= d->size) { errno = ENOSPC; return -1; }
    if (count > d->size - d->pos) count = d->size - d->pos;
    while (done < count) {
        unsigned long long lba = d->pos / 512;
        unsigned off = (unsigned)(d->pos % 512), k;
        int e;
        if (!off && count - done >= 512) {
            unsigned long long secs = (count - done) / 512;
            if (secs > XFER_SECS) secs = XFER_SECS;
            k = (unsigned)secs * 512;
            dosmemput(p + done, k, dos_seg * 16);
            if ((e = lx_rw(d->n, lba, (int)secs, 1))) { errno = e; return done ? (long long)done : -1; }
        } else {                                                    /* part of a sector: read, change, write */
            if ((e = lx_rw(d->n, lba, 1, 0))) { errno = e; return done ? (long long)done : -1; }
            dosmemget(dos_seg * 16, 512, sec);
            k = 512 - off;
            if (k > count - done) k = (unsigned)(count - done);
            memcpy(sec + off, p + done, k);
            dosmemput(sec, 512, dos_seg * 16);
            if ((e = lx_rw(d->n, lba, 1, 1))) { errno = e; return done ? (long long)done : -1; }
        }
        done += k; d->pos += k;
    }
    return (long long)done;
}

static int lx_handler(__FSEXT_Fnumber func, int *rv, va_list args)
{
    int fd = va_arg(args, int);
    struct lxfd *d = __FSEXT_get_data(fd);
    switch (func) {
    case __FSEXT_read: {
        void *buf = va_arg(args, void *);
        size_t n = va_arg(args, size_t);
        long long r = lx_read(d, buf, n);
        *rv = (int)r;
        return 1; }
    case __FSEXT_write: {
        const void *buf = va_arg(args, const void *);
        size_t n = va_arg(args, size_t);
        if (!d->wr) { errno = EBADF; *rv = -1; return 1; }
        long long r = lx_write(d, buf, n);
        *rv = (int)r;
        return 1; }
    case __FSEXT_fstat: {
        struct stat *st = va_arg(args, struct stat *);
        memset(st, 0, sizeof *st);
        st->st_mode = S_IFBLK | 0660;
        st->st_size = d->size > 0x7FFFFFFFull ? 0x7FFFFFFF : (off_t)d->size;
        st->st_blksize = 4096;
        st->st_nlink = 1;
        st->st_dev = st->st_ino = 0x4C58 + d->n;
        *rv = 0;
        return 1; }
    case __FSEXT_close:
        free(d);
        __FSEXT_set_data(fd, 0);
        __FSEXT_set_function(fd, 0);
        *rv = _close(fd);
        return 1;
    case __FSEXT_ready:
        *rv = __FSEXT_ready_read | __FSEXT_ready_write;
        return 1;
    case __FSEXT_lseek: {                                           /* DJGPP's own calls (read does); */
        off_t off = va_arg(args, off_t);                            /* llseek and lseek are wrapped below */
        int whence = va_arg(args, int);
        long long base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (long long)d->pos : (long long)d->size;
        if (base + off < 0) { errno = EINVAL; *rv = -1; return 1; }
        d->pos = (unsigned long long)(base + off);
        *rv = d->pos > 0x7FFFFFFF ? 0x7FFFFFFF : (int)d->pos;
        return 1; }
    case __FSEXT_llseek:
    case __FSEXT_ioctl: case __FSEXT_fcntl: case __FSEXT_dup: case __FSEXT_dup2:
    default:
        errno = ENOSYS; *rv = -1;
        return 1;
    }
}

static int lx_open(__FSEXT_Fnumber func, int *rv, va_list args)
{
    if (func != __FSEXT_open) return 0;
    const char *path = va_arg(args, const char *);
    int flags = va_arg(args, int);
    int n = lx_name(path);
    if (!n) return 0;
    struct lxinfo i;
    int count = lx_scan();
    if (count < 0) { errno = ENODEV; *rv = -1; return 1; }
    if (n > count || lx_info(n, &i)) { errno = ENOENT; *rv = -1; return 1; }
    int wr = (flags & O_ACCMODE) != O_RDONLY;
    if (wr && i.letter) {
        fprintf(stderr, "LX%d is drive %c: now. Take it out first: EXT4 %c: /U\n", n, i.letter, i.letter);
        errno = EBUSY; *rv = -1; return 1;
    }
    if (i.letter && i.rw) {
        static int told;
        if (!told++) fprintf(stderr, "LX%d is in drive %c: read-write: what is read can change meanwhile.\n", n, i.letter);
    }
    int fd = __FSEXT_alloc_fd(lx_handler);
    if (fd < 0) { *rv = -1; return 1; }
    struct lxfd *d = calloc(1, sizeof *d);
    if (!d) { __FSEXT_set_function(fd, 0); _close(fd); errno = ENOMEM; *rv = -1; return 1; }
    d->n = n; d->size = i.sectors * 512; d->wr = wr;
    __FSEXT_set_data(fd, d);
    *rv = fd;
    return 1;
}

static void __attribute__((constructor)) lx_register(void) { __FSEXT_add_open_handler(lx_open); }

static long long lx_seek(int fd, long long off, int whence)
{
    struct lxfd *d = __FSEXT_get_data(fd);
    long long base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (long long)d->pos : whence == SEEK_END ? (long long)d->size : -1;
    if (base < 0 || base + off < 0) { errno = EINVAL; return -1; }
    d->pos = (unsigned long long)(base + off);
    return (long long)d->pos;
}

offset_t __real_llseek(int fd, offset_t off, int whence);
offset_t __wrap_llseek(int fd, offset_t off, int whence)
{
    return ours(fd) ? lx_seek(fd, off, whence) : __real_llseek(fd, off, whence);
}
off_t __real_lseek(int fd, off_t off, int whence);
off_t __wrap_lseek(int fd, off_t off, int whence)
{
    if (!ours(fd)) return __real_lseek(fd, off, whence);
    long long r = lx_seek(fd, off, whence);
    if (r > 0x7FFFFFFFLL) { errno = EOVERFLOW; return -1; }
    return (off_t)r;
}
/* binary: DJGPP sets a new handle's text mode after the FSEXT handler,
   and text mode would take CRs out of the sectors and stop at a ^Z */
int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    va_list a;
    va_start(a, flags);
    int mode = va_arg(a, int);
    va_end(a);
    if (lx_name(path)) flags = (flags & ~O_TEXT) | O_BINARY;
    return __real_open(path, flags, mode);
}
int __real_fsync(int fd);
int __wrap_fsync(int fd) { return ours(fd) ? 0 : __real_fsync(fd); }

/* time and gettimeofday from DOS's date and time, taken as UTC (as the
   shell's EXT4 drives take them; Linux keeps UTC). DJGPP's own were off by
   a different amount in every run under vmdos (hours to days: the
   superblock's times, "last write time is in the future"); these just ask
   DOS (INT 21h AH=2Ah, 2Ch) and count the days. */
static unsigned long long days_from_civil(int y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (unsigned long long)((long long)era * 146097 + (long long)doe - 719468);
}
static void dos_now(unsigned long *sec, unsigned long *usec)
{
    __dpmi_regs d, t;
    for (int tries = 0; tries < 3; tries++) {                       /* past midnight between the two: again */
        memset(&d, 0, sizeof d); d.h.ah = 0x2A; __dpmi_int(0x21, &d);
        memset(&t, 0, sizeof t); t.h.ah = 0x2C; __dpmi_int(0x21, &t);
        __dpmi_regs d2; memset(&d2, 0, sizeof d2); d2.h.ah = 0x2A; __dpmi_int(0x21, &d2);
        if (d2.x.cx == d.x.cx && d2.x.dx == d.x.dx) break;
    }
    unsigned long long days = days_from_civil(d.x.cx, d.h.dh, d.h.dl);
    *sec = (unsigned long)(days * 86400ull + t.h.ch * 3600u + t.h.cl * 60u + t.h.dh);
    if (usec) *usec = t.h.dl * 10000ul;
}
time_t __wrap_time(time_t *t)
{
    unsigned long s;
    dos_now(&s, 0);
    if (t) *t = (time_t)s;
    return (time_t)s;
}
int __wrap_gettimeofday(struct timeval *tv, struct timezone *tz)
{
    unsigned long s, u;
    dos_now(&s, &u);
    if (tv) { tv->tv_sec = (time_t)s; tv->tv_usec = (long)u; }
    if (tz) { tz->tz_minuteswest = 0; tz->tz_dsttime = 0; }
    return 0;
}

ssize_t pread(int fd, void *buf, size_t n, off_t off)
{
    offset_t was = llseek(fd, 0, SEEK_CUR);
    if (was < 0 || llseek(fd, off, SEEK_SET) < 0) return -1;
    ssize_t r = read(fd, buf, n);
    int e = errno;
    llseek(fd, was, SEEK_SET);
    errno = e;
    return r;
}
int daemon(int nochdir, int noclose) { (void)nochdir; (void)noclose; errno = ENOSYS; return -1; }

/* no arguments: the devices first, then the usage */
/* argv[0] as on Linux: "e2fsck", not C:/VMDOS/EXT4/E2FSCK.EXE (messages,
   usage, and mke2fs's mkfs.ext3-style names); RESIZE2F is resize2fs */
static char progname[16];
static void set_progname(char **argv)
{
    const char *b = argv[0], *s;
    if (!b) return;
    for (s = b; *s; s++) if (*s == '/' || *s == '\\' || *s == ':') b = s + 1;
    size_t n = 0;
    while (b[n] && n < sizeof progname - 1) { progname[n] = (char)tolower((unsigned char)b[n]); n++; }
    progname[n] = 0;
    if (n > 4 && !strcmp(progname + n - 4, ".exe")) progname[n - 4] = 0;
    if (!strcmp(progname, "resize2f")) strcpy(progname, "resize2fs");
    if (progname[0]) argv[0] = progname;
}

int __real_main(int argc, char **argv);
int __wrap_main(int argc, char **argv)
{
    set_progname(argv);
    if (argc < 2) {
        lx_list(stdout);
        printf("\n");
        fflush(stdout);
    }
    return __real_main(argc, argv);
}

/* scandir and alphasort, which DJGPP lacks (mke2fs -d) */
#include <dirent.h>
int alphasort(const struct dirent **a, const struct dirent **b) { return strcmp((*a)->d_name, (*b)->d_name); }
int scandir(const char *dir, struct dirent ***list, int (*sel)(const struct dirent *),
            int (*cmp)(const struct dirent **, const struct dirent **))
{
    DIR *d = opendir(dir);
    if (!d) return -1;
    struct dirent *e, **v = NULL;
    int n = 0, cap = 0;
    while ((e = readdir(d))) {
        if (sel && !sel(e)) continue;
        if (n == cap) {
            struct dirent **w = realloc(v, (size_t)(cap = cap ? cap * 2 : 32) * sizeof *v);
            if (!w) goto fail;
            v = w;
        }
        if (!(v[n] = malloc(sizeof *e))) goto fail;
        memcpy(v[n++], e, sizeof *e);
    }
    closedir(d);
    if (cmp && n) qsort(v, (size_t)n, sizeof *v, (int (*)(const void *, const void *))cmp);
    *list = v;
    return n;
fail:
    while (n) free(v[--n]);
    free(v);
    closedir(d);
    errno = ENOMEM;
    return -1;
}
