/* FATTEST.EXE: is what DOS writes what it reads back, with files open more
   than once, cut short, committed and written on, as Windows does it?
   FATTEST [rounds]. In a new directory, with a model of every file in memory.
   Check the disk's structure afterwards too (fsck.vfat on the image).
   Build: wcl -ml -ox -fe=FATTEST.EXE fattest.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dos.h>
#include <direct.h>
#include <malloc.h>

static int bad;
static unsigned open_(const char *n, int mode) { unsigned h; return _dos_open(n, mode, &h) ? 0xFFFF : h; }
static unsigned creat_(const char *n) { unsigned h; return _dos_creat(n, 0, &h) ? 0xFFFF : h; }
static unsigned wr(unsigned h, const void *p, unsigned n) { unsigned d = 0; _dos_write(h, p, n, &d); return d; }
static unsigned rd(unsigned h, void *p, unsigned n) { unsigned d = 0; _dos_read(h, p, n, &d); return d; }
static long seek_(unsigned h, long at, int how)
{
    union REGS r; r.h.ah = 0x42; r.h.al = how; r.x.bx = h; r.x.cx = (unsigned)(at >> 16); r.x.dx = (unsigned)at;
    intdos(&r, &r); return ((long)r.x.dx << 16) | r.x.ax;
}
static void commit(unsigned h) { union REGS r; r.h.ah = 0x68; r.x.bx = h; intdos(&r, &r); }
static void check(const char *what, int ok) { printf("%s %s\n", ok ? "ok  " : "BAD ", what); if (!ok) bad++; }

static char a[8192], b[8192];
#define NF 6
#define FMAX 40000u
static char *model[NF]; static unsigned len[NF];
static unsigned long seed = 1;
static unsigned rnd(unsigned n) { seed = seed * 1103515245UL + 12345; return (unsigned)((seed >> 16) & 0x7FFF) % n; }

int main(int argc, char **argv)
{
    unsigned h1, h2, i, n; int rounds = argc > 1 ? atoi(argv[1]) : 1500, r;
    mkdir("FT"); chdir("FT");

    memset(a, 'A', sizeof a); h1 = creat_("T1"); wr(h1, a, 3000); _dos_close(h1);
    h1 = open_("T1", 0); h2 = open_("T1", 2); wr(h2, "NEWDATA", 7); _dos_close(h2); _dos_close(h1);
    h1 = open_("T1", 0); rd(h1, b, 7); _dos_close(h1); check("a reader's close leaves the writer's data", !memcmp(b, "NEWDATA", 7));

    h1 = creat_("T2"); wr(h1, a, 100); _dos_close(h1);
    h1 = open_("T2", 2); h2 = open_("T2", 2);
    seek_(h1, 0, 2); wr(h1, "11111", 5); seek_(h2, 0, 2); wr(h2, "22222", 5); seek_(h1, 0, 0); wr(h1, "x", 1);
    _dos_close(h2); _dos_close(h1);
    h1 = open_("T2", 0); n = rd(h1, b, 200); _dos_close(h1);
    check("two writers append", n == 110 && !memcmp(b + 100, "1111122222", 10) && b[0] == 'x');

    memset(a, 'C', sizeof a); h1 = creat_("T3"); for (i = 0; i < 4; i++) wr(h1, a, 8192);
    seek_(h1, 0, 0); seek_(h1, 16384, 0); wr(h1, a, 0);
    h2 = creat_("T3B"); memset(b, 'D', sizeof b); for (i = 0; i < 4; i++) wr(h2, b, 8192);
    wr(h1, "after the cut", 13); _dos_close(h1); _dos_close(h2);
    h1 = open_("T3", 0); seek_(h1, 16384, 0); n = rd(h1, b, 100); _dos_close(h1);
    check("written on after a cut", n == 13 && !memcmp(b, "after the cut", 13));
    h1 = open_("T3B", 0); for (i = 0, n = 0; i < 4; i++) { unsigned k, d = rd(h1, b, 8192); for (k = 0; k < d; k++) n += b[k] != 'D'; } _dos_close(h1);
    check("  and the next file is whole", n == 0);

    memset(a, 'E', sizeof a); h1 = creat_("T4"); wr(h1, a, 2000); seek_(h1, 100, 0); commit(h1); wr(h1, "commit", 6); _dos_close(h1);
    h1 = open_("T4", 0); seek_(h1, 100, 0); rd(h1, b, 6); _dos_close(h1); check("written after a commit", !memcmp(b, "commit", 6));

    /* at random, against the model */
    for (i = 0; i < NF; i++) { char nm[8]; model[i] = _fmalloc(FMAX); _fmemset(model[i], 0, FMAX); sprintf(nm, "R%u", i); h1 = creat_(nm); _dos_close(h1); }
    {
        unsigned hd[NF][2]; unsigned k; int before = bad;
        memset(hd, 0xFF, sizeof hd);
        for (r = 0; r < rounds && bad < before + 5; r++) {
            unsigned f = rnd(NF), w = rnd(2), at, m; char nm[8]; sprintf(nm, "R%u", f);
            if (hd[f][w] == 0xFFFF) { hd[f][w] = open_(nm, 2); continue; }
            h1 = hd[f][w];
            switch (rnd(10)) {
            case 0: _dos_close(h1); hd[f][w] = 0xFFFF; break;
            case 1: commit(h1); break;
            case 2: at = rnd(len[f] + 1); seek_(h1, at, 0); wr(h1, a, 0); if (at < len[f]) { _fmemset(model[f] + at, 0, len[f] - at); len[f] = at; } break;
            case 3: case 4: case 5: case 6:
                at = rnd(3) ? rnd(len[f] + 1) : len[f]; m = 1 + rnd(rnd(4) ? 700 : 6000); if ((long)at + m > FMAX) break;
                for (k = 0; k < m; k++) a[k] = (char)rnd(256);
                seek_(h1, at, 0); if (rnd(6) == 0) commit(h1);
                if (wr(h1, a, m) != m) { printf("round %d: short write\n", r); bad++; }
                _fmemcpy(model[f] + at, a, m); if (at + m > len[f]) len[f] = at + m; break;
            default:
                at = rnd(len[f] + 1); m = 1 + rnd(3000); seek_(h1, at, 0); n = rd(h1, b, m); if (m > len[f] - at) m = len[f] - at;
                if (n != m || _fmemcmp(b, model[f] + at, m)) { printf("round %d: %s at %u: read %u of %u, or wrong\n", r, nm, at, n, m); bad++; }
            }
        }
        for (i = 0; i < NF; i++) for (k = 0; k < 2; k++) if (hd[i][k] != 0xFFFF) _dos_close(hd[i][k]);
        for (i = 0; i < NF; i++) {
            char nm[8]; unsigned at = 0, d; sprintf(nm, "R%u", i); h1 = open_(nm, 0);
            while ((d = rd(h1, b, 8192)) != 0) { if ((long)at + d > len[i] || _fmemcmp(b, model[i] + at, d)) { printf("%s wrong at %u\n", nm, at); bad++; break; } at += d; }
            if (at != len[i]) { printf("%s: %u bytes, not %u\n", nm, at, len[i]); bad++; }
            _dos_close(h1);
        }
        check("at random", bad == before);
    }
    chdir("..");
    printf(bad ? "FATTEST: %d BAD\n" : "FATTEST ALL OK\n", bad);
    return bad != 0;
}
