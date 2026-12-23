/*
   VMDESK: vmdos's desktop: a mouse-driven way to start games and programs.

     DESK            (DESK.BAT, which runs this in a loop)

   A desktop with icons, a taskbar with a Start menu, windows to drag about,
   menus and right clicks. Nothing of it stays in memory while a game runs:
   VMDESK writes DESKRUN.BAT with what to start and ends; DESK.BAT calls it,
   then comes back here. The games and settings are in DESK.INI beside it.

   Every picture is drawn whole into memory, the controls handled as they
   are drawn (their state is in the mouse and `held`); only the pixels that
   changed go to the screen, a VESA 256-color linear framebuffer.

   Built with Open Watcom, 32-bit, on DOS/32A (make desk). The art is made by
   tools/mkdesk.py. GPL-2.0-or-later, as vmdos.
*/
#include <conio.h>
#include <ctype.h>
#include <direct.h>
#include <dos.h>
#include <i86.h>
#include <io.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "art.h"

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned long u32;

enum { BLACK, WHITE, FACE, SHADOW, DARK, LIGHT, NAVY, SKY, TEAL, CREAM, RED, YELLOW, GREEN, BLUE, SILVER, PALE };
#define T_ON   16                               /* title bar shades */
#define T_OFF  32
#define DESK0  198                              /* the desktop's 32 shades */
#define CLEAR  255
#define TASKH  28
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define MAX(a,b) ((a) > (b) ? (a) : (b))

/* ------------------------------------------------------------- the screen */
static int SW = 800, SH = 600, pitch;
static u8 *lfb, *scr, *shown;                   /* the card's; the picture; what the card has */
static int cx0, cy0, cx1, cy1;                  /* clipping */

static struct { u32 edi, esi, ebp, res, ebx, edx, ecx, eax; u16 fl, es, ds, fs, gs, ip, cs, sp, ss; } rm;
static u16 lowseg;                              /* 4 KB below 1 MB, for real-mode calls */
#define LOW ((u8 *)((u32)lowseg << 4))
static void rmint(int n)
{
    union REGS r; struct SREGS s;
    segread(&s); s.es = FP_SEG(&rm);
    r.x.eax = 0x300; r.x.ebx = n; r.x.ecx = 0; r.x.edi = FP_OFF(&rm);
    int386x(0x31, &r, &r, &s);
}
static int vesa_mode(int m)                     /* 0: set */
{
    union REGS r;
    u32 phys, size;
    memset(&rm, 0, sizeof rm);
    rm.eax = 0x4F01; rm.ecx = m; rm.es = lowseg;
    rmint(0x10);
    if ((rm.eax & 0xFFFF) != 0x4F || !(LOW[0] & 1) || !(LOW[0] & 0x80) || LOW[0x19] != 8) return -1;
    pitch = *(u16 *)(LOW + 0x10); SW = *(u16 *)(LOW + 0x12); SH = *(u16 *)(LOW + 0x14); phys = *(u32 *)(LOW + 0x28);
    size = (u32)pitch * SH;
    r.x.eax = 0x800; r.x.ebx = phys >> 16; r.x.ecx = phys & 0xFFFF; r.x.esi = size >> 16; r.x.edi = size & 0xFFFF;
    int386(0x31, &r, &r);
    if (r.x.cflag) return -1;
    if (lfb) { union REGS q; q.x.eax = 0x801; q.x.ebx = (u32)lfb >> 16; q.x.ecx = (u32)lfb & 0xFFFF; int386(0x31, &q, &q); }
    lfb = (u8 *)((r.x.ebx & 0xFFFF) << 16 | (r.x.ecx & 0xFFFF));
    memset(&rm, 0, sizeof rm);
    rm.eax = 0x4F02; rm.ebx = 0x4000 | m;
    rmint(0x10);
    return (rm.eax & 0xFFFF) == 0x4F ? 0 : -1;
}
/* ---- long file names: INT 21h AX=71xxh (DOSLFN on FAT drives, vmdos on VMDOSNET's). Paths are kept in
   their short form, which every program takes; the long one is what is shown and typed. */
#define L_A 1024                                /* a path, another, a find's record, in LOW */
#define L_B 1400
#define L_D 2048
static int lfn(u32 ax, u32 bx, u32 cx, const char *a, const char *b, u32 si, u32 di)       /* 0: done */
{
    memset(&rm, 0, sizeof rm);
    if (strlen(a) > 260 || (b && strlen(b) > 260)) return -1;
    strcpy((char *)LOW + L_A, a);
    if (b) strcpy((char *)LOW + L_B, b);
    rm.eax = ax; rm.ebx = bx; rm.ecx = cx; rm.edx = L_A; rm.esi = si; rm.edi = di; rm.ds = rm.es = lowseg; rm.fl = 0x201;
    rmint(0x21);
    return (rm.fl & 1) || (rm.eax & 0xFFFF) == 0x7100 ? -1 : 0;
}
static int to_short(const char *p, char *o)     /* o: 80 bytes. 0: it is there, and this is its short path */
{
    const char *q = (char *)LOW + L_D;
    LOW[L_D] = 0;
    if (!lfn(0x7160, 0, 1, p, 0, L_A, L_D) && q[0] && q[1] == ':' && strlen(q) < 80) strcpy(o, q);
    else if (strlen(p) < 80) { strcpy(o, p); strupr(o); } else return -1;
    return access(o, 0);
}
static void to_long(const char *p, char *o, int n)
{
    const char *q = (char *)LOW + L_D;
    LOW[L_D] = 0;
    if (p[0] && p[1] == ':' && p[2] && !lfn(0x7160, 0, 2, p, 0, L_A, L_D) && q[0] && q[1] == ':') p = q;
    strncpy(o, p, n - 1); o[n - 1] = 0;
}
static void dac(int i, int r, int g, int b) { outp(0x3C8, i); outp(0x3C9, r >> 2); outp(0x3C9, g >> 2); outp(0x3C9, b >> 2); }

static void clip(int x, int y, int w, int h) { cx0 = MAX(x, 0); cy0 = MAX(y, 0); cx1 = MIN(x + w, SW); cy1 = MIN(y + h, SH); }
static void fill(int x, int y, int w, int h, int c)
{
    int x1 = MIN(x + w, cx1), y1 = MIN(y + h, cy1);
    x = MAX(x, cx0); y = MAX(y, cy0);
    if (x1 > x) for (; y < y1; y++) memset(scr + y * SW + x, c, x1 - x);
}
static void dot(int x, int y, int c) { if (x >= cx0 && x < cx1 && y >= cy0 && y < cy1) scr[y * SW + x] = (u8)c; }
static void frame(int x, int y, int w, int h, int tl, int br) { fill(x, y, w, 1, tl); fill(x, y, 1, h, tl); fill(x, y + h - 1, w, 1, br); fill(x + w - 1, y, 1, h, br); }
static void raised(int x, int y, int w, int h) { fill(x, y, w, h, FACE); frame(x, y, w, h, WHITE, BLACK); frame(x + 1, y + 1, w - 2, h - 2, LIGHT, SHADOW); }
static void pressed(int x, int y, int w, int h) { fill(x, y, w, h, FACE); frame(x, y, w, h, BLACK, WHITE); frame(x + 1, y + 1, w - 2, h - 2, SHADOW, LIGHT); }
static void sunken(int x, int y, int w, int h, int c) { fill(x, y, w, h, c); frame(x, y, w, h, SHADOW, WHITE); frame(x + 1, y + 1, w - 2, h - 2, DARK, LIGHT); }
static void dither(int x, int y, int w, int h, int a, int b) { int i, j; for (j = y; j < y + h; j++) for (i = x; i < x + w; i++) dot(i, j, (i + j) & 1 ? a : b); }

static int bold;
static int glyph(int c) { return c < 32 ? '?' - 32 : c - 32; }
static int textw(const char *s) { int w = 0; for (; *s; s++) w += (bold ? bold_w : reg_w)[glyph((u8)*s)]; return w; }
static int text(int x, int y, const char *s, int c)         /* y: the top of a 14-pixel line */
{
    for (; *s; s++) {
        int g = glyph((u8)*s), r, k;
        const u16 *p = bold ? bold_g[g] : reg_g[g];
        if (x < cx1 && x + 16 > cx0) for (r = 0; r < 14; r++) for (k = 0; k < 16; k++) if (p[r] & (0x8000 >> k)) dot(x + k, y + r, c);
        x += (bold ? bold_w : reg_w)[g];
    }
    return x;
}
static void gray(int x, int y, const char *s) { text(x + 1, y + 1, s, WHITE); text(x, y, s, SHADOW); }
static void textf(int x, int y, int w, const char *s, int c)  /* cut to w with dots */
{
    char b[130]; int n = MIN((int)strlen(s), 120);
    memcpy(b, s, n); b[n] = 0;
    if (textw(b) > w) { while (n > 0 && (strcpy(b + n, "..."), textw(b) > w)) n--; }
    text(x, y, b, c);
}
static void icon(int x, int y, int i, int big, int sel)
{
    int n = big ? 32 : 16, a, b;
    const u8 *p = big ? icon32[i] : icon16[i];
    for (b = 0; b < n; b++) for (a = 0; a < n; a++) { int c = *p++; if (c != CLEAR) dot(x + a, y + b, sel && ((a + b) & 1) ? NAVY : c); }
}

/* ----------------------------------------------------- mouse, keys, time */
static int mx, my, down, press, rpress, release, dbl, wheel, key;
static int held;                                /* the control the button went down on */
static int dirty = 1, quit;
static const char *cur_art[19] = {
    "X", "XX", "X.X", "X..X", "X...X", "X....X", "X.....X", "X......X", "X.......X", "X........X", "X.....XXXXX",
    "X..X..X", "X.XX..X", "XX  X..X", "X   X..X", "     X..X", "     X..X", "      XX", "" };
static u32 ticks(void) { return *(volatile u32 *)0x46C; }

static void present(int x, int y, int w, int h)     /* the picture with the pointer on it, where the card's differs */
{
    static u8 row[2048];
    int x1 = MIN(x + w, SW), y1 = MIN(y + h, SH);
    x = MAX(x, 0); y = MAX(y, 0);
    if (x1 <= x) return;
    for (; y < y1; y++) {
        u8 *s = scr + y * SW, *o = shown + y * SW;
        if (y >= my && y < my + 18) {
            const char *p = cur_art[y - my]; int i;
            memcpy(row, s, SW);
            for (i = 0; p[i]; i++) if (p[i] != ' ' && mx + i < SW) row[mx + i] = p[i] == 'X' ? BLACK : WHITE;
            s = row;
        }
        if (memcmp(s + x, o + x, x1 - x)) { memcpy(o + x, s + x, x1 - x); memcpy(lfb + y * pitch + x, s + x, x1 - x); }
    }
}
static void mouse_init(void)
{
    union REGS r;
    r.x.eax = 0; int386(0x33, &r, &r);
    mx = SW / 2; my = SH / 2;
    r.x.eax = 0x11; int386(0x33, &r, &r);           /* CuteMouse: the wheel on */
    r.x.eax = 0x0B; int386(0x33, &r, &r);
}
/* 1: something to look at */
static int input(void)
{
    static int was; static u32 last; static int lx, ly;
    union REGS r; int b, ox = mx, oy = my, ev = 0;
    press = rpress = release = dbl = wheel = key = 0;
    r.x.eax = 0x0B; int386(0x33, &r, &r);           /* motion: the same whatever screen the driver thinks it is on */
    mx += (short)r.w.cx; my += (short)r.w.dx;
    r.x.eax = 0x5656; r.x.ebx = 2; int386(0x2F, &r, &r);            /* a virtual machine's pointer: just where it is */
    if (r.w.bx == 0x564D && r.w.ax == 1) { mx = (u32)r.w.cx * SW >> 15; my = (u32)r.w.dx * SH >> 15; }
    mx = MAX(0, MIN(mx, SW - 1)); my = MAX(0, MIN(my, SH - 1));
    r.x.eax = 3; int386(0x33, &r, &r);
    b = r.w.bx & 3; wheel = (signed char)r.h.bh;
    if ((b & 1) && !(was & 1)) {
        press = ev = 1;
        if (ticks() - last < 9 && abs(mx - lx) < 5 && abs(my - ly) < 5) { dbl = 1; last = 0; } else last = ticks();
        lx = mx; ly = my;
    }
    if (!(b & 1) && (was & 1)) release = ev = 1;
    if ((b & 2) && !(was & 2)) rpress = ev = 1;
    down = b & 1; was = b;
    if (wheel) ev = 1;
    if (kbhit()) {
        r.h.ah = 0x10; int386(0x16, &r, &r);
        key = r.w.ax; ev = 1;
        if ((key & 0xFF) == 0xE0 || !(key & 0xFF)) key &= 0xFF00;
        else if ((key & 0xFF) >= 32 && (key & 0xFF) < 127) key &= 0xFF;
    }
    if (mx != ox || my != oy) { ev = 2; present(ox, oy, 12, 18); present(mx, my, 12, 18); }
    return ev;
}
#define K_UP 0x4800
#define K_DOWN 0x5000
#define K_LEFT 0x4B00
#define K_RIGHT 0x4D00
#define K_HOME 0x4700
#define K_END 0x4F00
#define K_PGUP 0x4900
#define K_PGDN 0x5100
#define K_DEL 0x5300
#define K_ENTER 0x1C0D
#define K_ESC 0x011B
#define K_BS 0x0E08
#define K_TAB 0x0F09
#define K_F2 0x3C00
#define K_F4 0x3E00
#define K_ALTD 0x2000
#define K_CTRLL 0x260C
#define K_F5 0x3F00
#define K_F10 0x4400
#define K_AF4 0x6B00

/* -------------------------------------------------- the games, settings */
#define MAXG 200
struct game { char name[40], path[80], args[64], cd[80]; int speed, sb16, pause, icon; };
static struct game G[MAXG]; static int nG;
static int set_color, set_paper = 1, set_24 = 1, set_list, set_res, new_res;     /* set_res: 0 to suit the screen, 1 640x480, 2 800x600, 3 1024x768 */
static char dir[80];                            /* where this program is, with its last backslash */
static char status[90];

static void trim(char *s) { int n = strlen(s); while (n && (u8)s[n - 1] <= ' ') s[--n] = 0; }
static void cpy(char *d, const char *s, int n) { strncpy(d, s, n - 1); d[n - 1] = 0; }
static const char *base(const char *p) { const char *b = p; for (; *p; p++) if (*p == '\\' || *p == ':' || *p == '/') b = p + 1; return b; }
static const char *ext(const char *p) { const char *e = strrchr(base(p), '.'); return e ? e + 1 : ""; }
static int is_ext(const char *p, const char *list) { const char *e = ext(p); int n = strlen(e); for (; n && *list; list += strlen(list) + 1) if (!stricmp(e, list)) return 1; return 0; }
static int runs(const char *p) { return is_ext(p, "EXE\0COM\0BAT\0"); }
static int exists(const char *p) { return access(p, 0) == 0; }

/* The monitor's real resolution, where one of vmdos's video drivers can set
   it (INT 2Fh AX=5656h, BL=5, 6: video.c) */
#define MAXMON 20
static struct { int w, h, hz, own; char t[28]; } mon[MAXMON + 1]; static int nmon, mon_now = -1;
static int mon_w, mon_h, mon_hz;                /* DESK.INI's; 0: as it is */
static int set_match;                           /* the monitor in each game's own mode (BL=7; video.c: video_match_tick) */
static void match(void) { union REGS r; memset(&r, 0, sizeof r); r.x.eax = 0x5656; r.x.ebx = 7; r.x.ecx = set_match; int386(0x2F, &r, &r); }
static int new_mon = -1, mon_back = -1;         /* one to set; the one before it, till it's kept */
static u32 keep_t;                              /* when it was set */
static void mon_list(void)
{
    union REGS r; int i, n = 1;
    nmon = 0; mon_now = -1;
    for (i = 0; i < n && nmon < MAXMON; i++) {
        memset(&r, 0, sizeof r); r.x.eax = 0x5656; r.x.ebx = 5; r.x.esi = i; int386(0x2F, &r, &r);
        if (r.w.bx != 0x564D) return;
        if (!(n = r.w.ax) || i >= n) return;
        mon[nmon].w = r.w.cx; mon[nmon].h = r.w.dx; mon[nmon].hz = r.w.di; mon[nmon].own = r.w.si >> 1 & 1;
        if (r.w.si & 1) mon_now = nmon;
        sprintf(mon[nmon].t, "%d x %d, %d Hz%s", r.w.cx, r.w.dx, r.w.di, r.w.si & 2 ? " (its own)" : "");
        nmon++;
        memset(&mon[nmon], 0, sizeof mon[0]); strcpy(mon[nmon].t, "as the firmware set it");       /* after the last: 0, 0, 0 */
    }
}
static int mon_set(int i)                       /* 0: done */
{
    union REGS r;
    memset(&r, 0, sizeof r); r.x.eax = 0x5656; r.x.ebx = 6; r.x.ecx = mon[i].w; r.x.edx = mon[i].h; r.x.edi = mon[i].hz;
    int386(0x2F, &r, &r);
    return !(r.w.bx == 0x564D && r.w.ax == 1);
}

static void load(void)
{
    char p[96], l[200], *v; FILE *f; struct game *g = 0;
    sprintf(p, "%sDESK.INI", dir);
    if (!(f = fopen(p, "r"))) return;
    while (fgets(l, sizeof l, f)) {
        trim(l);
        if (!stricmp(l, "[game]")) { g = nG < MAXG ? &G[nG++] : 0; if (g) { memset(g, 0, sizeof *g); g->speed = 100; g->icon = I_GAMES; } continue; }
        if (!(v = strchr(l, '='))) continue;
        *v++ = 0;
        if (nG && !g) continue;
        if (!g) {
            if (!stricmp(l, "color")) set_color = atoi(v); else if (!stricmp(l, "paper")) set_paper = atoi(v);
            else if (!stricmp(l, "clock24")) set_24 = atoi(v); else if (!stricmp(l, "list")) set_list = atoi(v);
            else if (!stricmp(l, "screen")) set_res = MAX(0, MIN(atoi(v), 3));
            else if (!stricmp(l, "match")) set_match = atoi(v);
            else if (!stricmp(l, "monitor") && sscanf(v, "%dx%d@%d", &mon_w, &mon_h, &mon_hz) != 3) mon_w = 0;
        } else if (!stricmp(l, "name")) cpy(g->name, v, sizeof g->name);
        else if (!stricmp(l, "path")) cpy(g->path, v, sizeof g->path);
        else if (!stricmp(l, "args")) cpy(g->args, v, sizeof g->args);
        else if (!stricmp(l, "cd")) cpy(g->cd, v, sizeof g->cd);
        else if (!stricmp(l, "speed")) g->speed = MAX(1, MIN(atoi(v), 100));
        else if (!stricmp(l, "sb16")) g->sb16 = atoi(v); else if (!stricmp(l, "pause")) g->pause = atoi(v);
        else if (!stricmp(l, "icon")) g->icon = MAX(0, MIN(atoi(v), NICONS - 1));
    }
    fclose(f);
}
static int save(void)
{
    char p[96]; FILE *f; int i, e;
    sprintf(p, "%sDESK.INI", dir);
    if (!(f = fopen(p, "w"))) return -1;
    fprintf(f, "color=%d\npaper=%d\nclock24=%d\nlist=%d\nscreen=%d\n", set_color, set_paper, set_24, set_list, set_res);
    if (set_match) fputs("match=1\n", f);
    if (mon_w) fprintf(f, "monitor=%dx%d@%d\n", mon_w, mon_h, mon_hz);
    for (i = 0; i < nG; i++)
        fprintf(f, "\n[game]\nname=%s\npath=%s\nargs=%s\ncd=%s\nspeed=%d\nsb16=%d\npause=%d\nicon=%d\n", G[i].name, G[i].path, G[i].args, G[i].cd, G[i].speed, G[i].sb16, G[i].pause, G[i].icon);
    e = ferror(f);
    return fclose(f) || e ? -1 : 0;
}

/* ---- games it knows by their program's name */
static const struct { const char *exe, *name; int icon; } known[] = {
    { "DOOM", "DOOM", I_SKULL }, { "DOOM2", "DOOM II", I_SKULL }, { "HERETIC", "Heretic", I_WIZARD }, { "HEXEN", "Hexen", I_WIZARD }, { "STRIFE1", "Strife", I_SKULL },
    { "QUAKE", "Quake", I_SKULL }, { "WOLF3D", "Wolfenstein 3D", I_SKULL }, { "SPEAR", "Spear of Destiny", I_SWORD }, { "DUKE3D", "Duke Nukem 3D", I_SKULL }, { "BLOOD", "Blood", I_SKULL },
    { "SW", "Shadow Warrior", I_SWORD }, { "ROTT", "Rise of the Triad", I_SKULL }, { "DESCENT", "Descent", I_ROCKET }, { "DESCENTR", "Descent", I_ROCKET }, { "KEEN1", "Commander Keen 1", I_ROCKET },
    { "KEEN4E", "Commander Keen 4", I_ROCKET }, { "DN1", "Duke Nukem", I_GAMES }, { "PRINCE", "Prince of Persia", I_SWORD }, { "WARCRAFT", "Warcraft", I_CASTLE }, { "WAR", "Warcraft", I_CASTLE }, { "WAR2", "Warcraft II", I_CASTLE },
    { "DUNE2", "Dune II", I_FLAG }, { "C&C", "Command & Conquer", I_FLAG }, { "RA", "Red Alert", I_FLAG }, { "CIV", "Civilization", I_GLOBE }, { "MOO2", "Master of Orion II", I_ROCKET }, { "ORION", "Master of Orion", I_ROCKET }, { "ORION2", "Master of Orion II", I_ROCKET },
    { "MAGIC", "Master of Magic", I_WIZARD }, { "HEROES", "Heroes of Might and Magic", I_CASTLE }, { "HEROES2", "Heroes II", I_CASTLE }, { "SIMCITY", "SimCity", I_COMPUTER }, { "SC2000", "SimCity 2000", I_COMPUTER },
    { "MONKEY", "Monkey Island", I_SKULL }, { "MONKEY2", "Monkey Island 2", I_SKULL }, { "TETRIS", "Tetris", I_DICE }, { "LEMMINGS", "Lemmings", I_FLAG }, { "NFS", "The Need for Speed", I_CAR }, { "NFSSE", "Need for Speed SE", I_CAR },
    { "STUNTS", "Stunts", I_CAR }, { "SCREAMER", "Screamer", I_CAR }, { "RAPTOR", "Raptor", I_PLANE }, { "RAP", "Raptor", I_PLANE }, { "TYRIAN", "Tyrian", I_PLANE }, { "FIFA", "FIFA Soccer", I_BALL }, { "SENSI", "Sensible Soccer", I_BALL },
    { "UFO", "UFO: Enemy Unknown", I_ROCKET }, { "WC", "Wing Commander", I_ROCKET }, { "WC2", "Wing Commander II", I_ROCKET }, { "ULTIMA7", "Ultima VII", I_SWORD }, { "DAGGER", "Daggerfall", I_SWORD }, { "ARENA", "Arena", I_SWORD }, { "DIGGER", "Digger", I_GEM },
    { "SKYROADS", "SkyRoads", I_ROCKET }, { "JAZZ", "Jazz Jackrabbit", I_GEM }, { "EPICPIN", "Epic Pinball", I_BALL }, { "PINBALL", "Pinball", I_BALL }, { "ROGUE", "Rogue", I_SWORD }, { "NETHACK", "NetHack", I_SWORD }, { "GENESIA", "Genesia", I_CASTLE }, { 0, 0, 0 } };
static void nice(char *d, const char *s, int n) { int i, up = 1; for (i = 0; i < n - 1 && s[i] && s[i] != '.'; i++) { d[i] = s[i] == '_' ? ' ' : up ? toupper(s[i]) : tolower(s[i]); up = !isalnum(s[i]); } d[i] = 0; }
static int find_known(const char *p) { char b[14]; int i; cpy(b, base(p), sizeof b); if (strchr(b, '.')) *strchr(b, '.') = 0; for (i = 0; known[i].exe; i++) if (!stricmp(b, known[i].exe)) return i; return -1; }
static int have(const char *p) { int i; for (i = 0; i < nG; i++) if (!stricmp(G[i].path, p)) return i; return -1; }
static int add_game(const char *p)              /* which one it is now, -1: no room */
{
    struct game *g; int k = have(p); char d[261]; char *s, *t;
    if (k >= 0) return k;
    if (nG == MAXG) return -1;
    g = &G[nG]; memset(g, 0, sizeof *g);
    cpy(g->path, p, sizeof g->path); strupr(g->path); g->speed = 100; g->icon = I_GAMES;
    if ((k = find_known(p)) >= 0) { strcpy(g->name, known[k].name); g->icon = known[k].icon; }
    else {                                      /* the folder's name says more than the program's */
        to_long(p, d, sizeof d); s = (char *)base(d);
        if (s > d + 3) { s[-1] = 0; for (t = s = (char *)base(d); *t && !islower(*t) && *t != ' '; t++) {} if (*t) cpy(g->name, s, sizeof g->name); else nice(g->name, base(d), sizeof g->name); } else nice(g->name, base(p), sizeof g->name);
    }
    return nG++;
}

/* ---- looking for games: in each folder the program that is most likely the game */
static int found, scan_dirs;
static int by_name(const void *a, const void *b) { return stricmp(((struct game *)a)->name, ((struct game *)b)->name); }
static int never(const char *n)
{
    static const char *no[] = { "SETUP", "INSTALL", "SETSOUND", "SNDSETUP", "SOUND", "CONFIG", "UNINST", "DOS4GW", "README", "HELP", "ORDER", "VIEW", "UNIVBE", "CWSDPMI", "DEICE", "PKUNZIP", "UNZIP", "SERSETUP", "IPXSETUP", "MODEM", "PATCH", "UVCONFIG", "DOS32A", "CATALOG", "VENDOR", "REGISTER", 0 };
    int i; for (i = 0; no[i]; i++) if (!strnicmp(n, no[i], strlen(no[i]))) return 1; return 0;
}
static void draw_all(void);
static void scan(const char *d, int depth)
{
    static const char *skip[] = { "VMDOS", "BIN", "LIB", "EFI", "BOOT", "DOS", "FDOS", "FREEDOS", "WINDOWS", "TEMP", "TMP", 0 };
    struct find_t f; char p[100], best[14] = "", subs[64][14]; u32 bs = 0; int n = 0, i, r, sc, bsc = -1; char dn[14];
    if (strlen(d) > 62) return;
    if (!(++scan_dirs % 8)) { sprintf(status, "Looking in %s", d); draw_all(); }
    cpy(dn, base(d), sizeof dn);
    sprintf(p, "%s\\*.*", d);
    for (r = _dos_findfirst(p, _A_SUBDIR | _A_RDONLY, &f); !r; r = _dos_findnext(&f)) {
        if (f.attrib & _A_SUBDIR) { if (f.name[0] != '.' && n < 64) strcpy(subs[n++], f.name); continue; }
        if (depth == 0 || !runs(f.name) || never(f.name)) continue;
        sc = find_known(f.name) >= 0 ? 8 : 0;
        i = strcspn(f.name, "."); if (!strnicmp(f.name, dn, MIN(i, (int)strlen(dn))) && i > 1) sc += 4;
        if (is_ext(f.name, "BAT\0")) sc -= 1; else sc += 1;
        if (sc > bsc || (sc == bsc && f.size > bs)) { bsc = sc; bs = f.size; strcpy(best, f.name); }
    }
    if (best[0]) { sprintf(p, "%s\\%s", d, best); if (have(p) < 0 && add_game(p) >= 0) found++; }
    if (depth < 4) for (i = 0; i < n; i++) {
        for (r = 0; depth == 0 && skip[r] && stricmp(skip[r], subs[i]); r++) {}
        if (depth == 0 && skip[r]) continue;
        sprintf(p, "%s\\%s", d, subs[i]); scan(p, best[0] ? 9 : depth + 1);     /* a game's own folders aren't more games */
    }
}

/* ---- the programs that come with vmdos, those that are here */
static const struct { const char *name, *file, *cmd; int icon; } progs[] = {
    { "Text Editor", "C:\\VMDOS\\EDIT.EXE", "EDIT", I_EDIT }, { "Felix BASIC", "C:\\VMDOS\\BASIC\\FELIXBAS.EXE", "C:\\VMDOS\\BASIC\\FELIXBAS.EXE", I_BASIC },
    { "Vim", "C:\\BIN\\VIM.EXE", "VIM", I_EDIT }, { "Vim", "C:\\VMDOS\\VIM\\VIM.EXE", "VIM", I_EDIT }, { "bash", "C:\\BIN\\BASH.EXE", "BASH", I_PROMPT }, { "DOSBox", "C:\\VMDOS\\DOSBOX.BAT", "CALL DOSBOX", I_COMPUTER },
    { "Lynx Web Browser", "C:\\VMDOS\\NET\\LYNX.EXE", "LYNX", I_GLOBE }, { "Felix Terminal (SSH)", "C:\\VMDOS\\NET\\FLT.EXE", "FLT", I_GLOBE }, { "Start Network", "C:\\STARTNET.BAT", "CALL C:\\STARTNET.BAT", I_GLOBE },
    { "Game Pad Setup", "C:\\VMDOS\\VMJOY.COM", "VMJOY", I_GAMES }, { "vmdos Log", "C:\\VMDOS\\DMESG.COM", "DMESG | MORE", I_TEXT }, { "Memory", "C:\\VMDOS\\MEM.EXE", "MEM", I_COMPUTER } };
#define NPROGS ((int)(sizeof progs / sizeof progs[0]))

/* ------------------------------------------- starting something: the batch */
static int wfull;                               /* it starts on the whole screen: Ctrl+Shift+Enter puts it in the window */
static char wtitle[61];                         /* what's started runs in a window with this title ("": the whole screen) */
/* vmdos draws DOS in a window over the picture that's on the screen now, from the next mode set on
   (INT 2Fh AX=5656h, video.c); Alt+Enter there is the whole screen and back. title 0: no window */
static int kept, kept_back;                     /* a DOS prompt put away (minimized, or the desktop clicked): in the taskbar; being brought back */
static char kept_dir[80];                       /* where it was */
static int replay, rep_x, rep_y;                /* that click on the desktop, to do now: 1 to press, 2 to let go */
static void dos_window(const char *title)
{
    u32 sda;
    memset(&rm, 0, sizeof rm);
    rm.eax = 0x5D06; rmint(0x21); sda = (u32)rm.ds << 16 | (rm.esi & 0xFFFF);
    memset(&rm, 0, sizeof rm);
    rm.eax = 0x5656; rm.ebx = title ? 1 | kept_back << 8 | wfull << 9 : 0; rm.es = lowseg; rm.ecx = sda >> 16; rm.edx = sda & 0xFFFF;
    if (title) strcpy((char *)LOW, title);
    rmint(0x2F);
}
static int then_open;                           /* closed from vmdos's own Start menu: what to open now */
static void window_ended(void)                  /* why the last one did (BL=3) */
{
    memset(&rm, 0, sizeof rm);
    rm.eax = 0x5656; rm.ebx = 3; rmint(0x2F);
    if ((rm.ebx & 0xFFFF) == 0x564D && (rm.eax & 0xFF) == 2) then_open = rm.eax >> 8 & 0xFF;
    if ((rm.ebx & 0xFFFF) != 0x564D || (rm.eax & 0xFF) != 1) return;
    if (rm.eax & 0x100 && getcwd(kept_dir, sizeof kept_dir)) kept = 1;
    if ((rm.ecx & 0xFFFF) != 0xFFFF) { replay = 1; rep_x = rm.ecx & 0xFFFF; rep_y = rm.edx & 0xFFFF; }
}
static void in_window(const char *name) { sprintf(wtitle, "%.34s - Alt+Enter: full screen", name); }
static void can_window(const char *name) { if (!wtitle[0]) { in_window(name); wfull = 1; } }
static FILE *batch(void) { char p[96]; FILE *f; sprintf(p, "%sDESKRUN.BAT", dir); if ((f = fopen(p, "w"))) fputs("@ECHO OFF\n", f); return f; }
static void go(FILE *f) { if (fclose(f)) strcpy(status, "The disk is full or can't be written"); else quit = 1; }
static void run_cmd(const char *d, const char *cmd, int pause)
{
    FILE *f = batch();
    if (!f) { strcpy(status, "DESKRUN.BAT can't be written here"); return; }
    if (d && d[0] && d[1] == ':') { fprintf(f, "%c:\nCD %s\n", d[0], d[2] ? d + 2 : "\\"); }
    fprintf(f, "%s\n", cmd);
    if (pause) fputs("PAUSE\n", f);
    go(f);
}
static void run_file(const char *p, const char *args, int pause)
{
    char d[100], c[200]; char *b;
    cpy(d, p, sizeof d); b = (char *)base(d);
    if (b - d > 3) b[-1] = 0; else *b = 0;
    sprintf(c, "%s%s %s", is_ext(p, "BAT\0") ? "CALL " : "", base(p), args);
    can_window(base(p));
    run_cmd(d, c, pause);
}
static void run_game(int i)
{
    struct game *g = &G[i]; FILE *f; char d[90]; char *b;
    if (!exists(g->path)) { sprintf(status, "%s isn't there any more", g->path); return; }
    if (!(f = batch())) { strcpy(status, "DESKRUN.BAT can't be written here"); return; }
    cpy(d, g->path, sizeof d); b = (char *)base(d);
    if (b - d > 3) b[-1] = 0; else *b = 0;
    if (g->cd[0]) fprintf(f, "VMCD 1 %s\n", g->cd);
    if (g->sb16) fputs("SET DESKSB=%BLASTER%\nVMSB 16 >NUL\nSET BLASTER=A220 I5 D1 H5 P330 T6\n", f);
    if (g->speed < 100) fprintf(f, "VMSPEED %d >NUL\n", g->speed);
    fprintf(f, "%c:\nCD %s\n%s%s %s\n", d[0], d + 2, is_ext(g->path, "BAT\0") ? "CALL " : "", base(g->path), g->args);
    if (g->pause) fputs("PAUSE\n", f);
    if (g->speed < 100) fputs("VMSPEED 100 >NUL\n", f);
    if (g->sb16) fputs("VMSB PRO >NUL\nSET BLASTER=%DESKSB%\nSET DESKSB=\n", f);
    can_window(g->name);
    go(f);
}

/* ------------------------------------------------------------- windows */
enum { W_NONE, W_GAMES, W_FILES, W_SETTINGS, W_ABOUT, W_MINES, W_PROPS, W_RUN, W_SHUT, W_MSG, W_ASK, W_KEEP };
struct win { int type, x, y, w, h, min, max, ox, oy, ow, oh, sel, scroll; char title[60]; int t_icon; };
#define MAXW 12
static struct win Wn[MAXW]; static int nW;      /* bottom to top */
static struct win *cw;                          /* the one being drawn */
static int on;                                  /* the mouse is on it, nothing over it */
static int drag, dgx, dgy;                      /* 1 moving, 2 sizing the top window */

static int modal(int t) { return t >= W_PROPS; }
static struct win *top(void) { int i; for (i = nW - 1; i >= 0; i--) if (!Wn[i].min) return &Wn[i]; return 0; }
static void raise_win(int i) { struct win t = Wn[i]; t.min = 0; memmove(&Wn[i], &Wn[i + 1], (nW - 1 - i) * sizeof t); Wn[nW - 1] = t; dirty = 1; }
static void close_win(int type) { int i; for (i = 0; i < nW; i++) if (Wn[i].type == type) { memmove(&Wn[i], &Wn[i + 1], (nW - 1 - i) * sizeof Wn[0]); nW--; dirty = 1; return; } }
static struct win *open_win(int type, const char *title, int w, int h, int ic)
{
    int i; struct win *v;
    for (i = 0; i < nW; i++) if (Wn[i].type == type) { raise_win(i); return &Wn[nW - 1]; }
    if (nW == MAXW) return &Wn[nW - 1];
    v = &Wn[nW]; memset(v, 0, sizeof *v);
    v->type = type; v->w = MIN(w, SW); v->h = MIN(h, SH - TASKH); v->t_icon = ic; v->sel = -1; cpy(v->title, title, sizeof v->title);
    if (modal(type)) { v->x = (SW - v->w) / 2; v->y = (SH - TASKH - v->h) / 2; }
    else { v->x = MIN(110 + nW * 26, SW - v->w); v->y = MIN(30 + nW * 24, SH - TASKH - v->h); }
    nW++; dirty = 1;
    return v;
}

/* ---------------------------------------------------------------- menus */
struct item { const char *t; int cmd, icon, sub, check, off; };        /* t 0: a line; sub: another menu's number */
struct popup { struct item it[40]; int n, x, y, w, big, hot, id; };
static struct popup P[4]; static int nP;        /* those open, each from the one before */
static int bar_open = -1, bar_x[6], bar_w[6], bar_y, bar_n; static struct win *bar_win;
static int ctx;                                 /* what a right click was on */
enum { M_START = 1, M_SGAMES, M_SPROGS, M_BAR0 = 10, M_CTXGAME = 20, M_CTXFILE, M_CTXDESK, M_CTXTASK, M_MON };
enum { C_NONE, C_GAMES, C_FILES, C_SETTINGS, C_ABOUT, C_MINES, C_RUN, C_SHUT, C_PROMPT, C_SCAN, C_PLAY, C_PLAYSLOW, C_PLAYWIN, C_PROPS, C_REMOVE, C_ADD, C_SORT, C_ICONS, C_LIST, C_CLOSE, C_REFRESH, C_UP,
       C_OPEN, C_EDITF, C_ADDF, C_CDF, C_DELF, C_MKDIR, C_MINNEW, C_CASCADE, C_MINALL, C_KEYS, C_REN, C_MON0 = 100, C_SPEEDBASE = 200, C_GAME0 = 1000, C_PROG0 = 2000 };
static void add(struct popup *p, const char *t, int cmd, int ic, int sub) { struct item *i; if (p->n < 40) { i = &p->it[p->n++]; memset(i, 0, sizeof *i); i->t = t; i->cmd = cmd; i->icon = ic; i->sub = sub; } }
static int ih(struct popup *p, int i) { return !p->it[i].t ? 8 : p->big ? 36 : 20; }
static int poph(struct popup *p) { int h = 6, i; for (i = 0; i < p->n; i++) h += ih(p, i); return h; }
static void build(struct popup *p, int id);
static void menu(int level, int id, int x, int y, int up)      /* open menu id with its corner at x,y; up: its bottom there */
{
    struct popup *p = &P[level]; int i, w = 0, h;
    memset(p, 0, sizeof *p); p->id = id; p->hot = -1;
    build(p, id);
    for (i = 0; i < p->n; i++) if (p->it[i].t) w = MAX(w, textw(p->it[i].t));
    p->w = w + (p->big ? 52 : 28) + 28 + (id == M_START ? 24 : 0); h = poph(p);
    p->x = MAX(0, MIN(x, SW - p->w));
    p->y = up ? y - h : y;
    p->y = MAX(0, MIN(p->y, SH - h));
    nP = level + 1; dirty = 1;
}
static void menus_off(void) { nP = 0; bar_open = -1; dirty = 1; }
static void command(int c);
static void open_sub(int l) { struct popup *p = &P[l]; int k, y = p->y + 3; for (k = 0; k < p->hot; k++) y += ih(p, k); menu(l + 1, p->it[p->hot].sub, p->x + p->w - 4, y - 3, 0); }

static void do_menus(void)                      /* the open menus have the mouse and keys to themselves */
{
    int l, i, y, over = -1, c = 0; struct popup *p;
    static int kx, ky; static u32 since;
    int moved = mx != kx || my != ky; kx = mx; ky = my;
    for (l = nP - 1; l >= 0; l--) {
        p = &P[l];
        if (mx < p->x || mx >= p->x + p->w || my < p->y || my >= p->y + poph(p)) continue;
        over = l;
        for (i = 0, y = p->y + 3; i < p->n; y += ih(p, i++)) if (p->it[i].t && my >= y && my < y + ih(p, i)) {
            /* On the way to an open submenu the pointer crosses other items: they wait a moment */
            if (p->hot != i && nP > l + 1 && !press) { if (moved) since = ticks(); if (ticks() - since < 5) break; moved = 1; }
            if (moved && p->hot != i) { p->hot = i; nP = l + 1; if (p->it[i].sub) open_sub(l); dirty = 1; }
            if (press && p->it[i].sub) { p->hot = i; open_sub(l); }
            if (release && !p->it[i].sub && !p->it[i].off) c = p->it[i].cmd;
            break;
        }
        break;
    }
    if (over < 0 && bar_open >= 0) for (i = 0; i < bar_n; i++) if (my >= bar_y && my < bar_y + 20 && mx >= bar_x[i] && mx < bar_x[i] + bar_w[i]) {
        if (i != bar_open) { bar_open = i; menu(0, M_BAR0 + i, bar_x[i], bar_y + 20, 0); }
        else if (press) menus_off();
        press = 0; return;
    }
    if (over < 0 && (press || rpress)) { menus_off(); press = rpress = 0; held = -1; return; }
    if (key && nP) {
        p = &P[nP - 1];
        if (key == K_ESC) { if (--nP == 0) menus_off(); }
        else if (key == K_DOWN || key == K_UP) { int d = key == K_DOWN ? 1 : -1, n = p->n; i = p->hot < 0 ? (d > 0 ? -1 : n) : p->hot; while (n--) { i = (i + d + p->n) % p->n; if (p->it[i].t) break; } p->hot = i; }
        else if (key == K_RIGHT && p->hot >= 0 && p->it[p->hot].sub) { open_sub(nP - 1); P[nP - 1].hot = 0; }
        else if (key == K_LEFT && nP > 1) nP--;
        else if ((key == K_LEFT || key == K_RIGHT) && bar_open >= 0) { bar_open = (bar_open + (key == K_RIGHT ? 1 : bar_n - 1)) % bar_n; menu(0, M_BAR0 + bar_open, bar_x[bar_open], bar_y + 20, 0); P[0].hot = 0; }
        else if (key == K_ENTER && p->hot >= 0) { if (p->it[p->hot].sub) { open_sub(nP - 1); P[nP - 1].hot = 0; } else if (!p->it[p->hot].off) c = p->it[p->hot].cmd; }
        key = 0; dirty = 1;
    }
    press = release = rpress = dbl = 0;
    if (c) { menus_off(); command(c); }
}
static void draw_menus(void)
{
    int l, i, y;
    clip(0, 0, SW, SH);
    for (l = 0; l < nP; l++) {
        struct popup *p = &P[l]; int sx = p->id == M_START ? 24 : 0, x = p->x + 3 + sx, w = p->w - 6 - sx, h = poph(p);
        raised(p->x, p->y, p->w, h);
        if (sx) { for (i = 0; i < h - 6; i++) fill(p->x + 3, p->y + 3 + i, sx - 2, 1, T_ON + 15 - 15 * i / (h - 6)); icon(p->x + 6, p->y + h - 22, I_LOGO, 0, 0); }
        for (i = 0, y = p->y + 3; i < p->n; y += ih(p, i++)) {
            struct item *t = &p->it[i]; int hh = ih(p, i), hot = i == p->hot, tx = x + (p->big ? 40 : 22);
            if (!t->t) { fill(x + 2, y + 3, w - 4, 1, SHADOW); fill(x + 2, y + 4, w - 4, 1, WHITE); continue; }
            if (hot) fill(x, y, w, hh, NAVY);
            if (t->icon >= 0) icon(x + 2, y + 2, t->icon, p->big, 0);
            if (t->check) text(x + 7, y + 3, "*", hot ? WHITE : BLACK);
            if (t->off) gray(tx, y + (hh - 14) / 2, t->t); else text(tx, y + (hh - 14) / 2, t->t, hot ? WHITE : BLACK);
            if (t->sub) { int k; for (k = 0; k < 4; k++) fill(x + w - 12 + k, y + hh / 2 - 4 + k, 1, 8 - 2 * k, hot ? WHITE : BLACK); }
        }
    }
}

/* ------------------------------------------------------------- controls */
static int in(int x, int y, int w, int h) { return on && mx >= x && mx < x + w && my >= y && my < y + h && mx >= cx0 && mx < cx1 && my >= cy0 && my < cy1; }
static int push(int id, int x, int y, int w, int h, int *dn)    /* a thing to click: 1 when it was */
{
    int o = in(x, y, w, h);
    if (o && press) held = id;
    *dn = held == id && o && down;
    return held == id && release && o;
}
static int button(int id, int x, int y, int w, int h, const char *t, int def)
{
    int d, r = push(id, x, y, w, h, &d);
    if (def) { frame(x - 1, y - 1, w + 2, h + 2, BLACK, BLACK); if (key == K_ENTER) { key = 0; r = 1; } }
    if (d) pressed(x, y, w, h); else raised(x, y, w, h);
    text(x + (w - textw(t)) / 2 + d, y + (h - 14) / 2 + d, t, BLACK);
    return r;
}
static int check(int id, int x, int y, const char *t, int *v, int radio)       /* radio: the value it stands for + 1 */
{
    int d, r = push(id, x, y, 20 + textw(t), 16, &d), a = radio ? *v == radio - 1 : *v;
    sunken(x, y + 1, 13, 13, d ? FACE : WHITE);
    if (radio) { int i; for (i = 0; i < 4; i++) { static const int cut[4] = { 4, 2, 1, 1 }; fill(x, y + 1 + i, cut[i], 1, FACE); fill(x + 13 - cut[i], y + 1 + i, cut[i], 1, FACE); fill(x, y + 13 - i, cut[i], 1, FACE); fill(x + 13 - cut[i], y + 13 - i, cut[i], 1, FACE); } }
    if (a && radio) fill(x + 4, y + 5, 5, 5, BLACK);
    else if (a) { int i; for (i = 0; i < 7; i++) fill(x + 3 + i, y + 1 + (i < 3 ? 5 + i : 9 - i), 1, 3, BLACK); }
    text(x + 19, y + 1, t, BLACK);
    if (r) { *v = radio ? radio - 1 : !*v; dirty = 1; }
    return r;
}
static int focus, nfields;                      /* text boxes, numbered as they are drawn */
static int caret, sel_all;                      /* in the one with the focus; all of it picked: typing replaces it */
static void edit_key(char *s, int max)          /* a key typed into s */
{
    int n = strlen(s), k = key;
    caret = MAX(0, MIN(caret, n));
    if (!k) return;
    key = 0;
    if (sel_all && (k == K_BS || k == K_DEL || (k >= 32 && k < 127))) { s[0] = 0; n = caret = 0; if (k >= 127) k = 0; }
    if (k == K_LEFT) caret = sel_all ? 0 : MAX(0, caret - 1); else if (k == K_RIGHT) caret = MIN(n, caret + 1);
    else if (k == K_HOME) caret = 0; else if (k == K_END) caret = n;
    else if (k == K_BS) { if (caret) { memmove(s + caret - 1, s + caret, n - caret + 1); caret--; } }
    else if (k == K_DEL) { if (caret < n) memmove(s + caret, s + caret + 1, n - caret); }
    else if (k >= 32 && k < 127) { if (n < max - 1) { memmove(s + caret + 1, s + caret, n - caret + 1); s[caret++] = (char)k; } }
    else { key = k; return; }
    sel_all = 0;
}
static int widthn(const char *s, int n) { char c[270]; n = MIN(n, 269); memcpy(c, s, n); c[n] = 0; return textw(c); }
static void edit_box(int x, int y, int w, const char *s, int act)       /* the text, moved so that the caret shows */
{
    int a = cx0, b = cy0, c = cx1, d = cy1, n = strlen(s), at = act ? widthn(s, caret) : 0, o = at > w - 14 ? at - (w - 14) : 0;
    sunken(x, y, w, 21, WHITE);
    if (act && press && in(x, y, w, 21) && !sel_all) { for (caret = 0; caret < n && widthn(s, caret + 1) <= mx - x - 3 + o; caret++) {} at = widthn(s, caret); }
    cx0 = MAX(cx0, x + 3); cx1 = MIN(cx1, x + w - 3); cy0 = MAX(cy0, y + 2); cy1 = MIN(cy1, y + 19);
    if (act && sel_all && n) fill(x + 4 - o, y + 3, textw(s) + 2, 15, NAVY);
    text(x + 5 - o, y + 4, s, act && sel_all ? WHITE : BLACK);
    if (act && !(sel_all && n)) fill(x + 5 - o + at, y + 4, 1, 13, BLACK);
    cx0 = a; cy0 = b; cx1 = c; cy1 = d;
}
static void field(int x, int y, int w, char *s, int max)
{
    int me = nfields++;
    if (in(x, y, w, 21) && press) { if (focus != me) { focus = me; caret = 999; } sel_all = 0; dirty = 1; }
    if (focus == me) edit_key(s, max);
    edit_box(x, y, w, s, focus == me);
}
static int slider(int id, int x, int y, int w, int v)          /* 0..100 */
{
    int d, k;
    push(id, x - 6, y, w + 12, 22, &d);
    if (held == id && down) v = MAX(0, MIN((mx - x) * 100 / w, 100));
    sunken(x, y + 9, w, 4, WHITE); k = x + v * w / 100; raised(k - 5, y, 11, 21);
    return v;
}
static void vscroll(int id, int x, int y, int h, int page, int total, int *pos)
{
    int d, m = MAX(0, total - page), th, ty, k; static int grab;
    if (in(cw->x, cw->y, cw->w, cw->h) && wheel) *pos += wheel * 40;
    if (push(id, x, y, 16, 16, &d) || d) { *pos -= 12; dirty = 1; }
    if (d) pressed(x, y, 16, 16); else raised(x, y, 16, 16);
    if (push(id + 1, x, y + h - 16, 16, 16, &d) || d) { *pos += 12; dirty = 1; }
    if (d) pressed(x, y + h - 16, 16, 16); else raised(x, y + h - 16, 16, 16);
    for (k = 0; k < 4; k++) { fill(x + 7 - k, y + 6 + k, 2 * k + 1, 1, m ? BLACK : SHADOW); fill(x + 7 - k, y + h - 7 - k, 2 * k + 1, 1, m ? BLACK : SHADOW); }
    dither(x, y + 16, 16, h - 32, WHITE, FACE);
    if (m) {
        h -= 32; y += 16; th = MAX(16, h * page / total); ty = y + (h - th) * MIN(MAX(*pos, 0), m) / m;
        if (in(x, y, 16, h) && press) { if (my >= ty && my < ty + th) { held = id + 2; grab = my - ty; } else *pos += my < ty ? -page : page; }
        if (held == id + 2 && down && h > th) *pos = (my - grab - y) * m / (h - th);
        *pos = MAX(0, MIN(*pos, m)); ty = y + (h - th) * *pos / m;
        raised(x, ty, 16, th);
    } else *pos = 0;
}
/* Icons (or a list) in a sunken box; the names come from it(). Returns the one opened */
typedef const char *(*namef)(int i, int *ic, const char **more);
static int icons(int id, int x, int y, int w, int h, int n, namef it, int *sel, int *pos, int list, int rmenu)
{
    int cw_ = list ? w - 20 : 84, ch = list ? 18 : 68, per = MAX(1, (w - 22) / cw_), rows = (n + per - 1) / per, i, open = -1, a = cx0, b = cy0, c = cx1, d = cy1, top_ = top() == cw;
    if (top_ && key && n) {
        int s = *sel;
        if (key == K_RIGHT) s++; else if (key == K_LEFT) s = s < 0 ? 0 : s - 1; else if (key == K_DOWN) s = s < 0 ? 0 : s + per; else if (key == K_UP) s -= per;
        else if (key == K_HOME) s = 0; else if (key == K_END) s = n - 1; else if (key == K_PGDN) s += per * (h / ch); else if (key == K_PGUP) s -= per * (h / ch);
        else if (key == K_ENTER && s >= 0) { open = s; key = 0; }
        else if (key > 32 && key < 127) { for (i = 1; i <= n; i++) { int k, q = (s + i + n) % n; const char *m; if (toupper(it(q, &k, &m)[0]) == toupper(key)) { s = q; break; } } }
        if (s != *sel) { if (s >= 0 && s < n) *sel = s; key = 0; i = *sel / per * ch; if (i < *pos) *pos = i; if (i + ch > *pos + h - 6) *pos = i + ch - h + 6; dirty = 1; }
    }
    sunken(x, y, w, h, WHITE);
    vscroll(id, x + w - 18, y + 2, h - 4, h - 4, rows * ch + 4, pos);
    cx0 = MAX(cx0, x + 2); cy0 = MAX(cy0, y + 2); cx1 = MIN(cx1, x + w - 18); cy1 = MIN(cy1, y + h - 2);
    if (in(x, y, w - 18, h) && (press || rpress)) { *sel = -1; held = id + 3; }
    for (i = MAX(0, *pos / ch * per); i < n; i++) {
        int px = x + 4 + i % per * cw_, py = y + 4 + i / per * ch - *pos, ic, tw, s; const char *more = "", *t;
        if (py >= cy1) break;
        t = it(i, &ic, &more);
        if (in(px, py, cw_, ch) && (press || rpress)) { *sel = i; if (dbl) open = i; }
        s = i == *sel;
        if (list) { if (s) fill(px, py, cw_, ch, NAVY); icon(px + 2, py + 1, ic, 0, 0); textf(px + 24, py + 2, 200, t, s ? WHITE : BLACK); textf(px + 232, py + 2, cw_ - 236, more, s ? WHITE : BLACK); }
        else { char l[60]; cpy(l, t, sizeof l); icon(px + 26, py + 2, ic, 1, s); tw = MIN(textw(l), cw_ - 6);
               if (textw(l) > cw_ - 6) {             /* two lines, at a space if there is one */
                   char *q = 0, *z; for (z = l; *z; z++) if (*z == ' ') { char o = *z; *z = 0; if (textw(l) <= cw_ - 6) q = z; *z = o; }
                   if (q) { *q++ = 0; tw = MAX(textw(l), MIN(textw(q), cw_ - 6)); if (s) fill(px + (cw_ - tw) / 2 - 2, py + 36, tw + 4, 28, NAVY); textf(px + (cw_ - MIN(textw(q), cw_ - 6)) / 2, py + 50, cw_ - 6, q, s ? WHITE : BLACK); text(px + (cw_ - textw(l)) / 2, py + 37, l, s ? WHITE : BLACK); continue; }
               }
               if (s) fill(px + (cw_ - tw) / 2 - 2, py + 36, tw + 4, 15, NAVY);
               textf(px + (cw_ - tw) / 2, py + 37, cw_ - 6, l, s ? WHITE : BLACK); }
    }
    if (in(x, y, w - 18, h) && rpress) { ctx = *sel; if (*sel >= 0 && rmenu) { cx0 = a; cy0 = b; cx1 = c; cy1 = d; menu(0, rmenu, mx, my, 0); return -1; } }
    cx0 = a; cy0 = b; cx1 = c; cy1 = d;
    return open;
}

/* ------------------------------------------------------ the file window */
struct ent { char name[14], ln[104]; u32 size, big; int dir; };          /* the short name, what to call it; big: 4 GBs */
#define MAXF 1500
static struct ent F[MAXF]; static int nF; static char fdir[80] = "", fdirl[261];     /* "": the drives; its long form */
static char addr[261]; static int addr_on;      /* the address bar, being typed in */
static int by_ent(const void *a, const void *b) { const struct ent *p = a, *q = b; return p->dir != q->dir ? q->dir - p->dir : stricmp(p->ln, q->ln); }
static int drive_ok(int d) { union REGS r; r.x.eax = 0x4409; r.x.ebx = d; intdos(&r, &r); return !r.x.cflag; }
static int is_cd(int d) { union REGS r; r.x.eax = 0x150B; r.x.ebx = 0; r.x.ecx = d - 1; int386(0x2F, &r, &r); return r.w.bx == 0xADAD && r.w.ax; }      /* MSCDEX's; a VMDOSNET drive is a disk */
static void read_dir(void)
{
    struct find_t f; char p[90]; int r, i, h; struct win *v;
    nF = 0; dirty = 1; addr_on = 0;
    to_long(fdir, fdirl, sizeof fdirl);
    for (i = 0; i < nW; i++) if (Wn[i].type == W_FILES) { v = &Wn[i]; v->sel = -1; v->scroll = 0; cpy(v->title, !fdir[0] ? "Drives" : fdir[2] ? base(fdirl) : fdir, sizeof v->title); }
    if (!fdir[0]) {
        for (i = 1; i <= 26; i++) if (i != 2 && drive_ok(i)) { sprintf(F[nF].name, "%c:", 'A' + i - 1); strcpy(F[nF].ln, F[nF].name); F[nF].big = 0; F[nF].dir = 1; F[nF].size = i; nF++; }
        return;
    }
    sprintf(p, "%s\\*.*", fdir);
    if (!lfn(0x714E, 0, 0x11, p, 0, 1, L_D)) {
        const u8 *q = LOW + L_D;
        h = rm.eax & 0xFFFF;
        do {
            const char *l = (const char *)q + 0x2C, *n = (const char *)q + 0x130;
            if (nF == MAXF) break;
            if (!strcmp(l, ".") || !strcmp(l, "..")) continue;
            if (!n[0]) { if (strlen(l) > 12) continue; n = l; }         /* no short name: the long one is one */
            cpy(F[nF].name, n, sizeof F[0].name); cpy(F[nF].ln, l, sizeof F[0].ln);
            F[nF].size = *(u32 *)(q + 0x20); F[nF].big = *(u32 *)(q + 0x1C); F[nF].dir = !!(q[0] & _A_SUBDIR); nF++;
        } while (!lfn(0x714F, h, 0, "", 0, 1, L_D));
        lfn(0x71A1, h, 0, "", 0, 0, 0);
        qsort(F, nF, sizeof F[0], by_ent);
        return;
    }
    for (r = _dos_findfirst(p, _A_SUBDIR | _A_RDONLY, &f); !r && nF < MAXF; r = _dos_findnext(&f)) {
        if (!strcmp(f.name, ".") || !strcmp(f.name, "..")) continue;
        strcpy(F[nF].name, f.name); strcpy(F[nF].ln, f.name); F[nF].big = 0; F[nF].size = f.size; F[nF].dir = !!(f.attrib & _A_SUBDIR); nF++;
    }
    qsort(F, nF, sizeof F[0], by_ent);
}
static int ficon(int i)
{
    const char *n = F[i].name;
    if (!fdir[0]) return F[i].size > 3 && is_cd(F[i].size) ? I_CD : I_DRIVE;
    return F[i].dir ? I_FOLDER : is_ext(n, "BAT\0") ? I_PROMPT : runs(n) ? I_PROGRAM : is_ext(n, "TXT\0DOC\0ME\0NFO\0DIZ\0INI\0CFG\0SYS\0C\0H\0BAS\0ASM\0MD\0LOG\0") ? I_TEXT : is_ext(n, "ISO\0CUE\0IMG\0") ? I_CD : I_FILE;
}
static const char *file_name(int i, int *ic, const char **more)
{
    static char m[24];
    *ic = ficon(i); *more = m;
    if (F[i].dir) strcpy(m, fdir[0] ? "Folder" : "Drive"); else if (F[i].big) sprintf(m, "%lu MB", F[i].big * 4096 + (F[i].size >> 20)); else if (F[i].size < 10240) sprintf(m, "%lu bytes", F[i].size); else sprintf(m, "%lu KB", F[i].size >> 10);
    return F[i].ln;
}
static const char *game_name(int i, int *ic, const char **more) { static char l[261], was[80]; if (strcmp(was, G[i].path)) { strcpy(was, G[i].path); to_long(was, l, sizeof l); } *ic = G[i].icon; *more = l; return G[i].name; }
static void full(char *p, int i) { if (fdir[0]) sprintf(p, "%s\\%s", fdir, F[i].name); else strcpy(p, F[i].name); }
static void up_dir(void) { char *b = strrchr(fdir, '\\'); if (b) *b = 0; else fdir[0] = 0; read_dir(); }
static void msg(const char *t);
static void edit_text(const char *p)
{
    char l[261], c[300];
    to_long(p, l, sizeof l);
    if (strlen(l) > 100) strcpy(l, p);
    sprintf(c, "EDIT \"%s\"", l); in_window("Text Editor"); run_cmd(0, c, 0);
}
static void open_file(int i)
{
    char p[100];
    if (i < 0 || i >= nF) return;
    full(p, i);
    if (F[i].dir) { if (strlen(p) < 64) { strcpy(fdir, p); read_dir(); } else msg("That folder is too deep for DOS programs."); }
    else if (runs(p)) run_file(p, "", 0);
    else if (ficon(i) == I_CD) command(C_CDF);
    else edit_text(p);
}
/* What was typed in the address bar: a folder, a program or a file, by long names or short, from the drive's root or from the folder shown */
static void go_to(const char *a)
{
    char p[300], o[300], sh[100]; char *q, *d; int i; unsigned at;
    while (*a == ' ' || *a == '"') a++;
    cpy(p, a, 260); trim(p); while ((i = strlen(p)) && p[i - 1] == '"') p[i - 1] = 0;
    for (q = p; *q; q++) if (*q == '/') *q = '\\';
    if (!p[0] || !stricmp(p, "Drives")) { fdir[0] = 0; read_dir(); return; }
    if (p[1] == ':') strcpy(o, p);
    else if (p[0] == '\\') sprintf(o, "%c:%s", fdir[0] ? fdir[0] : 'C', p);
    else sprintf(o, "%s\\%s", fdir[0] ? fdirl : "C:", p);
    if (strlen(o) > 255) { msg("That path is too long."); return; }
    /* "." and "..", doubled and trailing backslashes away */
    p[0] = (char)toupper(o[0]); p[1] = ':'; p[2] = 0; d = p + 2;
    for (q = strtok(o + 2, "\\"); q; q = strtok(0, "\\")) {
        if (!strcmp(q, ".")) continue;
        if (!strcmp(q, "..")) { while (d > p + 2 && *--d != '\\') {} *d = 0; continue; }
        *d++ = '\\'; strcpy(d, q); d += strlen(q);
    }
    if (!p[2]) { if (isalpha(p[0]) && drive_ok(p[0] - 'A' + 1)) { strcpy(fdir, p); read_dir(); } else msg("There is no such drive."); return; }
    if (to_short(p, sh) || _dos_getfileattr(sh, &at)) {
        sprintf(o, "\"%.60s\" isn't there.", p); msg(o);
        return;
    }
    if (at & _A_SUBDIR) { if (strlen(sh) < 64) { strcpy(fdir, sh); read_dir(); } else msg("That folder is too deep for DOS programs."); return; }
    q = strrchr(sh, '\\'); *q++ = 0; strcpy(fdir, sh); read_dir();
    for (i = 0; i < nF; i++) if (!stricmp(F[i].name, q)) { struct win *v; int k; for (k = 0; k < nW; k++) if (Wn[k].type == W_FILES) { v = &Wn[k]; v->sel = i; } ctx = i; open_file(i); return; }
}

/* -------------------------------------------------- dialogs' own things */
static struct game E; static int e_i, e_new;    /* the game being changed */
static char e_path[261], e_cd[261];             /* its paths, long */
static char run_line[110], ask_text[130], new_name[100]; static int ask_cmd, shut_how;
#define ASK_NAME (ask_cmd == C_MKDIR || ask_cmd == C_REN)
static void msg(const char *t) { cpy(ask_text, t, sizeof ask_text); open_win(W_MSG, "vmdos", 380, 130, I_WARN); }
static void ask(const char *t, int cmd) { cpy(ask_text, t, sizeof ask_text); ask_cmd = cmd; open_win(W_ASK, "vmdos", 400, 130, I_HELP); }
static void edit_game(int i) { E = G[i]; to_long(E.path, e_path, sizeof e_path); to_long(E.cd, e_cd, sizeof e_cd); e_i = i; focus = 0; caret = 999; sel_all = 0; open_win(W_PROPS, "Game properties", 460, 346, I_GAMES); }

/* ---- Mines */
#define MW 12
#define MH 10
static u8 mine[MH][MW], seen[MH][MW]; static int m_state, m_left;  /* 0 not started, 1 playing, 2 lost, 3 won; mine: 9 or how many beside */
static void mines_keep(FILE *f, int put)        /* the game, across a program's run (DESK.WIN) */
{
    struct { u8 m[MH][MW], s[MH][MW]; int state, left; } g;
    if (put) { memcpy(g.m, mine, sizeof mine); memcpy(g.s, seen, sizeof seen); g.state = m_state; g.left = m_left; fwrite(&g, sizeof g, 1, f); }
    else if (fread(&g, sizeof g, 1, f) == 1) { memcpy(mine, g.m, sizeof mine); memcpy(seen, g.s, sizeof seen); m_state = g.state; m_left = g.left; }
}
static void mines_new(void) { memset(mine, 0, sizeof mine); memset(seen, 0, sizeof seen); m_state = 0; m_left = 16; dirty = 1; }
static void mines_lay(int sx, int sy)
{
    int n = 16, x, y, i, j;
    srand((unsigned)ticks());
    while (n) { x = rand() % MW; y = rand() % MH; if (mine[y][x] || (abs(x - sx) < 2 && abs(y - sy) < 2)) continue; mine[y][x] = 9; n--; }
    for (y = 0; y < MH; y++) for (x = 0; x < MW; x++) if (mine[y][x] != 9)
        for (j = MAX(0, y - 1); j <= MIN(MH - 1, y + 1); j++) for (i = MAX(0, x - 1); i <= MIN(MW - 1, x + 1); i++) mine[y][x] += mine[j][i] == 9;
    m_state = 1;
}
static void mines_dig(int x, int y)
{
    int i, j;
    if (x < 0 || y < 0 || x >= MW || y >= MH || seen[y][x]) return;
    seen[y][x] = 1;
    if (mine[y][x] == 9) { m_state = 2; return; }
    if (!mine[y][x]) for (j = -1; j < 2; j++) for (i = -1; i < 2; i++) mines_dig(x + i, y + j);
}

static void mines_won(void)                     /* only mines are left closed */
{
    int a, n = 0;
    for (a = 0; a < MW * MH; a++) n += seen[a / MW][a % MW] == 1;
    if (m_state == 1 && n == MW * MH - 16) { m_state = 3; m_left = 0; }
}
/* An open number with that many flags around it: the rest around it opened. A flag in the wrong place loses */
static void mines_around(int x, int y)
{
    int i, j, n = 0;
    for (j = MAX(0, y - 1); j <= MIN(MH - 1, y + 1); j++) for (i = MAX(0, x - 1); i <= MIN(MW - 1, x + 1); i++) n += seen[j][i] == 2;
    if (m_state != 1 || seen[y][x] != 1 || !mine[y][x] || n != mine[y][x]) return;
    for (j = -1; j < 2; j++) for (i = -1; i < 2; i++) mines_dig(x + i, y + j);
    mines_won();
}

/* --------------------------------------------------------- what menus say */
static const char *bars[][4] = { { 0 }, { "Game", "View", "Help", 0 }, { "File", "View", "Help", 0 }, { 0 }, { 0 }, { "Game", "Help", 0 } };
static void build(struct popup *p, int id)
{
    int i, t = bar_win ? bar_win->type : 0, sel = bar_win ? bar_win->sel : -1;
    switch (id) {
    case M_START:
        p->big = 1;
        add(p, "Games", 0, I_GAMES, M_SGAMES); add(p, "Programs", 0, I_PROGRAM, M_SPROGS); add(p, "Files", C_FILES, I_FOLDER, 0); add(p, "Settings", C_SETTINGS, I_SETTINGS, 0);
        add(p, 0, 0, -1, 0); add(p, "DOS Prompt", C_PROMPT, I_PROMPT, 0); add(p, "Run...", C_RUN, I_RUN, 0); add(p, 0, 0, -1, 0); add(p, "Shut Down...", C_SHUT, I_POWER, 0); break;
    case M_SGAMES:
        add(p, "All Games", C_GAMES, I_FOLDER, 0); add(p, "Find Games...", C_SCAN, I_HELP, 0); add(p, "Mines", C_MINES, I_MINE, 0);
        if (nG) add(p, 0, 0, -1, 0);
        for (i = 0; i < nG && p->n < MIN(38, (SH - 40) / 20); i++) add(p, G[i].name, C_GAME0 + i, G[i].icon, 0);
        break;
    case M_SPROGS: for (i = 0; i < NPROGS; i++) if (exists(progs[i].file)) add(p, progs[i].name, C_PROG0 + i, progs[i].icon, 0);
        if (!p->n) { add(p, "(none here)", 0, -1, 0); p->it[0].off = 1; } break;
    case M_CTXGAME: add(p, "Play", C_PLAY, I_RUN, 0); add(p, "Play in a Window", C_PLAYWIN, -1, 0); add(p, "Play Slower", 0, -1, 30); add(p, 0, 0, -1, 0); add(p, "Remove", C_REMOVE, -1, 0); add(p, "Properties...", C_PROPS, I_SETTINGS, 0); break;
    case 30: for (i = 75; i > 1; i = i == 75 ? 50 : i / 2) { static char s[7][20]; int k = p->n; sprintf(s[k], "%d%% speed", i); add(p, s[k], C_SPEEDBASE + i, -1, 0); } break;
    case M_CTXFILE:
        add(p, "Open", C_OPEN, I_RUN, 0);
        if (ctx >= 0 && fdir[0] && !F[ctx].dir) {
            add(p, "Edit as Text", C_EDITF, I_EDIT, 0);
            if (runs(F[ctx].name)) add(p, "Add to Games", C_ADDF, I_GAMES, 0);
            if (ficon(ctx) == I_CD) add(p, "Put in CD Drive", C_CDF, I_CD, 0);
            add(p, 0, 0, -1, 0); add(p, "Delete...", C_DELF, -1, 0);
        }
        if (ctx >= 0 && fdir[0]) add(p, "Rename...", C_REN, -1, 0);
        break;
    case M_CTXDESK: add(p, "Files", C_FILES, I_FOLDER, 0); add(p, "DOS Prompt", C_PROMPT, I_PROMPT, 0); add(p, 0, 0, -1, 0); add(p, "Desktop Settings...", C_SETTINGS, I_SETTINGS, 0); break;
    case M_MON: for (i = 0; i < nmon && i < (SH - 40) / 20; i++) { add(p, mon[i].t, C_MON0 + i, -1, 0); p->it[i].check = i == mon_now; } break;
    case M_CTXTASK: add(p, "Cascade Windows", C_CASCADE, -1, 0); add(p, "Show Desktop", C_MINALL, -1, 0); break;
    case M_BAR0:
        if (t == W_GAMES) { add(p, "Play", C_PLAY, I_RUN, 0); p->it[0].off = sel < 0; add(p, 0, 0, -1, 0); add(p, "Add Game...", C_ADD, I_GAMES, 0); add(p, "Find Games...", C_SCAN, I_HELP, 0);
            add(p, "Remove", C_REMOVE, -1, 0); add(p, "Properties...", C_PROPS, I_SETTINGS, 0); p->it[4].off = p->it[5].off = sel < 0; add(p, 0, 0, -1, 0); add(p, "Close", C_CLOSE, -1, 0); ctx = sel; }
        else if (t == W_FILES) { int f = sel >= 0 && fdir[0] && !F[sel].dir; ctx = sel; add(p, "Open", C_OPEN, I_RUN, 0); p->it[0].off = sel < 0; add(p, "Edit as Text", C_EDITF, I_EDIT, 0); p->it[1].off = !f;
            add(p, "Add to Games", C_ADDF, I_GAMES, 0); p->it[2].off = !f || !runs(F[sel].name); add(p, "Put in CD Drive", C_CDF, I_CD, 0); p->it[3].off = !f || ficon(sel) != I_CD; add(p, 0, 0, -1, 0);
            add(p, "New Folder...", C_MKDIR, I_FOLDER, 0); p->it[5].off = !fdir[0]; add(p, "Delete...", C_DELF, -1, 0); p->it[6].off = !f; add(p, "Rename...", C_REN, -1, 0); p->it[7].off = sel < 0 || !fdir[0]; add(p, 0, 0, -1, 0); add(p, "Close", C_CLOSE, -1, 0); }
        else { add(p, "New Game", C_MINNEW, I_MINE, 0); add(p, 0, 0, -1, 0); add(p, "Close", C_CLOSE, -1, 0); }
        break;
    case M_BAR0 + 1:
        if (t == W_MINES) goto help;
        add(p, "Icons", C_ICONS, -1, 0); add(p, "List", C_LIST, -1, 0); p->it[set_list ? 1 : 0].check = 1; add(p, 0, 0, -1, 0);
        if (t == W_GAMES) add(p, "Sort by Name", C_SORT, -1, 0); else { add(p, "Up One Level", C_UP, I_FOLDER, 0); add(p, "Refresh", C_REFRESH, -1, 0); }
        break;
    case M_BAR0 + 2: help: add(p, "Keys and Tips", C_KEYS, I_HELP, 0); add(p, "About", C_ABOUT, I_LOGO, 0); break;
    }
}
static void desk_colors(void);
static void command(int c)
{
    char p[100]; struct win *v = top(); int i;
    dirty = 1;
    if (c >= C_PROG0 && c < C_PROG0 + NPROGS) { if (c - C_PROG0 != 5) in_window(progs[c - C_PROG0].name); else can_window(progs[5].name); run_cmd(c == C_PROG0 + NPROGS - 1 ? 0 : "C:", progs[c - C_PROG0].cmd, c == C_PROG0 + NPROGS - 1 || c == C_PROG0 + NPROGS - 2); return; }
    if (c >= C_MON0 && c < C_MON0 + nmon) { new_mon = c - C_MON0; return; }
    if (c >= C_GAME0 && c < C_GAME0 + nG) { run_game(c - C_GAME0); return; }
    if (c > C_SPEEDBASE && c < C_SPEEDBASE + 100) { if (ctx >= 0 && ctx < nG) { int s = G[ctx].speed; G[ctx].speed = c - C_SPEEDBASE; run_game(ctx); G[ctx].speed = s; } return; }
    switch (c) {
    case C_GAMES: open_win(W_GAMES, "Games", 480, 360, I_GAMES); break;
    case C_FILES: open_win(W_FILES, "Drives", 500, 370, I_FOLDER); read_dir(); break;
    case C_SETTINGS: mon_list(); open_win(W_SETTINGS, "Settings", 380, 438, I_SETTINGS); break;
    case C_ABOUT: open_win(W_ABOUT, "About vmdos", 360, 210, I_LOGO); break;
    case C_MINES: if (!mine[0][0] && !m_state) mines_new(); open_win(W_MINES, "Mines", MW * 22 + 24, MH * 22 + 92, I_MINE); break;
    case C_MINNEW: mines_new(); break;
    case C_RUN: focus = 0; caret = 999; sel_all = 0; run_line[0] = 0; open_win(W_RUN, "Run", 400, 150, I_RUN); break;
    case C_REN: if (ctx >= 0 && ctx < nF && fdir[0]) { cpy(new_name, F[ctx].ln, sizeof new_name); focus = 0; caret = 999; sel_all = 1; strcpy(ask_text, "The new name:"); ask_cmd = C_REN; open_win(W_ASK, "Rename", 400, 150, I_EDIT); } break;
    case C_SHUT: shut_how = 0; open_win(W_SHUT, "Shut Down", 340, 190, I_POWER); break;
    case C_PROMPT: {
        FILE *f = batch();
        if (f && kept) { fprintf(f, "%c:\nCD %s\nC:\\COMMAND.COM /E:1024\n", kept_dir[0], kept_dir + 2); kept = 0; kept_back = 1; in_window("DOS Prompt"); go(f); }
        else if (f) { fputs("C:\nCD \\\nECHO Type EXIT to go back to the desktop.\nC:\\COMMAND.COM /E:1024\n", f); in_window("DOS Prompt"); go(f); } break; }
    case C_SCAN:
        found = scan_dirs = 0;
        for (i = 3; i <= 26; i++) if (drive_ok(i) && !is_cd(i)) { sprintf(p, "%c:", 'A' + i - 1); scan(p, 0); }
        qsort(G, nG, sizeof G[0], by_name);
        if (found && save()) { msg("DESK.INI can't be written: the list won't be kept."); break; }
        status[0] = 0; command(C_GAMES);
        if (found) sprintf(status, "%d new game%s found", found, found == 1 ? "" : "s"); else msg("No new games were found. Add one with Game, Add Game... or with a right click in Files.");
        break;
    case C_PLAYWIN: if (ctx >= 0 && ctx < nG) { in_window(G[ctx].name); run_game(ctx); } break;
    case C_PLAY: if (ctx >= 0 && ctx < nG) run_game(ctx); break;
    case C_PROPS: if (ctx >= 0 && ctx < nG) { e_new = 0; edit_game(ctx); } break;
    case C_REMOVE: if (ctx >= 0 && ctx < nG) { sprintf(p, "Take \"%s\" off the list? Its files stay.", G[ctx].name); ask(p, C_REMOVE); } break;
    case C_ADD: memset(&E, 0, sizeof E); e_path[0] = e_cd[0] = 0; E.speed = 100; E.icon = I_GAMES; e_new = 1; focus = 0; caret = 999; sel_all = 0; open_win(W_PROPS, "Add a game", 460, 346, I_GAMES); break;
    case C_SORT: qsort(G, nG, sizeof G[0], by_name); save(); break;
    case C_ICONS: case C_LIST: set_list = c == C_LIST; if (v) v->scroll = 0; save(); break;
    case C_CLOSE: if (v) close_win(v->type); break;
    case C_REFRESH: read_dir(); break;
    case C_UP: if (fdir[0]) up_dir(); break;
    case C_OPEN: open_file(ctx); break;
    case C_EDITF: if (ctx >= 0) { full(p, ctx); edit_text(p); } break;
    case C_ADDF: if (ctx >= 0) { full(p, ctx); i = add_game(p); if (i >= 0) { save(); e_new = 0; edit_game(i); } } break;
    case C_CDF: if (ctx < 0 && v) ctx = v->sel; if (ctx >= 0) { FILE *f = batch(); full(p, ctx); if (f) { fprintf(f, "VMCD 1 %s\nPAUSE\n", p); go(f); } } break;
    case C_DELF: if (ctx >= 0) { sprintf(p, "Delete \"%.60s\" for good?", F[ctx].ln); ask(p, C_DELF); } break;
    case C_MKDIR: new_name[0] = 0; focus = 0; caret = 999; sel_all = 0; strcpy(ask_text, "Name of the new folder:"); ask_cmd = C_MKDIR; open_win(W_ASK, "New folder", 400, 150, I_FOLDER); break;
    case C_CASCADE: for (i = 0; i < nW; i++) { Wn[i].min = Wn[i].max = 0; Wn[i].x = MIN(100 + i * 26, SW - Wn[i].w); Wn[i].y = MIN(10 + i * 26, SH - TASKH - Wn[i].h); } break;
    case C_MINALL: for (i = 0; i < nW; i++) Wn[i].min = 1; break;
    case C_KEYS: if (v && v->type == W_MINES) { msg("Right-click puts a flag. Right-click (or double-click) a number with that many flags around it: the other squares around it open."); break; } msg("Ctrl+Esc or F10: Start. Arrows, Enter: pick and open. Alt+F4: close. F4: type an address in Files. F2: rename. Right-click a game for its speed."); break;
    }
}
static void asked(void)                         /* "Yes" */
{
    char p[100];
    if (ask_cmd == C_REMOVE && ctx >= 0 && ctx < nG) { memmove(&G[ctx], &G[ctx + 1], (nG - 1 - ctx) * sizeof G[0]); nG--; save(); { int i; for (i = 0; i < nW; i++) if (Wn[i].type == W_GAMES) Wn[i].sel = -1; } }
    if (ask_cmd == C_DELF && ctx >= 0 && ctx < nF) { full(p, ctx); if (lfn(0x7141, 0, 0, p, 0, 0, 0) && remove(p)) msg("It can't be deleted (read-only?)."); read_dir(); }
    trim(new_name);
    if (ask_cmd == C_MKDIR && new_name[0]) { char q[200]; sprintf(q, "%s\\%s", fdir, new_name); if (lfn(0x7139, 0, 0, q, 0, 0, 0) && mkdir(q)) msg("That folder can't be made (it may be there, or need a shorter name)."); read_dir(); }
    if (ask_cmd == C_REN && new_name[0] && ctx >= 0 && ctx < nF && strcmp(new_name, F[ctx].ln)) { char q[200]; full(p, ctx); sprintf(q, "%s\\%s", fdir, new_name); if (lfn(0x7156, 0, 0, p, q, 0, L_B) && rename(p, q)) msg("It can't be renamed (the name may be taken, or have characters names can't have)."); read_dir(); }
}

/* ----------------------------------------------------- windows' insides */
static const struct { const char *n; int r, g, b; } colors[] = { { "Teal", 0, 128, 128 }, { "Navy", 24, 40, 104 }, { "Forest", 24, 96, 56 }, { "Plum", 96, 40, 96 }, { "Slate", 72, 84, 100 }, { "Brick", 136, 52, 40 }, { "Night", 12, 12, 20 }, { "Sky", 88, 144, 200 } };
static void desk_colors(void)
{
    int i, c = MAX(0, MIN(set_color, 7));
    for (i = 0; i < 32; i++) { int k = set_paper == 1 ? 60 + i * 80 / 31 : 100; dac(DESK0 + i, MIN(255, colors[c].r * k / 100), MIN(255, colors[c].g * k / 100), MIN(255, colors[c].b * k / 100)); }
}
static void wrap(int x, int y, int w, const char *s) { char l[100]; while (*s) { int n = 0, k = 0; while (s[n] && n < 98) { memcpy(l, s, n + 1); l[n + 1] = 0; if (textw(l) > w) break; if (s[n] == ' ' || !s[n + 1]) k = n + 1; n++; } if (!k) k = n ? n : 1; memcpy(l, s, k); l[k] = 0; text(x, y, l, BLACK); s += k; y += 16; } }
static int volume(int v) { union REGS r; r.x.eax = 0x5642; r.x.ebx = 6; r.x.ecx = v < 0 ? 0xFFFF : v; r.x.edx = v < 0 ? 0xFFFF : 0; int386(0x2F, &r, &r); return r.w.bx == 0x4D56 || r.w.bx == 0x564D ? r.w.ax : -1; }
static const int pick[] = { I_GAMES, I_SWORD, I_ROCKET, I_CAR, I_CASTLE, I_FLAG, I_SKULL, I_DICE, I_GEM, I_PLANE, I_BALL, I_WIZARD, I_GLOBE, I_CD, I_COMPUTER, I_MINE };

static void inside(int x, int y, int w, int h)              /* the current window's client area */
{
    int id = cw->type * 1000, i, k, d; char b[120]; int t = cw->type;
    switch (t) {
    case W_GAMES:
        k = icons(id, x, y, w, h - 22, nG, game_name, &cw->sel, &cw->scroll, set_list, M_CTXGAME);
        if (!nG) { text(x + 24, y + 24, "No games here yet.", BLACK); if (button(id + 50, x + 24, y + 48, 130, 25, "Find games", 1)) { command(C_SCAN); return; } text(x + 24, y + 84, "It looks through your drives for them.", SHADOW); }
        if (top() == cw && key == K_DEL && cw->sel >= 0) { ctx = cw->sel; command(C_REMOVE); }
        frame(x, y + h - 19, w, 19, SHADOW, WHITE);
        if (cw->sel >= 0 && cw->sel < nG) { const char *m; game_name(cw->sel, &i, &m); cpy(b, m, sizeof b); } else sprintf(b, "%d game%s", nG, nG == 1 ? "" : "s");
        textf(x + 6, y + h - 17, w - 12, status[0] ? status : b, BLACK);
        if (k >= 0) run_game(k);
        break;
    case W_FILES:
        if (top() != cw) addr_on = 0;
        else if ((press && in(x + 46, y, w - 90, 21) && !addr_on) || key == K_F4 || key == K_ALTD || key == K_CTRLL) { addr_on = 1; strcpy(addr, fdirl); sel_all = 1; caret = 999; press = key = 0; }
        else if (press && in(x + 46, y, w - 90, 21)) sel_all = 0;
        else if (press && !in(x + w - 40, y, 40, 22)) addr_on = 0;
        if (addr_on) {
            if (key == K_ENTER) { key = 0; addr_on = 0; go_to(addr); return; }
            if (key == K_ESC) addr_on = 0; else edit_key(addr, sizeof addr);
            key = 0;
        }
        edit_box(x + 46, y, w - 90, addr_on ? addr : fdir[0] ? fdirl : "Drives", addr_on);
        if (button(id + 51, x + w - 40, y, 40, 22, "Go", 0) && addr_on) { addr_on = 0; go_to(addr); return; }
        if (button(id + 50, x, y, 40, 22, "Up", 0) || (top() == cw && key == K_BS)) { key = 0; if (fdir[0]) up_dir(); }
        if (top() == cw && key == K_F2 && cw->sel >= 0) { ctx = cw->sel; command(C_REN); return; }
        if (top() == cw && key == K_DEL && cw->sel >= 0 && fdir[0] && !F[cw->sel].dir) { ctx = cw->sel; command(C_DELF); return; }
        if (top() == cw && key == K_F5) read_dir();
        k = icons(id, x, y + 26, w, h - 48, nF, file_name, &cw->sel, &cw->scroll, set_list, M_CTXFILE);
        frame(x, y + h - 19, w, 19, SHADOW, WHITE);
        if (cw->sel >= 0 && cw->sel < nF) { const char *m; file_name(cw->sel, &i, &m); sprintf(b, "%.80s   %s", F[cw->sel].ln, m); } else sprintf(b, "%d item%s", nF, nF == 1 ? "" : "s");
        textf(x + 6, y + h - 17, w - 12, status[0] ? status : b, BLACK);
        if (k >= 0) { ctx = k; open_file(k); }
        break;
    case W_SETTINGS:
        bold = 1; text(x + 8, y + 4, "Desktop color", BLACK); bold = 0;
        for (i = 0; i < 8; i++) { int px = x + 8 + i % 4 * 88, py = y + 24 + i / 4 * 26; if (check(id + i, px, py, colors[i].n, &set_color, i + 1)) { desk_colors(); save(); } }
        bold = 1; text(x + 8, y + 86, "Background", BLACK); bold = 0;
        { static const char *n[4] = { "Plain", "Shaded", "Grid", "Stars" }; for (i = 0; i < 4; i++) if (check(id + 10 + i, x + 8 + i * 88, y + 106, n[i], &set_paper, i + 1)) { desk_colors(); save(); } }
        bold = 1; text(x + 8, y + 140, "Screen size", BLACK); bold = 0;
        { static const char *n[4] = { "Automatic", "640 x 480 (everything larger)", "800 x 600", "1024 x 768 (everything smaller)" };
          for (i = 0; i < 4; i++) if (check(id + 50 + i, x + 8 + (i & 1) * 122, y + 160 + i / 2 * 22, n[i], &set_res, i + 1)) { new_res = 1; save(); } }
        if (nmon) {
            sprintf(b, "Monitor: %s", mon_now >= 0 ? mon[mon_now].t : "as the firmware set it"); text(x + 8, y + 211, b, BLACK);
            if (button(id + 60, x + w - 88, y + 206, 80, 23, "Change...", 0)) { menu(0, M_MON, x + w - 88, y + 230, 0); press = 0; }
            if (check(id + 61, x + 8, y + 234, "A game's own resolution, when it has the whole screen", &set_match, 0)) { match(); save(); }
        } else gray(x + 8, y + 211, "Monitor: fixed (no video driver that can change it)");
        y += 122;
        bold = 1; text(x + 8, y + 140, "Clock", BLACK); bold = 0;
        if (check(id + 20, x + 70, y + 139, "24 hours", &set_24, 0)) save();
        bold = 1; text(x + 8, y + 170, "Sound volume", BLACK); bold = 0;
        k = volume(-1);
        if (k < 0) gray(x + 8, y + 190, "Only under vmdos"); else { i = slider(id + 30, x + 16, y + 190, 240, k); if (i != k) volume(i); sprintf(b, "%d%%", i); text(x + 276, y + 194, b, BLACK); }
        y -= 122;
        if (button(id + 40, x + w - 88, y + h - 28, 80, 23, "Close", 0)) close_win(t);
        break;
    case W_ABOUT: {
        struct diskfree_t f; union REGS r;
        icon(x + 14, y + 12, I_LOGO, 1, 0); bold = 1; text(x + 60, y + 12, "vmdos Desktop", BLACK); bold = 0;
        text(x + 60, y + 30, "Start games and programs with the mouse.", BLACK); fill(x + 8, y + 56, w - 16, 1, SHADOW); fill(x + 8, y + 57, w - 16, 1, WHITE);
        sprintf(b, "Screen: %dx%d, 256 colors", SW, SH); text(x + 60, y + 66, b, BLACK);
        if (!_dos_getdiskfree(3, &f)) { sprintf(b, "Drive C: %lu MB free of %lu MB", (u32)f.avail_clusters * f.sectors_per_cluster / 2048 * (f.bytes_per_sector / 512), (u32)f.total_clusters * f.sectors_per_cluster / 2048 * (f.bytes_per_sector / 512)); text(x + 60, y + 84, b, BLACK); }
        r.h.ah = 0x30; intdos(&r, &r); sprintf(b, "DOS version: %d.%02d", r.h.al, r.h.ah); text(x + 60, y + 102, b, BLACK);
        if (button(id + 1, x + w - 88, y + h - 28, 80, 23, "OK", top() == cw)) close_win(t);
        break; }
    case W_MINES:
        sprintf(b, "%03d", MAX(0, m_left)); pressed(x + 4, y + 2, 44, 24); fill(x + 6, y + 4, 40, 20, BLACK); bold = 1; text(x + 15, y + 7, b, RED); bold = 0;
        if (button(id + 1, x + w / 2 - 40, y + 2, 80, 24, m_state == 2 ? "Try again" : m_state == 3 ? "You win!" : "New game", 0)) mines_new();
        for (k = 0; k < MH; k++) for (i = 0; i < MW; i++) {
            int px = x + 4 + i * 22, py = y + 32 + k * 22, s = seen[k][i], show = s == 1 || (m_state == 2 && mine[k][i] == 9);
            static const u8 nc[9] = { 0, BLUE, GREEN, RED, NAVY, 110, TEAL, BLACK, SHADOW };
            if (push(id + 100 + k * MW + i, px, py, 22, 22, &d) && m_state < 2 && !s) {
                if (!m_state) mines_lay(i, k);
                mines_dig(i, k); mines_won(); dirty = 1;
            }
            if (s == 1 && in(px, py, 22, 22) && (rpress || dbl)) { mines_around(i, k); dirty = 1; }
            if (in(px, py, 22, 22) && rpress && m_state < 2 && s != 1) { seen[k][i] = s ? 0 : 2; m_left += s ? 1 : -1; dirty = 1; }
            if (!show) { if (d && !s) pressed(px, py, 22, 22); else raised(px, py, 22, 22); if (s == 2) { fill(px + 8, py + 4, 1, 13, BLACK); fill(px + 9, py + 4, 7, 6, RED); fill(px + 5, py + 17, 8, 1, BLACK); } }
            else { fill(px, py, 22, 22, mine[k][i] == 9 && s ? RED : FACE); frame(px, py, 22, 22, SHADOW, FACE); if (mine[k][i] == 9) icon(px + 3, py + 3, I_MINE, 0, 0); else if (mine[k][i]) { sprintf(b, "%d", mine[k][i]); bold = 1; text(px + 8, py + 4, b, nc[mine[k][i]]); bold = 0; } }
        }
        break;
    case W_PROPS:
        text(x + 8, y + 10, "Name", BLACK); field(x + 90, y + 6, w - 98, E.name, sizeof E.name);
        text(x + 8, y + 38, "Program", BLACK); field(x + 90, y + 34, w - 98, e_path, sizeof e_path);
        text(x + 8, y + 66, "Options", BLACK); field(x + 90, y + 62, w - 98, E.args, sizeof E.args);
        text(x + 8, y + 94, "CD image", BLACK); field(x + 90, y + 90, w - 98, e_cd, sizeof e_cd);
        text(x + 90, y + 113, "Put in the CD drive before it starts (C:\\ISOS\\GAME.ISO)", SHADOW);
        text(x + 8, y + 140, "Speed", BLACK); E.speed = MAX(1, slider(id + 1, x + 96, y + 136, 240, E.speed)); sprintf(b, E.speed < 100 ? "%d%%" : "Full", E.speed); text(x + 352, y + 140, b, BLACK);
        check(id + 2, x + 90, y + 166, "Sound Blaster 16 (else Pro)", &E.sb16, 0); check(id + 3, x + 280, y + 166, "Wait at the end", &E.pause, 0);
        text(x + 8, y + 194, "Icon", BLACK);
        for (i = 0; i < 16; i++) { int px = x + 90 + i % 8 * 42, py = y + 190 + i / 8 * 42; if (E.icon == pick[i]) { fill(px, py, 40, 40, SKY); frame(px, py, 40, 40, NAVY, NAVY); } icon(px + 4, py + 4, pick[i], 1, 0); if (push(id + 10 + i, px, py, 40, 40, &d)) E.icon = pick[i]; }
        if (button(id + 5, x + w - 180, y + h - 28, 80, 23, "OK", top() == cw)) {
            int ok; char sp[100];
            trim(e_path); trim(e_cd); trim(E.name);
            ok = e_path[0] && e_path[1] == ':' && !to_short(e_path, sp) && runs(sp);
            if (ok) strcpy(E.path, sp);
            E.cd[0] = 0; if (e_cd[0] && !to_short(e_cd, sp)) strcpy(E.cd, sp);
            if (e_cd[0] && !E.cd[0]) msg("The CD image isn't there. Give its whole path, such as C:\\ISOS\\GAME.ISO");
            else if (!ok) msg("The program isn't there. Give its whole path, such as C:\\GAMES\\DOOM\\DOOM.EXE");
            else {
                if (e_new) { i = add_game(E.path); if (i < 0) { msg("The list is full."); break; } if (!E.name[0]) strcpy(E.name, G[i].name); if (E.icon == I_GAMES) E.icon = G[i].icon; e_i = i; }
                if (!E.name[0]) nice(E.name, base(E.path), sizeof E.name);
                G[e_i] = E; close_win(t); if (save()) msg("DESK.INI can't be written: the change won't be kept.");
            }
            return;
        }
        if (button(id + 6, x + w - 90, y + h - 28, 80, 23, "Cancel", 0)) close_win(t);
        break;
    case W_RUN:
        icon(x + 10, y + 8, I_RUN, 1, 0); text(x + 54, y + 8, "Type a DOS command or the name of a program,", BLACK); text(x + 54, y + 24, "with its options.", BLACK);
        field(x + 54, y + 48, w - 64, run_line, sizeof run_line);
        if (button(id + 1, x + w - 180, y + h - 28, 80, 23, "OK", top() == cw)) { if (run_line[0]) {      /* a program by its long name, in quotes: its short one */
            char c[220], n[120], sp[100]; const char *rest;
            if (run_line[0] == '"') { cpy(n, run_line + 1, sizeof n); rest = strchr(run_line + 1, '"'); rest = rest ? rest + 1 : ""; } else { cpy(n, run_line, sizeof n); rest = run_line + strcspn(run_line, " "); }
            k = run_line[0] == '"' ? strcspn(n, "\"") : strcspn(n, " "); n[k] = 0;
            if (n[0] && n[1] == ':' && !to_short(n, sp) && runs(sp)) sprintf(c, "%s%s%s", is_ext(sp, "BAT\0") ? "CALL " : "", sp, rest); else strcpy(c, run_line);
            in_window(c); run_cmd("C:", c, 1); } close_win(t); return; }
        if (button(id + 2, x + w - 90, y + h - 28, 80, 23, "Cancel", 0)) close_win(t);
        break;
    case W_SHUT:
        icon(x + 12, y + 14, I_POWER, 1, 0); text(x + 60, y + 10, "What do you want to do?", BLACK);
        check(id + 1, x + 60, y + 34, "Turn the PC off", &shut_how, 1); check(id + 2, x + 60, y + 56, "Restart the PC", &shut_how, 2); check(id + 3, x + 60, y + 78, "Leave the desktop for DOS", &shut_how, 3);
        if (top() == cw && (key == K_DOWN || key == K_UP)) shut_how = (shut_how + (key == K_DOWN ? 1 : 2)) % 3;
        if (button(id + 4, x + w - 180, y + h - 28, 80, 23, "OK", top() == cw)) { if (shut_how == 2) quit = 2; else run_cmd(0, shut_how ? "REBOOT" : "POWEROFF", 0); close_win(t); return; }
        if (button(id + 5, x + w - 90, y + h - 28, 80, 23, "Cancel", 0)) close_win(t);
        break;
    case W_KEEP:
        icon(x + 12, y + 12, I_HELP, 1, 0);
        sprintf(b, "The monitor is at %s now.", mon_now >= 0 ? mon[mon_now].t : "?"); text(x + 58, y + 12, b, BLACK);
        sprintf(b, "Keep it? It goes back in %d seconds.", (int)MAX(0, 15 - (int)(ticks() - keep_t) * 10 / 182)); text(x + 58, y + 32, b, BLACK);
        if (button(id + 1, x + w / 2 - 90, y + h - 28, 80, 23, "Keep", 0)) {
            mon_back = -1; if (mon_now >= 0) { mon_w = mon[mon_now].w; mon_h = mon[mon_now].h; mon_hz = mon[mon_now].hz; save(); }
            close_win(t);
        } else if (button(id + 2, x + w / 2 + 10, y + h - 28, 80, 23, "Go back", 0)) close_win(t);
        break;
    case W_MSG: case W_ASK:
        icon(x + 12, y + 12, t == W_MSG ? I_WARN : I_HELP, 1, 0); wrap(x + 58, y + 12, w - 68, ask_text);
        if (t == W_ASK && ASK_NAME) field(x + 58, y + 34, w - 68, new_name, sizeof new_name);
        if (t == W_MSG) { if (button(id + 1, x + (w - 80) / 2, y + h - 28, 80, 23, "OK", top() == cw)) close_win(t); }
        else { if (button(id + 2, x + w - 180, y + h - 28, 80, 23, ASK_NAME ? "OK" : "Yes", top() == cw)) { close_win(t); asked(); return; } if (button(id + 3, x + w - 90, y + h - 28, 80, 23, ASK_NAME ? "Cancel" : "No", 0)) close_win(t); }
        break;
    }
}
static int title_button(int id, int x, int y, int kind)
{
    int d, k, r = push(id, x, y, 16, 14, &d);
    if (d) pressed(x, y, 16, 14); else raised(x, y, 16, 14);
    x += d; y += d;
    if (kind == 0) fill(x + 4, y + 9, 6, 2, BLACK); else if (kind == 1) { frame(x + 3, y + 2, 9, 9, BLACK, BLACK); fill(x + 3, y + 3, 9, 1, BLACK); }
    else for (k = 0; k < 7; k++) { fill(x + 4 + k, y + 3 + k, 2, 1, BLACK); fill(x + 10 - k, y + 3 + k, 2, 1, BLACK); }
    return r;
}
static void draw_win(int n)
{
    int x, y, w, h, act, i, fix, bar = 0, id, nw = nW;
    cw = &Wn[n]; x = cw->x; y = cw->y; w = cw->w; h = cw->h; act = cw == top() && !wtitle[0]; id = cw->type * 1000 + 900; fix = modal(cw->type) || cw->type == W_SETTINGS || cw->type == W_ABOUT || cw->type == W_MINES;
    clip(x, y, w, h);
    raised(x, y, w, h);
    for (i = 0; i < w - 6; i += 4) fill(x + 3 + i, y + 3, MIN(4, w - 6 - i), 19, (act ? T_ON : T_OFF) + i * 16 / (w - 6));
    icon(x + 5, y + 5, cw->t_icon, 0, 0); bold = 1; textf(x + 25, y + 6, w - 90, cw->title, act ? WHITE : LIGHT); bold = 0;
    if (title_button(id, x + w - 21, y + 5, 2)) { if (cw->type == W_ASK) ask_cmd = 0; close_win(cw->type); return; }
    if (!fix) {
        if (title_button(id + 1, x + w - 39, y + 5, 1) || (in(x, y, w - 60, 22) && dbl)) { if (cw->max) { cw->x = cw->ox; cw->y = cw->oy; cw->w = cw->ow; cw->h = cw->oh; } else { cw->ox = x; cw->oy = y; cw->ow = w; cw->oh = h; cw->x = cw->y = 0; cw->w = SW; cw->h = SH - TASKH; } cw->max = !cw->max; held = -1; dirty = 1; return; }
        if (title_button(id + 2, x + w - 55, y + 5, 0)) { cw->min = 1; dirty = 1; return; }
    } else if (!modal(cw->type) && title_button(id + 2, x + w - 39, y + 5, 0)) { cw->min = 1; dirty = 1; return; }
    if (press && in(x, y, w - 58, 22) && !cw->max) { drag = 1; dgx = mx - x; dgy = my - y; held = -1; }
    if (press && !fix && !cw->max && in(x + w - 16, y + h - 16, 16, 16)) { drag = 2; dgx = x + w - mx; dgy = y + h - my; held = -1; press = 0; }
    if (!modal(cw->type) && bars[cw->type][0]) {
        int bx = x + 6; bar = 20;
        for (i = 0; bars[cw->type][i]; i++) {
            int bw = textw(bars[cw->type][i]) + 14, o = bar_win && bar_win->type == cw->type && bar_open == i && act && nP;
            if (o) fill(bx, y + 24, bw, 18, NAVY);
            text(bx + 7, y + 26, bars[cw->type][i], o ? WHITE : BLACK);
            if (press && in(bx, y + 23, bw, 20)) { int k, q = x + 6; bar_win = cw; for (k = 0; bars[cw->type][k]; k++) { bar_x[k] = q; bar_w[k] = textw(bars[cw->type][k]) + 14; q += bar_w[k]; } bar_n = k; bar_y = y + 23; bar_open = i; menu(0, M_BAR0 + i, bx, y + 43, 0); press = 0; held = -1; }
            bx += bw;
        }
    }
    clip(x + 3, y + 23, w - 6, h - 26);
    inside(x + 6, y + 25 + bar, w - 12, h - 31 - bar);
    if (!fix && nw == nW) for (i = 0; i < 12; i++) if (i % 4) { int k; for (k = 0; k <= i; k++) dot(x + w - 4 - k, y + h - 4 - i + k, i % 4 == 3 ? WHITE : SHADOW); }
}

/* ------------------------------------------------ the desktop, taskbar */
static const struct { const char *n; int icon, cmd; } dicons[] = { { "My Games", I_GAMES, C_GAMES }, { "Files", I_COMPUTER, C_FILES }, { "DOS Prompt", I_PROMPT, C_PROMPT }, { "Settings", I_SETTINGS, C_SETTINGS }, { "Mines", I_MINE, C_MINES } };
static int dsel = -1, vol_open;
static void desktop(void)
{
    int i, x, y, h = SH - TASKH;
    clip(0, 0, SW, h);
    for (y = 0; y < h; y++) {
        int s = y * 31 * 4 / h;
        if (set_paper == 1) { for (x = 0; x < SW; x += 2) { static const u8 o[2][2] = { { 0, 2 }, { 3, 1 } }; i = DESK0 + 31 - MIN(31, (s + o[y & 1][x >> 1 & 1]) / 4); scr[y * SW + x] = scr[y * SW + x + 1] = (u8)i; } }
        else memset(scr + y * SW, DESK0, SW);
    }
    if (set_paper == 2) { for (x = 0; x < SW; x += 24) dither(x, 0, 1, h, SHADOW, DESK0); for (y = 0; y < h; y += 24) dither(0, y, SW, 1, SHADOW, DESK0); }
    if (set_paper == 3) { u32 r = 12345; for (i = 0; i < 260; i++) { r = r * 1103515245u + 12345; x = (r >> 16) % SW; r = r * 1103515245u + 12345; y = (r >> 16) % h; dot(x, y, i % 3 ? SILVER : WHITE); if (i % 40 == 0) { dot(x - 1, y, SILVER); dot(x + 1, y, SILVER); dot(x, y - 1, SILVER); dot(x, y + 1, SILVER); } } }
    if ((press || rpress) && on) dsel = -1;
    for (i = 0; i < (int)(sizeof dicons / sizeof dicons[0]); i++) {
        int px = 8, py = 12 + i * 74, tw = textw(dicons[i].n);
        if (in(px, py, 80, 62) && (press || rpress)) { dsel = i; if (dbl) command(dicons[i].cmd); }
        icon(px + 24, py, dicons[i].icon, 1, dsel == i);
        if (dsel == i) fill(px + (80 - tw) / 2 - 2, py + 37, tw + 4, 15, NAVY); else text(px + (80 - tw) / 2 + 1, py + 39, dicons[i].n, BLACK);
        text(px + (80 - tw) / 2, py + 38, dicons[i].n, WHITE);
    }
    if (rpress && on && dsel < 0) menu(0, M_CTXDESK, mx, my, 0);
}
static void taskbar(int free_)
{
    int y = SH - TASKH, i, n = 0, x = 74, w, run, st = nP && P[0].id == M_START; char b[20]; struct dostime_t t;
    clip(0, y, SW, TASKH); on = free_ && my >= y;
    fill(0, y, SW, TASKH, FACE); fill(0, y + 1, SW, 1, WHITE);
    if (st) pressed(2, y + 4, 64, 22); else raised(2, y + 4, 64, 22);
    icon(6 + st, y + 7 + st, I_LOGO, 0, 0); bold = 1; text(27 + st, y + 8 + st, "Start", BLACK); bold = 0;
    if (in(2, y, 66, TASKH) && press) { menu(0, M_START, 2, y + 2, 1); press = 0; held = -1; vol_open = 0; }
    for (i = 0; i < nW; i++) n += !modal(Wn[i].type);
    run = quit == 0 && wtitle[0]; n += run || kept;              /* run: the picture around the window that's about to open */
    w = n ? MIN(150, (SW - 74 - 112) / n) : 0;
    { int ty; for (ty = 1; ty < W_PROPS; ty++) for (i = 0; i < nW; i++) if (Wn[i].type == ty) {       /* in a fixed order, whichever is on top */
        int d, a = &Wn[i] == top() && !run, c = push(90000 + ty, x, y + 4, w - 4, 22, &d), nn = nW;
        if (a || d) { pressed(x, y + 4, w - 4, 22); if (a) dither(x + 2, y + 6, w - 8, 18, WHITE, FACE); } else raised(x, y + 4, w - 4, 22);
        icon(x + 4, y + 7, Wn[i].t_icon, 0, 0); bold = a; textf(x + 24, y + 8, w - 34, Wn[i].title, BLACK); bold = 0; x += w;
        if (c && nn == nW && !(top() && modal(top()->type))) { if (a && !replay) { Wn[i].min = 1; dirty = 1; } else raise_win(i); }
        break;
    } }
    if (run || kept) {
        int d, c = push(90050, x, y + 4, w - 4, 22, &d); char nm[40];
        cpy(nm, run ? wtitle : "DOS Prompt", sizeof nm); if (strstr(nm, " - ")) *strstr(nm, " - ") = 0;
        if (run || d) { pressed(x, y + 4, w - 4, 22); if (run) dither(x + 2, y + 6, w - 8, 18, WHITE, FACE); } else raised(x, y + 4, w - 4, 22);
        icon(x + 4, y + 7, I_PROMPT, 0, 0); bold = run; textf(x + 24, y + 8, w - 34, nm, BLACK); bold = 0; x += w;
        if (c && !replay && !(top() && modal(top()->type))) command(C_PROMPT);      /* (clicked while it was open: it's away now) */
    }
    if (rpress && on && mx > x && mx < SW - 104) menu(0, M_CTXTASK, mx, y, 1);
    frame(SW - 102, y + 4, 100, 22, SHADOW, WHITE); icon(SW - 96, y + 7, I_SPEAKER, 0, 0);
    if (in(SW - 98, y + 4, 22, 22) && press) { vol_open = !vol_open; press = 0; dirty = 1; }
    _dos_gettime(&t);
    if (set_24) sprintf(b, "%d:%02d", t.hour, t.minute); else sprintf(b, "%d:%02d %s", t.hour % 12 ? t.hour % 12 : 12, t.minute, t.hour < 12 ? "AM" : "PM");
    text(SW - 10 - textw(b), y + 8, b, BLACK);
}
static void vol_box(void)
{
    int x = SW - 190, y = SH - TASKH - 62, v = volume(-1), n; char b[20];
    clip(0, 0, SW, SH); on = 1;
    if (press && !in(x, y, 186, 60)) { vol_open = 0; dirty = 1; return; }
    raised(x, y, 186, 60); bold = 1; text(x + 10, y + 7, "Volume", BLACK); bold = 0;
    if (v < 0) { gray(x + 10, y + 32, "Only under vmdos"); return; }
    n = slider(91000, x + 14, y + 28, 130, v); if (n != v) volume(n);
    sprintf(b, "%d%%", n); text(x + 152, y + 32, b, BLACK);
    if (in(x, y, 186, 60)) press = 0;
}

static void draw_all(void)                      /* the picture, and what the mouse and keys do to it */
{
    int i, hot = -1, m = top() && modal(top()->type), menus = nP;
    if (down && drag && top()) {
        struct win *v = top();
        if (drag == 1) { v->x = MAX(60 - v->w, MIN(mx - dgx, SW - 40)); v->y = MAX(0, MIN(my - dgy, SH - TASKH - 24)); }
        else { v->w = MAX(280, MIN(mx + dgx, SW) - v->x); v->h = MAX(190, MIN(my + dgy, SH - TASKH) - v->y); }
    }
    if (!down && !release) held = -1;
    if (!down) drag = 0;
    if (nP) do_menus();
    else if (key == K_ESC && !m && !addr_on) { key = 0; }
    if (!nP && !menus && key == K_F10) { menu(0, M_START, 2, SH - TASKH + 2, 1); P[0].hot = 0; key = 0; }
    if (top() && !nP && !menus) {
        if (key == K_AF4 || (m && key == K_ESC)) { close_win(top()->type); key = 0; m = top() && modal(top()->type); }
        else if (m && key == K_TAB) { focus = nfields ? (focus + 1) % nfields : 0; caret = 999; sel_all = 1; key = 0; }
    } else if (!top() && key == K_AF4) { command(C_SHUT); key = 0; }
    if (press || rpress) status[0] = 0;
    menus = menus || nP;
    if (vol_open && !menus) { vol_box(); }                       /* first: it takes its clicks */
    if (!menus && !drag) for (i = nW - 1; i >= 0; i--) if (!Wn[i].min && mx >= Wn[i].x && mx < Wn[i].x + Wn[i].w && my >= Wn[i].y && my < Wn[i].y + Wn[i].h && my < SH - TASKH) { hot = i; break; }
    if (hot >= 0 && m && hot != nW - 1) hot = -2;
    if (hot >= 0 && (press || rpress) && &Wn[hot] != top()) { raise_win(hot); hot = nW - 1; }
    on = hot == -1 && !menus && !drag && !m && my < SH - TASKH;
    desktop();
    nfields = 0;
    for (i = 0; i < nW; i++) if (!Wn[i].min) { int n = nW; on = i == hot && !nP && !menus; draw_win(i); if (nW != n || quit) break; }
    taskbar(!menus && !drag && !m);
    if (vol_open) vol_box();
    if (nP) draw_menus();
    present(0, 0, SW, SH);
}

/* The screen, in the size set (or what suits the real one: the picture is
   scaled to it, and shrunk its letters lose lines), with the windows on it. */
static int set_screen(void)
{
    static const int mode[4] = { 0, 0x101, 0x103, 0x105 }; int i, m = mode[set_res];
    if (!m) {
        memset(&rm, 0, sizeof rm); rm.eax = 0x5656; rm.ebx = 4; rmint(0x2F);
        m = (rm.ebx & 0xFFFF) == 0x564D && (rm.eax & 0xFFFF) == 1 && ((rm.ecx & 0xFFFF) < 800 || (rm.edx & 0xFFFF) < 600) ? 0x101 : 0x103;
    }
    if (vesa_mode(m) && vesa_mode(0x103) && vesa_mode(0x101)) return -1;
    free(scr); free(shown);
    scr = malloc((u32)SW * SH); shown = malloc((u32)SW * SH);
    if (!scr || !shown) return -2;
    memset(shown, 0xFE, (u32)SW * SH);
    for (i = 0; i < 256; i++) dac(i, art_pal[i * 3], art_pal[i * 3 + 1], art_pal[i * 3 + 2]);
    desk_colors();
    return 0;
}
static void fit_windows(void)
{
    int i;
    for (i = 0; i < nW; i++) {
        struct win *v = &Wn[i];
        if (v->max) { v->x = v->y = 0; v->w = SW; v->h = SH - TASKH; }
        v->w = MIN(v->w, SW); v->h = MIN(v->h, SH - TASKH);
        v->x = MAX(60 - v->w, MIN(v->x, SW - 40)); v->y = MAX(0, MIN(v->y, SH - TASKH - 24));
        if (modal(v->type)) { v->x = (SW - v->w) / 2; v->y = (SH - TASKH - v->h) / 2; }
        if (modal(v->type) || v->type == W_SETTINGS) { v->x = MAX(0, MIN(v->x, SW - v->w)); v->y = MIN(v->y, SH - TASKH - v->h); }
    }
}

int main(int argc, char **argv)
{
    union REGS r; int i, last = -1, lsec = -1, k; struct dostime_t t; char st[96]; FILE *f; u32 tk = 0; u16 old24s, old24o;
    if (argc < 2 || stricmp(argv[1], "/B")) { puts("VMDESK: the vmdos desktop. DESK starts it."); return 0; }
    cpy(dir, argv[0], sizeof dir); *(char *)base(dir) = 0;
    r.x.eax = 0x100; r.x.ebx = 256; int386(0x31, &r, &r);
    if (r.x.cflag) { puts("VMDESK: no memory below 640 KB"); return 0; }
    lowseg = r.w.ax;
    window_ended();
    dos_window(0);
    load(); match(); mon_list();
    if (mon_w) {                                /* the monitor as it was left */
        for (i = 0; i < nmon; i++) if (i != mon_now && mon[i].w == mon_w && mon[i].h == mon_h && mon[i].hz == mon_hz) { if (mon_set(i)) mon_w = 0; mon_list(); break; }
    }
    if ((k = set_screen()) == -1) { r.x.eax = 3; int386(0x10, &r, &r); puts("VMDESK: the desktop needs a VESA 2.0 card (640x480, 256 colors, linear)"); return 0; }
    if (k) { r.x.eax = 3; int386(0x10, &r, &r); puts("VMDESK: not enough memory"); return 0; }
    LOW[1000] = 0xB0; LOW[1001] = 3; LOW[1002] = 0xCF;    /* an empty drive: "fail", not DOS's question under the picture (mov al, 3; iret) */
    r.x.eax = 0x200; r.x.ebx = 0x24; int386(0x31, &r, &r); old24s = r.w.cx; old24o = r.w.dx;
    r.x.eax = 0x201; r.x.ebx = 0x24; r.x.ecx = lowseg; r.x.edx = 1000; int386(0x31, &r, &r);
    mouse_init();
    sprintf(st, "%sDESK.WIN", dir);             /* the windows as they were when a game was started */
    if ((f = fopen(st, "rb"))) { if (fread(&nW, sizeof nW, 1, f) != 1 || nW < 0 || nW > MAXW || (int)fread(Wn, sizeof Wn[0], nW, f) != nW || !fread(fdir, sizeof fdir, 1, f)) { nW = 0; fdir[0] = 0; } else { int k; char d[80]; if (fread(&k, sizeof k, 1, f) == 1 && fread(d, sizeof d, 1, f) == 1 && k == 1 && !kept) { kept = 1; memcpy(kept_dir, d, sizeof d); } mines_keep(f, 0); } fclose(f); remove(st); for (i = 0; i < nW; i++) if (Wn[i].type == W_FILES) { int s = Wn[i].sel, c = Wn[i].scroll; read_dir(); if (s < nF) { Wn[i].sel = s; Wn[i].scroll = c; } } while (top() && modal(top()->type)) close_win(top()->type); }
    fit_windows();
    while (!quit) {
        int ev;
        if (new_mon >= 0 || (mon_back >= 0 && (!(top() && top()->type == W_KEEP) || ticks() < keep_t || ticks() - keep_t > 15 * 182 / 10))) {
            int back = new_mon < 0, to = back ? mon_back : new_mon, was = mon_now, e;
            new_mon = mon_back = -1; nP = 0; held = -1;
            if (top() && top()->type == W_KEEP) close_win(W_KEEP);
            if (to != was) {
                if (was < 0) was = nmon;        /* as the firmware had it: not one of them */
                e = mon_set(to); mon_list(); new_res = 1;
                if (e) msg(back ? "The monitor didn't go back. VMMOD, with the driver's name, shows why." : "The monitor couldn't be set to that. It is as it was.");
                else if (!back) { mon_back = was; keep_t = ticks(); open_win(W_KEEP, "Resolution", 400, 130, I_HELP); }
            }
        }
        if (new_res) {
            int ow = SW, oh = SH; new_res = 0; nP = 0; vol_open = 0; held = -1;
            if (set_screen()) { quit = 2; break; }
            mx = mx * SW / ow; my = my * SH / oh; fit_windows(); dirty = 1;
        }
        ev = input();
        wtitle[0] = 0; wfull = 0;                   /* (set by what is started in this round) */
        if (then_open) {                        /* 1 the Start menu, 2 Games, 3 Files, 4 Settings */
            if (then_open == 1) { menu(0, M_START, 2, SH - TASKH + 2, 1); dirty = 1; }
            else command(then_open == 2 ? C_GAMES : then_open == 3 ? C_FILES : C_SETTINGS);
            then_open = 0;
        }
        if (replay == 1 && down) replay = 0;    /* the button is still down: that's the click */
        if (replay) {
            mx = rep_x * SW >> 15; my = rep_y * SH >> 15; dirty = 1;
            if (replay == 1) { press = down = 1; } else { down = 0; release = 1; }
            replay = replay == 1 ? 2 : 3;
        }
        _dos_gettime(&t);
        if (mon_back >= 0 && t.second != lsec) { lsec = t.second; dirty = 1; }
        if (t.minute != last) { last = t.minute; dirty = 1; }
        if ((*(volatile u8 *)0x417 & 4) && key == K_ESC && !nP) key = K_F10;       /* Ctrl+Esc */
        if (ev == 1 || dirty || (ev == 2 && (down || nP))) { dirty = 0; draw_all(); }
        else if ((down && held >= 0) || (nP > 1 && ticks() != tk)) draw_all();  /* a scroll arrow kept down; a submenu's delay */
        if (replay == 3) replay = 0;
        tk = ticks();
        r.x.eax = 0x1680; int386(0x2F, &r, &r); if (!ev) { r.x.eax = 0; int386(0x28, &r, &r); }
    }
    if (quit == 1 && (f = fopen(st, "wb"))) { fwrite(&nW, sizeof nW, 1, f); fwrite(Wn, sizeof Wn[0], nW, f); fwrite(fdir, sizeof fdir, 1, f); fwrite(&kept, sizeof kept, 1, f); fwrite(kept_dir, sizeof kept_dir, 1, f); mines_keep(f, 1); fclose(f); }
    if (quit == 1 && wtitle[0]) {               /* what's to be seen around the window: no menu, no pointer */
        nP = 0; bar_open = -1; vol_open = 0; down = press = rpress = release = dbl = key = 0; held = -1; mx = my = -100;
        quit = 0; draw_all(); quit = 1;
        dos_window(wtitle);
    }
    r.x.eax = 0x201; r.x.ebx = 0x24; r.x.ecx = old24s; r.x.edx = old24o; int386(0x31, &r, &r);
    r.x.eax = 3; int386(0x10, &r, &r);
    return quit == 1 ? 1 : 0;
}
