/* Host test of src/xf9p.c: 9P requests as fs9p.cpp makes them, random ones, on
   an image file, against a model of what the files should be. See run.sh. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <fcntl.h>
#include <unistd.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
#define kprintf(...) fprintf(stderr, __VA_ARGS__)
#define tick_poll() ((void)0)
#define phys_try_alloc(n) malloc(n)
#define phys_release(p, n) free(p)
static int img; static u64 secs; static long writes, fail_at = -1;
int kh_lx_scan(void) { return 0; }
int kh_xf_get(int i, int *dev, int *num, u64 *st, u64 *sz, char *d, int n) { if (i) return -1; *dev = 0; *num = 1; *st = 0; *sz = secs; snprintf(d, n, "test"); return 0; }
u32 kh_lx_gen(int d) { return 0; }
void kh_lx_mounted(int d, u64 s, u64 z, int l, int rw) {}
int kh_lx_in_drive(int d, u64 s) { return 0; }
void kh_rtc(int *y, int *mo, int *d, int *h, int *mi, int *s) { *y = 2026; *mo = 12; *d = 22; *h = 0; *mi = 30; *s = 11; }
int kh_lx_rw(int d, u32 g, u64 lba, u32 n, void *b, int wr)
{
    if (wr && fail_at >= 0 && writes++ >= fail_at) _exit(0);   /* the power has gone: nothing more arrives */
    return (wr ? pwrite(img, b, n * 512, lba * 512) : pread(img, b, n * 512, lba * 512)) != (ssize_t)(n * 512);
}
#define KERNEL_H
#include "xf9p_body.h"

static u8 T[200000], R_[200000]; static u32 tn; static int H;
static void w8_(u8 x) { T[tn++] = x; } static void w16_(u16 x) { p16(T + tn, x); tn += 2; } static void w32_(u32 x) { p32(T + tn, x); tn += 4; } static void w64_(u64 x) { p64(T + tn, x); tn += 8; }
static void wst(const char *s) { w16_(strlen(s)); memcpy(T + tn, s, strlen(s)); tn += strlen(s); }
static void beg(int t) { tn = 4; w8_(t); w16_(1); }
static int call(void) { p32(T, tn); xf9p_serve(H, T, R_, 140000); return R_[4] == Rlerror ? -(int)g32(R_ + 7) : 0; }
static int walk(u32 fid, const char *p) { char b[600]; int n = 0; u32 at; beg(Twalk); w32_(1); w32_(fid); at = tn; w16_(0); strcpy(b, p); for (char *s = strtok(b, "/"); s; s = strtok(0, "/")) { wst(s); n++; } p16(T + at, n); int e = call(); return e ? e : g16(R_ + 7) == n ? 0 : -E_NOENT; }
static void clunk(u32 f) { beg(Tclunk); w32_(f); int e = call(); if (e) { printf("clunk %d\n", e); exit(1); } }
#define DIE(...) do { fprintf(stderr, "FAIL line %d: ", __LINE__); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); exit(1); } while (0)

struct mf { char p[300]; bool dir; u8 *b; u32 n; } M[400]; static int nm;
static int mfind(const char *p) { for (int i = 0; i < nm; i++) if (!strcasecmp(M[i].p, p)) return i; return -1; }
static int parent(const char *p, char *d) { strcpy(d, p); char *s = strrchr(d, '/'); if (s) *s = 0; else *d = 0; return 0; }
static const char *leaf(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }
static void newname(char *o)
{
    static const char *w[] = { "readme.txt", "GAME", "A long name with spaces in it.dat", "x", "na\x8bve caf\x82.TXT", "{U+4F60}{U+597D}.doc", "thirty-one characters long.name", "fifteen_letters", "sixteen_letters_" };
    int d = rand() % 3 && nm ? rand() % nm : -1; char l[120];
    sprintf(l, "%s%d", w[rand() % 9], rand() % 40);
    if (d >= 0 && M[d].dir && strlen(M[d].p) < 100) sprintf(o, "%s/%s", M[d].p, l); else strcpy(o, l);
}
static void check_file(int i)
{
    u32 got = 0; u64 z;
    if (walk(5, M[i].p)) DIE("lost %s", M[i].p);
    beg(Tgetattr); w32_(5); w64_(0x7FF); if (call()) DIE("getattr"); z = g64(R_ + 7 + 8 + 13 + 12 + 16);
    if (!M[i].dir && z != M[i].n) DIE("%s: size %u, not %u", M[i].p, (u32)z, M[i].n);
    beg(Tlopen); w32_(5); w32_(0); if (call()) DIE("open");
    while (!M[i].dir) { beg(Tread); w32_(5); w64_(got); w32_(1 + rand() % 100000); if (call()) DIE("read"); u32 k = g32(R_ + 7); if (!k) break; if (got + k > M[i].n || memcmp(R_ + 11, M[i].b + got, k)) DIE("%s: wrong bytes at %u", M[i].p, got); got += k; }
    if (!M[i].dir && got != M[i].n) DIE("%s: read %u of %u", M[i].p, got, M[i].n);
    if (M[i].dir) {                                 /* the listing: each once */
        int cnt = 0, want = 0; u64 off = 0; char d[300];
        for (int k = 0; k < nm; k++) { parent(M[k].p, d); want += !strcasecmp(d, M[i].p); }
        for (;;) { beg(Treaddir); w32_(5); w64_(off); w32_(200 + rand() % 3000); if (call()) DIE("readdir"); u32 k = g32(R_ + 7), a = 11; if (!k) break; while (a < 11 + k) { off = g64(R_ + a + 13); u32 l = g16(R_ + a + 22); char q[600]; snprintf(q, sizeof q, "%s/%.*s", M[i].p, (int)l, R_ + a + 24); if (mfind(q) < 0) DIE("listed: %s", q); a += 24 + l; cnt++; } }
        if (cnt != want) DIE("%s: %d entries, not %d", M[i].p, cnt, want);
    }
    clunk(5);
}
static void check_all(void) { for (int i = 0; i < nm; i++) check_file(i); }
static void attach(void) { int rw; char nmb[60]; H = xf9p_open(1, 1, 'X', &rw, nmb, 60); if (H < 0) DIE("open: %d", H); beg(Tversion); w32_(135168); wst("9P2000.L"); call(); beg(Tattach); w32_(1); w32_(~0u); wst(""); wst(""); w32_(0); if (call()) DIE("attach"); }

int main(int c, char **v)
{
    int full = 0, crash = c > 3; char p[300], q[300], d[300];
    img = open(v[1], O_RDWR); secs = lseek(img, 0, SEEK_END) / 512; srand(atoi(v[2])); if (crash) fail_at = atoi(v[3]);
    attach();
    if (crash) { nm = 0; }
    for (int s = 0; s < (crash ? 300 : 4000); s++) {
        int i = nm ? rand() % nm : -1, e, op = rand() % 100;
        if (op < 22 && nm < 390) {                  /* create, write some */
            newname(p); if (mfind(p) >= 0) continue; parent(p, d);
            if (walk(2, d)) DIE("walk %s", d);
            beg(Tlcreate); w32_(2); wst(leaf(p)); w32_(0x242); w32_(0644); w32_(0); e = call();
            if (e == -E_NOSPC) { full++; clunk(2); continue; } if (e) DIE("create %s: %d", p, e);
            clunk(2); strcpy(M[nm].p, p); M[nm].dir = 0; M[nm].b = 0; M[nm++].n = 0;
        } else if (op < 32 && nm < 390) {
            newname(p); if (mfind(p) >= 0) continue; parent(p, d); if (walk(2, d)) DIE("walk");
            beg(Tmkdir); w32_(2); wst(leaf(p)); w32_(0755); w32_(0); e = call(); clunk(2);
            if (e == -E_NOSPC) { full++; continue; } if (e) DIE("mkdir %s: %d", p, e);
            strcpy(M[nm].p, p); M[nm].dir = 1; M[nm].b = 0; M[nm++].n = 0;
        } else if (op < 70 && i >= 0 && !M[i].dir) {    /* write: at the end, inside, past the end */
            if (walk(2, M[i].p)) DIE("walk"); beg(Tlopen); w32_(2); w32_(2); if (call()) DIE("open rw");
            for (int k = rand() % 4; k >= 0; k--) {
                u32 off = rand() % 3 ? M[i].n : rand() % (M[i].n + 20000), n = rand() % 4 ? rand() % 9000 : rand() % 130000, w;
                beg(Twrite); w32_(2); w64_(off); w32_(n); for (u32 z = 0; z < n; z++) T[tn + z] = (u8)rand(); tn += n; u8 *data = malloc(n + 1); memcpy(data, T + tn - n, n);
                e = call(); if (e == -E_NOSPC) { full++; free(data); break; } if (e) DIE("write: %d", e); w = g32(R_ + 7);
                if (off + w > M[i].n) { M[i].b = realloc(M[i].b, off + w); if (off > M[i].n) memset(M[i].b + M[i].n, 0, off - M[i].n); M[i].n = off + w; }
                memcpy(M[i].b + off, data, w); free(data);
            }
            clunk(2);
        } else if (op < 78 && i >= 0 && !M[i].dir) {    /* another length */
            u32 z = rand() % (M[i].n * 2 + 3000); if (walk(2, M[i].p)) DIE("walk");
            beg(Tsetattr); w32_(2); w32_(SA_SIZE); w32_(0); w32_(0); w32_(0); w64_(z); w64_(0); w64_(0); w64_(0); w64_(0); e = call(); clunk(2);
            if (e == -E_NOSPC) { full++; continue; } if (e) DIE("setattr %d", e);
            M[i].b = realloc(M[i].b, z + 1); if (z > M[i].n) memset(M[i].b + M[i].n, 0, z - M[i].n); M[i].n = z;
        } else if (op < 88 && i >= 0) {             /* delete */
            int kids = 0; size_t l = strlen(M[i].p); for (int k = 0; k < nm; k++) kids += !strncasecmp(M[k].p, M[i].p, l) && M[k].p[l] == '/';
            parent(M[i].p, d); if (walk(2, d)) DIE("walk"); beg(Tunlinkat); w32_(2); wst(leaf(M[i].p)); w32_(M[i].dir ? 0x200 : 0); e = call(); clunk(2);
            if (kids ? e != -E_NOTEMPTY : e != 0) DIE("unlink %s: %d, %d in it", M[i].p, e, kids); if (kids) continue;
            free(M[i].b); M[i] = M[--nm];
        } else if (op < 96 && i >= 0) {             /* rename, perhaps to another directory */
            size_t l = strlen(M[i].p); newname(p); strcpy(q, M[i].p);
            int inself = !strncasecmp(p, q, l) && p[l] == '/', there = mfind(p); parent(q, d); if (walk(2, d)) DIE("walk"); parent(p, d); if (walk(3, d)) DIE("walk");
            beg(Trenameat); w32_(2); wst(leaf(q)); w32_(3); wst(leaf(p)); e = call(); clunk(2); clunk(3);
            if (e == -E_NOSPC) { full++; continue; }
            if (inself ? e != -E_INVAL : there >= 0 && there != i ? e != -E_EXIST : e != 0) DIE("rename %s to %s: %d", q, p, e); if (e) continue;
            for (int k = 0; k < nm; k++) if (!strncasecmp(M[k].p, q, l) && (!M[k].p[l] || M[k].p[l] == '/')) { char t[600]; snprintf(t, sizeof t, "%s%s", p, M[k].p + l); if (strlen(t) > 290) DIE("deep"); strcpy(M[k].p, t); }
        } else if (i >= 0) check_file(i);
        if (!crash && s % 500 == 499) { check_all(); xf9p_close(H); attach(); check_all(); }
    }
    xf9p_close(H);
    if (crash) return 0;
    fprintf(stderr, "  %d files and folders left, the disk full %d times\n", nm, full);
    for (int i = 0; i < nm; i++) if (!M[i].dir && !strpbrk(M[i].p, "{\x8b\x82")) {
        char cmd[] = "md5sum > /tmp/xf.sum"; FILE *f = popen(cmd, "w"); if (M[i].n) fwrite(M[i].b, 1, M[i].n, f); pclose(f); char sum[40]; f = fopen("/tmp/xf.sum", "r"); fscanf(f, "%32s", sum); fclose(f); printf("%s %u %s\n", sum, M[i].n, M[i].p);
    }
    return 0;
}
