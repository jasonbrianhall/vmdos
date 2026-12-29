/* SAVEAS.EXE: the file calls a Windows program's Save As goes through, with
   SHARE loaded: is there one that DOS refuses? Windows 3.11 on FreeDOS said
   "create but no modify privileges" there.
   Build: wcl -ms -q -fe=SAVEAS.EXE saveas.c */
#include <stdio.h>
#include <dos.h>
#include <string.h>
static int bad, tests;
static unsigned call(unsigned ax, unsigned bx, unsigned cx, const char *p, unsigned *err)
{
    union REGS r; struct SREGS s;
    segread(&s);
    r.x.ax = ax; r.x.bx = bx; r.x.cx = cx; r.x.dx = (unsigned)p;
    int86x(0x21, &r, &r, &s);
    *err = r.x.cflag ? r.x.ax : 0;
    return r.x.ax;
}
static unsigned ext(const char *p, unsigned mode, unsigned act, unsigned *err)     /* 6C00h */
{
    union REGS r; struct SREGS s;
    segread(&s);
    r.x.ax = 0x6C00; r.x.bx = mode; r.x.cx = 0; r.x.dx = act; r.x.si = (unsigned)p;
    int86x(0x21, &r, &r, &s);
    *err = r.x.cflag ? r.x.ax : 0;
    return r.x.ax;
}
static void ok(const char *what, unsigned e, unsigned want)
{
    tests++;
    if (e != want) { bad++; printf("BAD: %s: error %u, not %u\n", what, e, want); }
}
int main(void)
{
    static const char *f = "NEWFILE.TXT", *g = "OTHER.TXT";
    unsigned e, h, h2, m, i; char t[40];
    call(0x4100, 0, 0, f, &e); call(0x4100, 0, 0, g, &e);
    for (i = 0; i < 3; i++) {
        /* does it exist? make it, close it, open it again in every mode, write, delete */
        call(0x3D00, 0, 0, f, &e); ok("open what isn't there", e, 2);
        if (i == 2) h = ext(f, 0x4002, 0x12, &e);
        else h = call(i ? 0x5B00 : 0x3C00, 0, 0, f, &e);
        ok("create", e, 0);
        call(0x4000, h, 5, "hello", &e); ok("write", e, 0);
        call(0x3E00, h, 0, 0, &e); ok("close", e, 0);
        for (m = 0; m < 0x50; m++) {
            if ((m & 15) > 2) continue;
            h = call(0x3D00 | m, 0, 0, f, &e); sprintf(t, "open again, mode %02x", m); ok(t, e, 0);
            if (e) continue;
            if (m & 3) { call(0x4000, h, 5, "again", &e); ok("write again", e, 0); }
            call(0x3E00, h, 0, 0, &e); ok("close again", e, 0);
        }
        call(0x4300, 0, 0, f, &e); ok("attributes", e, 0);
        call(0x4301, 0, 0x20, f, &e); ok("set attributes", e, 0);
        h = call(0x3C00, 0, 0, f, &e); ok("create over it", e, 0);
        call(0x3E00, h, 0, 0, &e);
        call(0x4100, 0, 0, f, &e); ok("delete", e, 0);
    }
    /* as SHARE has it: what is open elsewhere, denied or not */
    h = call(0x3C00, 0, 0, f, &e); call(0x3E00, h, 0, 0, &e);
    h = call(0x3D12, 0, 0, f, &e); ok("open, deny all", e, 0);
    h2 = call(0x3D42, 0, 0, f, &e); ok("open what is denied", e, 5 * (e == 5) + 32 * (e != 5));
    call(0x3E00, h, 0, 0, &e);
    h = call(0x3D42, 0, 0, f, &e); ok("open, deny none", e, 0);
    h2 = call(0x3D42, 0, 0, f, &e); ok("open it twice", e, 0);
    call(0x3E00, h2, 0, 0, &e); call(0x3E00, h, 0, 0, &e); ok("close both", e, 0);
    {
        union REGS r; struct SREGS s;                   /* rename, as an editor's backup */
        segread(&s); s.es = s.ds;
        r.x.ax = 0x5600; r.x.dx = (unsigned)f; r.x.di = (unsigned)g;
        int86x(0x21, &r, &r, &s); ok("rename", r.x.cflag ? r.x.ax : 0, 0);
    }
    call(0x4100, 0, 0, g, &e); ok("delete renamed", e, 0);
    printf("SAVEAS: %d calls, %d BAD\n", tests, bad);
    return bad != 0;
}
