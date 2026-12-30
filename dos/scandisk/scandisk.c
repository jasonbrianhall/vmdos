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
#define APP "SCANDISK"
#include "fatvol.h"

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
    if (!o_check && out_on_target()) fatal("The output of SCANDISK cannot be saved on the drive being repaired. Send it to another drive, or use /CHECKONLY.");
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
