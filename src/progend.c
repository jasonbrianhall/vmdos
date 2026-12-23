/* Ending the program that runs in DOS's window, when the window's close box
   is clicked (video.c win_leave; DESK's DOS Prompt, games).

   DOS has no way to end a program from outside, so the program is made to
   end itself: at a point where DOS can take it, the guest goes on in a few
   bytes of code in the program's own PSP that reset the mouse driver and
   call INT 21h AH=4Ch. DOS then closes its files, frees its memory and goes
   back to the program that started it. A DPMI client (DOS/4GW, DJGPP ...)
   is dropped by the host first (dpmi_end_client).

   What a program undoes itself when it quits is undone here: the interrupt
   vectors and IRQ masks as they were when it was started (prog_exec), the
   timer, sound, and the XMS and EMS blocks taken since.

   If its parent isn't the window's shell, that is ended next, and so on;
   the shell then gets its EXIT or Enter typed (video_window_int16). */
#include "kernel.h"

int video_window_ending(u32 *sda);              /* video.c: the box was clicked, 1: a program runs, -1: the shell */
u32 video_window_sda(void);
void video_window_end_failed(void);
int dpmi_end_client(u16 psp, int to_pm);      /* dpmi.c */
struct regs *dpmi_resume_rm(struct regs *rm);
void xms_mark(u32 *m);
void xms_free_since(const u32 *m);
void ems_mark(u32 *m);
void ems_free_since(const u32 *m);
u16 vpic_masks(void);
int vpic_idle(void);
void vdev_prog_ended(u16 masks);
void cdaudio_stop(void);
void sb_out_stop(void);
void gus_stop(void);
void opl_silence(void);
void gm_reset(void);
void mouse_restart(void);
extern int kdos_on;
int kdos_waiting(void);                         /* kdos/glue.cpp: its calls that wait for the guest */

/* How things were when program psp started another (INT 21h AH=4Bh). */
#define DEPTH 8
static struct mark { u16 psp, masks; u32 xms[2], ems[8]; u32 ivt[256]; } marks[DEPTH];
static int nmarks;
static int kdos_level;                          /* the least kdos_waiting() at an INT 21h in this window, the programs' own: more is DOS at work */
static u32 key_polls;                           /* INT 16h with no key since the last INT 21h or INT 13h */

static int desk_starts;                         /* the window's programs are done: DESK.BAT starts the desktop again */

/* The program INT 21h AX=4B00h names (DS:DX): the desktop? */
static int is_desk(struct regs *r)
{
    static const char name[] = "VMDESK.EXE";
    u32 a = LIN(r->v86_ds, DX(r));
    int n = 0, m = sizeof name - 1;
    while (n < 128 && rd8(a + n)) n++;
    if (n < m) return 0;
    for (int i = 0; i < m; i++) {
        u8 c = rd8(a + n - m + i);
        if (c >= 'a' && c <= 'z') c -= 32;
        if (c != name[i]) return 0;
    }
    return 1;
}

void prog_disk(void) { key_polls = 0; }
void prog_no_key(void) { key_polls++; }

/* INT 21h, before DOS has it (v86.c do_int). 1: the guest goes on elsewhere. */
static int key_given;                           /* shell=kernel: the call that waited for a key got one */
static int prog_end(u32 sda, int to_pm);
int prog_int21(struct regs *r)
{
    u32 sda = video_window_sda();
    key_polls = 0;
    if (kdos_on && kdos_waiting() < kdos_level) kdos_level = kdos_waiting();
    if (key_given && sda && kdos_waiting() <= kdos_level) {
        key_given = 0;
        if (video_window_ending(&sda) > 0 && prog_end(sda, 0)) return 1;
    }
    if (!sda || AX(r) != 0x4B00) return 0;
    desk_starts = is_desk(r);
    u16 psp = rd16(sda + 0x10);
    int i = 0;
    while (i < nmarks && marks[i].psp != psp) i++;
    if (i && i == nmarks && rd16(((u32)psp << 4) + 0x16) == psp) i = 0;   /* a shell: nothing older counts */
    if (i == DEPTH) return 0;                   /* (its children: as marks[0]) */
    nmarks = i + 1;
    marks[i].psp = psp;
    marks[i].masks = vpic_masks();
    xms_mark(marks[i].xms);
    ems_mark(marks[i].ems);
    memcpy(marks[i].ivt, gptr(0), sizeof marks[i].ivt);
    return 0;
}
void prog_forget(void) { nmarks = desk_starts = key_given = 0; kdos_level = 1000; }          /* a new window */

/* DOS waits for a key for the program: inside INT 21h, but with nothing of
   its own half done. (One look for a key isn't that: DOS looks for Ctrl+C
   as other calls start.) */
static int waits_for_key(void) { return key_polls >= 8; }

/* shell=kernel: its INT 21h is C++ code waiting on a stack of its own, so
   the program can't be ended inside it. The call gets an Enter, and the
   program is ended at its next one, before DOS does it. (INT 16h) */
int prog_wants_key(void)
{
    u32 sda;
    return key_given = kdos_on && !desk_starts && video_window_ending(&sda) > 0 && kdos_waiting() > kdos_level && waits_for_key();
}

/* The click, or the last program ended, or the shell last seen; whether
   one has been. */
static u32 since;
static int trying, ended;

/* The guest was interrupted, or trapped, and is about to go on (v86.c): not
   timer ticks alone, a program that waits for keys is in vmdos's own idle
   wait at nearly all of those. to_pm: in protected mode. 1: it goes on
   elsewhere (dpmi_take_switch has the frame). */
int prog_end_poll(int to_pm)
{
    u32 sda;
    int e = desk_starts ? 0 : video_window_ending(&sda);
    if (!e) { trying = ended = key_given = 0; return 0; }
    if (e < 0) { trying = ended = 1; since = ticks; return 0; }
    if (!trying) { trying = 1; ended = 0; since = ticks; }
    u32 t = ticks - since;
    /* After the first: the batch file's own short commands (VMSPEED,
       VMSB) finish by themselves, a parent may be quitting, and COMMAND.COM
       on its way out (EXIT) has its real parent back, so isn't a shell. */
    if (ended && t < 500) return 0;
    if (t >= (ended ? 3500u : 3000u)) {
        kprintf("window: the program (PSP %04x) can't be ended now: InDOS %u, error mode %u, DOS calls waiting %d (%d)\n", rd16(sda + 0x10), rd8(sda + 1), rd8(sda), kdos_on ? kdos_waiting() : 0, kdos_level);
        video_window_end_failed();
        trying = ended = 0;
        return 0;
    }
    if (kdos_on ? kdos_waiting() > kdos_level : rd8(sda) || (rd8(sda + 1) && !waits_for_key())) return 0;
    if (!vpic_idle() && t < (ended ? 1000u : 500u)) return 0;   /* an interrupt handler: let it finish, unless it hangs */
    return prog_end(sda, to_pm);
}

/* Here, DOS can take it: the running program ends. 0: not now. */
static int prog_end(u32 sda, int to_pm)
{
    u16 psp = rd16(sda + 0x10);
    u32 p = (u32)psp << 4;
    if (psp < 0x50 || psp >= 0xA000 || rd16(p) != 0x20CD) return 0;
    if (!dpmi_end_client(psp, to_pm)) return 0;

    /* Its memory, from the block's header: the stack goes at its end. */
    u32 size = 0x100;
    u8 z = rd8(p - 16);
    if ((z == 'M' || z == 'Z') && rd16(p - 15) == psp) size = (u32)rd16(p - 13) << 4;
    if (size > 0x2000) size = 0x2000;
    if (size < 0x100) size = 0x100;

    u16 parent = rd16(p + 0x16);
    int m = 0;
    for (int i = 0; i < nmarks; i++) if (marks[i].psp == parent) m = i;
    kprintf("window: closed: ending the program (PSP %04x, parent %04x)\n", psp, parent);
    rlock_take(&sound_lock);                    /* the helper CPU's render */
    cdaudio_stop();
    sb_out_stop();
    gus_stop();
    opl_silence();
    gm_reset();
    rlock_drop(&sound_lock);
    if (nmarks) {
        memcpy(gptr(0), marks[m].ivt, sizeof marks[m].ivt);
        xms_free_since(marks[m].xms);
        ems_free_since(marks[m].ems);
    }
    vdev_prog_ended(nmarks ? marks[m].masks : vpic_masks());
    mouse_restart();
    wr16(0x41A, rd16(0x41C));                   /* keys typed for it */
    if (!kdos_on) wr8(sda + 1, 0);              /* out of the call that waited for a key */
    key_polls = 0;

    static const u8 bye[] = {
        0x31, 0xC0, 0xCD, 0x33,                 /* xor ax, ax; int 33h: a mouse driver's event handler gone */
        0xB8, 0x03, 0x00, 0xCD, 0x10,           /* mov ax, 3; int 10h: the text screen */
        0xB8, 0xFF, 0x4C, 0xCD, 0x21,           /* mov ax, 4CFFh; int 21h */
    };
    int graphics = rd8(0x449) != 3 || video_mode != 3;
    u32 at = p + 0x5C;                          /* the PSP's FCBs */
    for (u32 i = 0; i < sizeof bye; i++) wr8(at + i, !graphics && i >= 4 && i < 9 ? 0x90 : bye[i]);
    static struct regs n;
    memset(&n, 0, sizeof n);
    n.eflags = EFL_VM | EFL_IF | 2;
    n.cs = n.ss = n.v86_ds = n.v86_es = psp;
    n.eip = 0x5C;
    n.esp = size;
    dpmi_resume_rm(&n);
    ended = trying = 1;
    key_given = 0;
    since = ticks;
    return 1;
}
