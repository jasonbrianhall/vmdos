/* Drive letters with nothing in them don't exist, for FreeDOS: VMHD's
   letters without a partition and the CD drives without a disc. DOS has
   had them since boot (VMHD.SYS and SHSUCDX took them), and each use of an
   empty one stopped at "drive not ready: Abort, Ignore, Retry, Fail".

   DOS knows a letter by the flags of its entry in the current directory
   structure (CDS): neither "physical" nor "network", and it is "Invalid
   drive". So an empty drive's flags are put aside and MARK is there
   instead, until something is put in it. MARK also says that the letter
   is taken (fs9p.cpp, dos/subst.asm), and SHSUCDX, which looks for free
   letters, gets to see the real flags (nodrive_show_all, cd.c).

   Letters come back at once. They go only while COMMAND.COM itself runs
   (or when VMHD or VMCD empties the drive): a game that waits for its next
   disc keeps the drive it started from, "not ready" meanwhile, as on any
   PC. When it was the current drive, C: is then.

   VMHD.SYS and VMCD.SYS tell where DOS's tables are (INT 2Fh AX=5647h
   BX=5). shell=kernel's DOS has no such table: cdrom_vmdos.cpp does this
   there. */
#include "kernel.h"

#define MARK      0x0001                  /* no flag of DOS's */
#define F_PHYS    0x4000                  /* a block device's drive (VMHD) */
#define F_CD      0xC080                  /* SHSUCDX's */
#define CDS_SIZE  0x58
#define CDS_FLAGS 0x43
#define MAX_CD    16

int cd_unit_count(void);
int cd_unit_empty(int unit);
int cd_look(int all);
void cd_look_forget(void);
int hv_guest_pe(void);
int hd_unit_empty(int drive);

static u32 lol, sda;                      /* DOS's list of lists and swappable data area (linear), 0: not known */
static u16 cd_drv;                        /* VMCD.SYS's segment, 0: not asked anything yet */
static u8 cd_last;                        /* its last letter as we saw it (1 = A:), for cd_dr */
static u8 cd_dr[MAX_CD];                  /* each CD unit's drive + 1, 0: no letter */
static u16 saved[26];                     /* a hidden drive's flags */

static int pe;                            /* VMHV: the guest's CR0.PE as its DOS started (JEMM386: 1) */

/* DOS starts again, or another one: nothing is known of it. */
void nodrive_reset(void) { cd_look_forget(); lol = sda = 0; cd_drv = 0; cd_last = 0; memset(cd_dr, 0, sizeof cd_dr); }

void nodrive_dos(u32 lol_, u32 sda_)
{
    lol = lol_;
    sda = sda_;
    pe = hv_guest_pe();
}
void nodrive_cd_driver(u16 seg) { cd_drv = seg; }

/* Drive dr's CDS entry, 0 when that isn't what is there. */
static u32 cds_of(int dr)
{
    if (!lol || dr < 2 || dr >= 26 || dr >= rd8(lol + 0x21)) return 0;
    u32 c = LIN(rd16(lol + 0x18), rd16(lol + 0x16)) + (u32)dr * CDS_SIZE;
    if (c < 0x500 || c + CDS_SIZE > GUEST_TOP) return 0;
    u8 b = rd8(c + 2);                    /* (SHSUCDX leaves a path of just "F:") */
    return rd8(c) == 'A' + dr && rd8(c + 1) == ':' && (b == '\\' || !b) ? c : 0;
}

static void show(int dr)
{
    u32 c = cds_of(dr);
    if (!c || rd16(c + CDS_FLAGS) != MARK) return;
    wr8(c + 3, 0);                        /* in its root: the folder was another disk's */
    if (saved[dr] == F_PHYS) wr16(c + 0x49, 0xFFFF);
    wr16(c + CDS_FLAGS, saved[dr]);
    dbg(1, "nodrive: %c: is there\n", 'A' + dr);
}
static void hide(int dr, u16 kind)
{
    u32 c = cds_of(dr);
    if (!c || rd16(c + CDS_FLAGS) != kind) return;
    if (rd8(sda + 0x16) == dr) {          /* the current drive: C: then (A: without one) */
        u32 h = cds_of(2);
        wr8(sda + 0x16, h && (rd16(h + CDS_FLAGS) & 0xC000) ? 2 : 0);
    }
    saved[dr] = kind;
    wr16(c + CDS_FLAGS, MARK);
    dbg(1, "nodrive: %c: is empty: gone\n", 'A' + dr);
}

/* All of them again (SHSUCDX looks for letters; Windows starts, and goes
   by what it finds then). */
void nodrive_show_all(void)
{
    for (int dr = 2; dr < 26; dr++) show(dr);
    cd_last = 0;                          /* the CD drives' letters may change */
}

/* COMMAND.COM runs, no program: its PSP is its own parent. */
static int at_shell(void)
{
    if (!lol || !sda) return 0;
    u32 p = rd16(sda + 0x10);
    return p && rd16(p * 16) == 0x20CD && rd16(p * 16 + 0x16) == p;
}

/* SHSUCDX gave VMCD.SYS's units free letters in order; the last one is in
   the driver's header. So the last n CD drives up to it. */
static void cd_letters(void)
{
    u8 f = cd_drv ? rd8(cd_drv * 16u + 20) : 0;
    if (!f || f == cd_last) return;
    int u = cd_unit_count();
    if (u > MAX_CD) return;
    memset(cd_dr, 0, sizeof cd_dr);
    for (int dr = f - 1; dr >= 2 && u > 0; dr--) {
        u32 c = cds_of(dr);
        if (c && (rd16(c + CDS_FLAGS) == F_CD || (rd16(c + CDS_FLAGS) == MARK && saved[dr] == F_CD))) cd_dr[--u] = (u8)(dr + 1);
    }
    cd_last = f;
}

/* Every drive as it is now. may_hide 0: only those that came back, 1: empty
   ones go if it's COMMAND.COM that runs, 2: they go (VMHD.COM, VMCD.COM). */
void nodrive_update(int may_hide)
{
    if (!lol) return;
    int sh = at_shell();
    if (sh) cd_letters();
    if (!sh && may_hide == 1) may_hide = 0;
    for (int dr = 2; dr < 26; dr++) {
        int e = hd_unit_empty(dr);
        if (e == 0) show(dr);
        else if (e == 1 && may_hide) hide(dr, F_PHYS);
    }
    for (int u = 0; u < MAX_CD; u++) {
        if (!cd_dr[u]) continue;
        if (!cd_unit_empty(u)) show(cd_dr[u] - 1);
        else if (may_hide) hide(cd_dr[u] - 1, F_CD);
    }
}

/* From the timer (v86.c, hv.c), no disk request under way. In VMHV, Windows
   (menu choice 3: protected mode where DOS had real mode) works on copies of
   DOS's tables: nothing goes then. */
void nodrive_tick(void)
{
    static u32 last;
    if (!lol || ticks - last < 100) return;
    last = ticks;
    nodrive_update(hv_guest_pe() == pe);
}

/* Before an INT 21h: the real CD drives are asked whether a disc went in or
   out, every 2 s at most; while a program runs only the empty ones, which it
   may be waiting for. A drive that is slow to answer is asked less often. */
void nodrive_int21(void)
{
    static u32 last, wait;
    if (!lol || !cd_drv || ticks - last < wait) return;
    u32 t = ticks;
    int real = cd_look(at_shell());
    last = ticks;
    wait = 2000 + (last - t) * 30;
    if (real) nodrive_update(1);
}
