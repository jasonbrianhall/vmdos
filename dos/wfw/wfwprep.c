/* WFWPREP: gets Windows (for Workgroups) 3.11 ready to start on FreeDOS.
     WFWPREP dir     dir\SYSTEM.INI, [386Enh]: InDOSPolling=TRUE; ifsmgr.386,
                     vcache.386 and vshare.386 (they know MS-DOS's insides) and
                     32-bit disk access off. The first time, a copy: SYSTEM.VMD.
                     DOS then says it is 6.22 (FreeDOS: INT 21h AX=33FCh)
     WFWPREP /V dir  DOS says what it said before
     WFWPREP /U dir  the lines it turned off (;FD;...) on again
     WFWPREP /S dir  dir\SETUP.INF (Windows' own Setup, copied to a disk that
                     can be written): "FreeDOS (vmdos)" in its list of
                     computers, right after "MS-DOS System" and the same but
                     for InDOSPolling=TRUE. The file as it was: SETUP.VMD
     WFWPREP /C      is all there that Windows needs? (errorlevel 1: no)
     WFWPREP /F      SMARTDRV, which Windows' Setup puts into C:\AUTOEXEC.BAT,
                     behind a REM. The file as it was: AUTOEXEC.VMD
   Build: wcl -ms -q -fe=WFWPREP.EXE wfwprep.c */
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <dos.h>
#include <io.h>

static char ini[128], bak[128], tmp[128], line[1024], low[1024];

static int freedos(void) { union REGS r; r.x.ax = 0x3000; intdos(&r, &r); return r.h.bh == 0xFD; }
static void version(int maj, int min)
{
    union REGS r;
    if (!freedos()) return;                               /* vmdos's own shell: 33FCh is not its */
    r.x.ax = 0x33FC; r.h.bl = maj; r.h.bh = min; intdos(&r, &r);
}
/* the line in lower case, without blanks */
static void squeeze(void)
{
    char *d = low; const char *s = line;
    for (; *s && *s != '\n' && *s != '\r'; s++) if (*s != ' ' && *s != '\t') *d++ = (char)tolower(*s);
    *d = 0;
}
static int off_limits(void)
{
    static const char *n[] = { "ifsmgr.386", "vcache.386", "vshare.386" };
    int i; const char *p;
    if (strncmp(low, "device=", 7)) return 0;
    for (i = 0; i < 3; i++) if ((p = strstr(low, n[i])) != 0 && (p[-1] == '=' || p[-1] == '\\')) return 1;
    return 0;
}
static int copy(const char *from, const char *to)
{
    static char b[2048]; int n, ok = 1;
    FILE *i = fopen(from, "rb"), *o = i ? fopen(to, "wb") : 0;
    if (!o) { if (i) fclose(i); return 0; }
    while ((n = fread(b, 1, sizeof b, i)) > 0) if (fwrite(b, 1, n, o) != n) ok = 0;
    fclose(i); if (fclose(o)) ok = 0;
    return ok;
}
/* SETUP.INF: a computer is a line of [machine]: name = "what the list says",
   its drivers..., and as the 11th field a section of lines for SYSTEM.INI */
#define ENTRY "vmdos_freedos"
static int setup_inf(const char *dir)
{
    FILE *i, *o; int in = 0, done = 0, there = 0, e; char *q, *z;
    sprintf(ini, "%s\\SETUP.INF", dir); sprintf(bak, "%s\\SETUP.VMD", dir); sprintf(tmp, "%s\\SETUP.VM$", dir);
    if (!(i = fopen(ini, "rb"))) { printf("No %s: give the folder with Windows' SETUP.EXE.\n", ini); return 1; }
    if (!(o = fopen(tmp, "wb"))) { fclose(i); printf("Can't write to %s: copy Setup's disks to a folder first.\n", dir); return 1; }
    while (fgets(line, sizeof line, i)) {
        squeeze();
        if (!strncmp(low, ENTRY, sizeof ENTRY - 1)) there = 1;
        if (low[0] == '[') {
            in = !strcmp(low, "[machine]");
            if (in) fputs("[vmdos_cookz]\r\nsystem.ini,386enh,\"InDOSPolling=TRUE\"\r\n\r\n", o);
        }
        fputs(line, o);
        if (in && !done && !strncmp(low, "ibm_compatible=", 15) && (q = strchr(line, '"')) != 0 && (q = strchr(q + 1, '"')) != 0) {
            int commas = 0;
            for (z = q; *z && *z != '\r' && *z != '\n' && *z != ';'; z++) if (*z == ',') commas++;
            while (z > q && (z[-1] == ' ' || z[-1] == '\t')) z--;
            *z = 0;
            if (commas == 9 || (commas == 10 && z[-1] == ',')) {
                fprintf(o, ENTRY "    = \"FreeDOS (vmdos)\"%s%svmdos_cookz\r\n", q + 1, commas == 9 ? "," : "");
                done = 1;
            }
        }
    }
    e = ferror(o) || ferror(i); fclose(i); if (fclose(o)) e = 1;
    if (there) { remove(tmp); printf("%s has FreeDOS already.\n", ini); return 0; }
    if (e || !done) { remove(tmp); printf(e ? "Disk full? %s is as it was.\n" : "%s isn't as expected; nothing changed.\n", ini); return 1; }
    if ((access(bak, 0) && !copy(ini, bak)) || !copy(tmp, ini)) { if (!access(bak, 0)) copy(bak, ini); remove(tmp); printf("Can't write %s.\n", ini); return 1; }
    remove(tmp);
    printf("%s: FreeDOS (vmdos) is in the list of computers.\n", ini);
    return 0;
}
/* Microsoft's disk cache (INT 2Fh AX=4A10h): on FreeDOS, Windows then doesn't
   find KRNL386.EXE. fn 0: is it there? 1: what it holds, to the disk */
static int smartdrv(int fn)
{
    union REGS r;
    r.x.ax = 0x4A10; r.x.bx = fn; r.x.cx = 0xEBAB; int86(0x2F, &r, &r);
    return r.x.ax == 0xBABE;
}
static int no_smartdrv(void)
{
    static const char au[] = "C:\\AUTOEXEC.BAT", old[] = "C:\\AUTOEXEC.VMD", nw[] = "C:\\AUTOEXEC.VM$";
    FILE *i = fopen(au, "rb"), *o; int n = 0, e;
    if (!i) { printf("No %s.\n", au); return 1; }
    if (!(o = fopen(nw, "wb"))) { fclose(i); printf("Can't write to C:.\n"); return 1; }
    while (fgets(line, sizeof line, i)) {
        squeeze();
        if (strstr(low, "smartdrv") && strncmp(low, "rem", 3)) { fputs("REM ", o); n++; }
        fputs(line, o);
    }
    e = ferror(i) || ferror(o); fclose(i); if (fclose(o)) e = 1;
    if (e || (n && ((access(old, 0) && !copy(au, old)) || !copy(nw, au)))) { remove(nw); printf("Can't change %s.\n", au); return 1; }
    remove(nw);
    if (smartdrv(0)) smartdrv(1);
    if (n) printf("%s: SMARTDRV is off. Now restart, then type C:\\WFW\\WFW\n", au);
    else printf("%s has no SMARTDRV line.%s\n", au, smartdrv(0) ? " Something else loads it: look in C:\\FDCONFIG.SYS." : "");
    return 0;
}
static int check(void)
{
    union REGS r; struct SREGS g; int bad = 0;
    segread(&g); r.x.ax = 0x1607; r.x.bx = 0x15; r.x.cx = 0; r.x.dx = 0;      /* DOSMGR: is it there? */
    int86x(0x2F, &r, &r, &g);
    if (r.x.dx == 0) { printf("WFW: this KERNEL.SYS can't run Windows. Run C:\\WFW\\INSTALL, then restart.\n"); bad = 1; }
    r.x.ax = 0x1000; int86(0x2F, &r, &r);
    if (r.h.al != 0xFF) { printf("WFW: SHARE isn't loaded, and Windows crashes without it.\n"); bad = 1; }
    if (smartdrv(0)) { printf("WFW: SMARTDRV is loaded (Windows' Setup adds it to AUTOEXEC.BAT). Windows can't\n     start with it on FreeDOS. Type C:\\WFW\\WFW /F to turn it off, then restart.\n"); bad = 1; }
    if (bad) version(7, 10);
    return bad;
}
int main(int c, char **v)
{
    FILE *i, *o; int in = 0, seen = 0, changes = 0, e, whole = 1; const char *dir = "C:\\WINDOWS"; char op = 0;
    for (e = 1; e < c; e++) if (v[e][0] == '/') op = (char)toupper(v[e][1]); else dir = v[e];
    if (op == 'C') return check();
    if (op == 'F') return no_smartdrv();
    if (op == 'V') { version(7, 10); return 0; }
    if (strlen(dir) > 100) return 1;
    if (op == 'S') return setup_inf(dir);
    sprintf(ini, "%s\\SYSTEM.INI", dir); sprintf(bak, "%s\\SYSTEM.VMD", dir); sprintf(tmp, "%s\\SYSTEM.VM$", dir);
    if (!(i = fopen(ini, "rb"))) { printf("No %s: where is Windows? WFW C:\\DIR\n", ini); return 1; }
    if (!(o = fopen(tmp, "wb"))) { fclose(i); printf("Can't write to %s.\n", dir); return 1; }
    while (fgets(line, sizeof line, i)) {
        squeeze();
        if (!whole) { fputs(line, o); whole = strchr(line, '\n') != 0; continue; }   /* a very long line's rest */
        whole = strchr(line, '\n') != 0;
        if (op == 'U') {
            if (!strncmp(line, ";FD;", 4)) { fputs(line + 4, o); changes++; } else fputs(line, o);
            continue;
        }
        if (low[0] == '[') {
            in = !strcmp(low, "[386enh]");
            fputs(line, o);
            if (in && !seen) {                            /* ours come first: Windows takes the first */
                if (!whole) fputs("\r\n", o);
                seen = 1;
                if (!fgets(line, sizeof line, i)) line[0] = 0;
                squeeze();
                if (strcmp(low, "indospolling=true")) { fputs("InDOSPolling=TRUE\r\n", o); changes++; }
                if (!line[0]) break;
                whole = strchr(line, '\n') != 0;
                if (low[0] == '[') { in = 0; fputs(line, o); continue; }
            } else continue;
        }
        if (in && strcmp(low, "indospolling=true") && !strncmp(low, "indospolling=", 13)) { fputs(";FD;", o); changes++; }
        else if (in && (off_limits() || !strcmp(low, "32bitdiskaccess=on") || !strcmp(low, "32bitdiskaccess=true"))) { fputs(";FD;", o); changes++; }
        fputs(line, o);
    }
    if (!seen && op != 'U') { fputs("\r\n[386Enh]\r\nInDOSPolling=TRUE\r\n", o); changes++; }
    e = ferror(o) || ferror(i); fclose(i); if (fclose(o)) e = 1;
    if (e) { remove(tmp); printf("Disk full? %s is as it was.\n", ini); return 1; }
    if (changes) {
        if (access(bak, 0) && !copy(ini, bak)) { remove(tmp); printf("Can't save %s; nothing changed.\n", bak); return 1; }
        if (!copy(tmp, ini)) { copy(bak, ini); remove(tmp); printf("Can't write %s.\n", ini); return 1; }
        printf("%s: %d line%s %s.\n", ini, changes, changes == 1 ? "" : "s", op == 'U' ? "back as before" : "changed for FreeDOS (WFW /U: back)");
    }
    remove(tmp);
    if (op != 'U') version(6, 22);
    return 0;
}
