/* kdos: the DOS kernel and shell of DOSBox-X, running in the monitor
   (shell=kernel on the kernel command line) instead of FreeDOS in the
   guest. This file is its side of the monitor, in the monitor's C; the
   DOSBox-X code and its glue are C++ (src/kdos/).

   How it runs: DOSBox-X marks its callbacks in guest code with the
   4-byte opcode FE 38 nn nn, which a real CPU doesn't have. In virtual-8086
   mode that is an invalid-opcode fault, so the monitor's #UD handler
   (v86.c) calls kdos_ud, which runs callback nn's C++ handler (glue.cpp).
   Everything else the guest runs natively, as under FreeDOS: programs,
   the BIOS, interrupt handlers. */
#include "kernel.h"

int kdos_on;                                   /* shell=kernel: no FreeDOS */
static int kh_depth;                           /* in one of kdos's callbacks */

/* The PC restarting or off, or DOS again (cpu.c, acpi.c, bios.c, hv.c): the
   shell's EXT4 drives' journals stopped (gone: unmounted too), so Linux finds
   them clean; not from the middle of a kdos call (a timer tick's reboot):
   lwext4 isn't reentrant, Linux replays the journal then. */
void kdos_ext4_down(int gone);
void kdos_ext4_resume(void);
void kh_ext4_down(int gone)
{
    if (!kdos_on) return;
    if (kh_depth) { kprintf("EXT4: in the middle of a DOS call: the drives' journals left for Linux to replay\n"); return; }
    kdos_ext4_down(gone);
}
void kh_ext4_resume(void) { if (kdos_on && !kh_depth) kdos_ext4_resume(); }
struct regs;
struct regs *kdos_trap(struct regs *r);        /* glue.cpp */

/* VMDOSNET (INT 2Fh AX=5652h): fs9p puts a share in a drive letter, which
   for DOSBox-X's DOS also needs a drive of its own (redir_drive.cpp) */
void fs9p_api(struct regs *r);
void kdos_net_mounted(int dr);
void kdos_net_unmounted(int dr);
int kdos_cd_letter(int l);
void kdos_fs9p_api(struct regs *r)
{
    u16 fn = BX(r);
    int dr = fn == 1 ? rd8(LIN(r->v86_es, DI(r)) + 8) : DL(r);
    if (kdos_on && fn == 1 && kdos_cd_letter(dr)) { AX(r) = 3; return; }   /* a CD drive's letter */
    fs9p_api(r);
    if (!kdos_on || AX(r)) return;
    if (fn == 1) kdos_net_mounted(dr);
    if (fn == 2) kdos_net_unmounted(dr);
}

/* #UD in the guest: one of DOSBox-X's callbacks? (1: handled) */
int kdos_ud(struct regs *r)
{
    if (!kdos_on) return 0;
    u32 a = LIN(r->cs, IP(r));
    if (rd8(a) != 0xFE || rd8(a + 1) != 0x38) return 0;
    kh_depth++;
    kdos_trap(r);
    kh_depth--;
    return 1;
}

int kdos_wanted(void)
{
    const char *s = strstr(cmdline, "shell=kernel");
    return s && (s == cmdline || s[-1] == ' ');
}

/* ---- what glue.cpp needs from the monitor, as plain C ---- */
void kh_log(const char *s) { kprintf("%s", s); }
void kh_panic(const char *s) { panic("kdos: %s", s); }

/* kdos started again (VMHV's VM, a restart there): its memory as at its
   first start, with no more taken from the monitor. Its initialized data
   as loaded; the memory it had (2 MB heap pieces, stacks), handed out
   again in the order it asks, which is the same each start. */
static struct { void *p; u32 n; } kh_mem[64];
static int kh_nmem, kh_reuse;
static u8 *kh_data0;
void kh_restart(char *data, char *data_end)
{
    u32 n = (u32)(data_end - data);
    if (!kh_data0) { kh_data0 = phys_alloc(n ? n : 1); memcpy(kh_data0, data, n); return; }
    memcpy(data, kh_data0, n);
    kh_reuse = 0;
}
void *kh_alloc(u32 bytes)
{
    while (kh_reuse < kh_nmem)
        if (kh_mem[kh_reuse].n >= bytes) return kh_mem[kh_reuse++].p;
        else kh_reuse++;
    void *p = phys_alloc(bytes);
    if (kh_nmem < 64) { kh_mem[kh_nmem].p = p; kh_mem[kh_nmem++].n = bytes; kh_reuse = kh_nmem; }
    return p;
}
u32 kh_ticks(void) { return ticks; }

/* The guest's interrupt flag: in V86 mode the monitor's virtual one (vif);
   in VMHV's VM (real mode) the guest's own, in the trap's registers */
static struct regs *hv_trap_r;
int kh_vif_get(void) { extern int vif; return hv_trap_r ? (hv_trap_r->eflags & EFL_IF) != 0 : vif; }
void kh_vif_set(int v)
{
    extern int vif;
    if (!hv_trap_r) { vif = v; return; }
    if (hv_trap_r->eflags & EFL_VM) return;       /* V86 mode in the VM (Windows): the real flag, not DOS's to change */
    if (v) hv_trap_r->eflags |= EFL_IF; else hv_trap_r->eflags &= ~EFL_IF;
}

/* #UD in VMHV's VM, in real or virtual-8086 mode (hv.c): one of kdos's
   callbacks? (1: handled, r updated) */
int kdos_is_cb(struct regs *r)
{
    u32 a = LIN(r->cs, IP(r));
    return kdos_on && rd8(a) == 0xFE && rd8(a + 1) == 0x38;
}
int kdos_int21_cb(void);                       /* dos.cpp: INT 21h's callback number */
int kdos_is_int21(struct regs *r) { return kdos_is_cb(r) && rd16(LIN(r->cs, IP(r)) + 2) == kdos_int21_cb(); }
int kdos_hv_ud(struct regs *r)
{
    if (!kdos_on) return 0;
    u32 a = LIN(r->cs, IP(r));
    if (rd8(a) != 0xFE || rd8(a + 1) != 0x38) return 0;
    hv_trap_r = r;
    kh_depth++;
    kdos_trap(r);
    kh_depth--;
    hv_trap_r = 0;
    return 1;
}
/* Windows 3.x's start and end reach vmdos through the BIOS's hook in front
   of kdos's INT 2Fh (dos/winhook.inc), as VMXMS.SYS does it for FreeDOS. */
void kh_win_hook(void)
{
    u16 hook = rd16(0xF0000u + 0x24A), next = rd16(0xF0000u + 0x24C);
    if (xms_hidden) return;                       /* (noxms, VMHV: no XMS for Windows) */
    wr32(0xF0000u + next, rd32(0x2F * 4));
    wr32(0x2F * 4, 0xF000u << 16 | hook);
}
/* An INT 2Fh AX=56xxh that reached kdos in the VM: done as the BIOS's INT 2Fh
   stub would (bios.c). Not those that restart DOS, start the VM or mount a
   drive in kdos (it is in the middle of a call here): their programs call
   the stub directly (dos/vmapi.inc, net/lib/vmapi.h). r: EAX EBX ECX EDX ESI EDI. */
int kh_vm_int2f(u32 *r, u16 *ds, u16 *es)
{
    u8 fn = (u8)r[0];
    if (!hv_active || fn == 0x46 || fn == 0x48 || fn == 0x52 || fn == 0x57 || fn == 0x59) return 0;
    struct regs t;
    memset(&t, 0, sizeof t);
    t.eax = r[0]; t.ebx = r[1]; t.ecx = r[2]; t.edx = r[3]; t.esi = r[4]; t.edi = r[5];
    t.v86_ds = *ds; t.v86_es = *es; t.eflags = EFL_VM | 2;
    bios_service(&t, 0x2F, 0);
    r[0] = t.eax; r[1] = t.ebx; r[2] = t.ecx; r[3] = t.edx; r[4] = t.esi; r[5] = t.edi;
    *ds = (u16)t.v86_ds; *es = (u16)t.v86_es;
    return 1;
}
int kh_a20(void) { return a20_on; }
/* The monitor's EMS (ems.c), for kdos's EMMXXXX0 (dos_devices.cpp): pages
   (0: none, ems=0) and the INT 67h trap's offset in F000h, as VMEMS.SYS
   asks for them under FreeDOS */
u32 kh_ems_pages(u16 *trap_off)
{
    struct regs q;
    memset(&q, 0, sizeof q);
    q.eax = 0x5645;
    ems_query(&q);
    if (q.eax & 0xFFFF) return 0;
    *trap_off = rd16(0xF0000u + 0x22E);
    return q.ebx & 0xFFFF;
}
void kh_set_a20(int on) { guest_a20(on); }
const char *kh_cmdline(void) { return cmdline; }

int kh_disk_read(u32 lba, u32 n, void *buf) { return disk_read(lba, n, buf); }
int kh_disk_write(u32 lba, u32 n, const void *buf) { return disk_write(lba, n, buf); }
u32 kh_disk_sectors(void) { return disk_sectors; }
/* C:'s FAT partition: its first sector (0: none) */
int kh_disk_part(u32 *base, u32 *count)
{
    static struct fatvol v;
    if (!disk_sectors || disk_volume(&v)) return -1;
    *base = v.base;
    *count = v.total;
    return 0;
}

int kh_disk_logical(int i, u32 *start, u32 *size) { return disk_logical(i, start, size); }

/* Linux file systems (ext2, ext3, ext4) on any of vmdos's disks, for the
   shell's EXT4 drives (kdos/drive_ext4.cpp, on lwext4) and for E2FSCK and
   MKE2FS (INT 2Fh AX=5658h, lx_api). A partition is taken by what it holds
   (the ext superblock's magic), whatever its type, or, empty, by a Linux
   type (MBR 83h, GPT "Linux filesystem"), for MKE2FS: MBR primary and
   logical partitions, GPT partitions (64-bit: disks past 2 TiB), and a
   disk that is one file system with no partition table. Nothing else on
   a disk can be reached this way. */
#define LX_MAX 32
static struct lx { int dev, num; u64 start, size; u32 gen; u8 fs; char label[17]; } lx[LX_MAX];
static int n_lx;
static u8 lxs[1024], lxt[512];

/* fs: 2, 3, 4 (ext2/3/4), 0 none */
static int lx_kind(const u8 *sb)
{
    if (sb[56] != 0x53 || sb[57] != 0xEF) return 0;                 /* s_magic 0xEF53 */
    u32 compat = *(const u32 *)(sb + 92), incompat = *(const u32 *)(sb + 96);
    if (incompat & (0x40 | 0x80 | 0x200)) return 4;                 /* extents, 64bit, flex_bg */
    return compat & 4 ? 3 : 2;                                      /* has_journal */
}
/* exFAT partitions, for VMDOSNET X: XFn (xf9p.c): found by the same look at the disks, by their boot sector */
static struct { int dev, num; u64 start, size; } xf[LX_MAX];
static int n_xf;
int kh_xf_get(int i, int *dev, int *num, u64 *start, u64 *size, char *disk, int disk_n)
{
    if (i < 0 || i >= n_xf) return -1;
    *dev = xf[i].dev; *num = xf[i].num; *start = xf[i].start; *size = xf[i].size;
    snprintf(disk, disk_n, "%s %s", disk_dev_kind(xf[i].dev), disk_dev_name(xf[i].dev));
    return 0;
}
static int xf_try(int d, int num, u64 start, u64 size)
{
    if (size < 2048 || disk_dev_rw(d, start, 1, lxs, 0) || memcmp(lxs + 3, "EXFAT   ", 8) || lxs[510] != 0x55 || lxs[511] != 0xAA) return 0;
    for (int i = 0; i < n_xf; i++) if (xf[i].dev == d && xf[i].start == start) return 1;
    if (n_xf < LX_MAX) { xf[n_xf].dev = d; xf[n_xf].num = num; xf[n_xf].start = start; xf[n_xf].size = size; n_xf++; }
    return 1;
}
static void lx_try(int d, int num, u64 start, u64 size, int linux_type)
{
    if (xf_try(d, num, start, size)) return;
    if (n_lx == LX_MAX || size < 8 || disk_dev_rw(d, start + 2, 2, lxs, 0)) return;
    int fs = lx_kind(lxs);
    if (!fs && !linux_type) return;
    for (int i = 0; i < n_lx; i++) if (lx[i].dev == d && lx[i].start == start) return;
    struct lx *p = &lx[n_lx++];
    p->dev = d; p->num = num; p->start = start; p->size = size; p->gen = disk_dev_gen(d); p->fs = (u8)fs;
    memcpy(p->label, fs ? (char *)lxs + 120 : "", fs ? 16 : 1);    /* s_volume_name */
    p->label[16] = 0;
}
static int lx_ext(u8 t) { return t == 0x05 || t == 0x0F || t == 0x85; }

int kh_lx_scan(void)
{
    n_lx = n_xf = 0;
    int nd = disk_dev_count();
    for (int d = 0; d < nd; d++) {
        u64 total = disk_dev_sectors(d);
        if (!total) continue;
        lx_try(d, 0, 0, total, 0);                                  /* the whole disk, no partition table */
        if ((n_lx && lx[n_lx - 1].dev == d) || (n_xf && xf[n_xf - 1].dev == d)) continue;
        if (disk_dev_rw(d, 0, 1, lxt, 0) || lxt[510] != 0x55 || lxt[511] != 0xAA) continue;
        u8 mbr[64];
        memcpy(mbr, lxt + 446, 64);
        if (mbr[4] == 0xEE && !disk_dev_rw(d, 1, 1, lxt, 0) && !memcmp(lxt, "EFI PART", 8)) {
            u64 el = *(u64 *)(lxt + 72);
            u32 ne = *(u32 *)(lxt + 80), es = *(u32 *)(lxt + 84);
            if (es < 128 || es > 512 || 512 % es || ne > 256) continue;
            for (u32 i = 0; i < ne; i++) {
                u32 off = i * es;
                if (off % 512 == 0 && disk_dev_rw(d, el + off / 512, 1, lxt, 0)) break;
                u8 *g = lxt + off % 512;
                static const u8 zero[16];
                if (!memcmp(g, zero, 16)) continue;
                u64 first = *(u64 *)(g + 32), last = *(u64 *)(g + 40);
                static const u8 linux_fs[16] = { 0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47,   /* 0FC63DAF-8483-4772- */
                                                 0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4 }; /* 8E79-3D69D8477DE4 */
                if (last >= first && last < total) lx_try(d, (int)i + 1, first, last - first + 1, !memcmp(g, linux_fs, 16));
            }
            continue;
        }
        u32 ext_base = 0;
        for (int i = 0; i < 4; i++) {
            u8 *e = mbr + i * 16;
            u32 st = *(u32 *)(e + 8), sz = *(u32 *)(e + 12);
            if (!e[4] || !sz || (u64)st + sz > total) continue;
            if (lx_ext(e[4])) { if (!ext_base) ext_base = st; continue; }
            lx_try(d, i + 1, st, sz, e[4] == 0x83);
        }
        u32 ebr = ext_base;                                         /* logical partitions, numbered 5 on as Linux does */
        for (int num = 5; ebr && num < 5 + 64; num++) {
            if (disk_dev_rw(d, ebr, 1, lxt, 0) || lxt[510] != 0x55 || lxt[511] != 0xAA) break;
            u8 *e = lxt + 446;
            u32 st = ebr + *(u32 *)(e + 8), sz = *(u32 *)(e + 12), next = *(u32 *)(e + 16 + 8);
            u8 t = e[4], nt = e[16 + 4];
            if (t && sz && (u64)st + sz <= total) lx_try(d, num, st, sz, t == 0x83);
            ebr = lx_ext(nt) && next ? ext_base + next : 0;
        }
    }
    return n_lx;
}

/* file system i of the last scan: where it is and what to call it */
int kh_lx_get(int i, int *dev, int *num, u64 *start, u64 *size, char *label, char *disk, int disk_n)
{
    if (i < 0 || i >= n_lx) return -1;
    struct lx *p = &lx[i];
    *dev = p->dev; *num = p->num; *start = p->start; *size = p->size;
    if (!p->fs) return 1;                                           /* no file system yet (MKE2FS) */
    memcpy(label, p->label, 17);
    snprintf(disk, disk_n, "%s %s", disk_dev_kind(p->dev), disk_dev_name(p->dev));
    return 0;
}

/* a disk's sectors, for lwext4; gen: the disk's disk_dev_gen when the
   drive went in (a USB disk unplugged, or another in its slot: no access) */
u32 kh_lx_gen(int dev) { return disk_dev_gen(dev); }
int kh_lx_rw(int dev, u32 gen, u64 lba, u32 n, void *buf, int write)
{
    if (dev < 0 || dev >= disk_dev_count() || disk_dev_gen(dev) != gen || !disk_dev_sectors(dev)) return -1;
    return disk_dev_rw(dev, lba, n, buf, write);
}

/* The ones in drives (the shell's EXT4, or VMDOSNET's LXn: lx9p.c): E2FSCK
   and MKE2FS can't write there, nor anything through INT 13h (hd.c), while
   lwext4 has it, and neither can have it while the other does. */
static struct { int dev; u64 start, size; u32 gen; char letter; u8 rw; } lxm[LX_MAX];
void kh_lx_mounted(int dev, u64 start, u64 size, int letter, int rw)
{
    for (int i = 0; i < LX_MAX; i++)
        if (lxm[i].letter && lxm[i].dev == dev && lxm[i].start == start) lxm[i].letter = 0;
    if (letter <= 0) return;
    for (int i = 0; i < LX_MAX; i++)
        if (!lxm[i].letter) {
            lxm[i].dev = dev; lxm[i].start = start; lxm[i].size = size; lxm[i].gen = disk_dev_gen(dev);
            lxm[i].letter = (char)letter; lxm[i].rw = (u8)rw;
            return;
        }
}
static int lx_mounted_at(int dev, u64 lba, u64 n, int *rw)
{
    for (int i = 0; i < LX_MAX; i++)
        if (lxm[i].letter && lxm[i].dev == dev && lxm[i].gen == disk_dev_gen(dev) &&
            lba < lxm[i].start + lxm[i].size && lba + n > lxm[i].start) {
            if (rw) *rw = lxm[i].rw;
            return lxm[i].letter;
        }
    return 0;
}
/* the drive letter (A: = 'A') a file system is in, EXT4's or VMDOSNET's (lx9p.c), or 0 */
int kh_lx_in_drive(int dev, u64 start) { return lx_mounted_at(dev, start, 1, 0); }
/* hd.c: a write of INT 13h to sectors a Linux drive has: refused */
int lx_write_refused(int dev, u64 lba, u32 n) { return lx_mounted_at(dev, lba, n, 0) != 0; }

/* INT 2Fh AX=5658h, for E2FSCK.EXE and MKE2FS.EXE (third_party/e2fsprogs/dos):
   BX=0 look at the disks again; AX = how many (numbered 1 on, as EXT4 lists them).
   BX=1 CX=n: what it is, into ES:DI (96 bytes): +0 sectors (u64), +8 ext 2/3/4 or 0
     (none yet), +9 the drive letter it is in or 0, +10 1 if that drive is
     read-write, +11 partition number (0: the whole disk), +12 label (17),
     +32 the disk (64); AX = 0, or 1 no such one.
   BX=2 read, BX=3 write: DS:SI = { u16 n, u16 count, u16 offset, u16 segment,
     u64 sector in it }, the buffer under 640K; AX = 0, 1 no such one, 2 past
     its end, 3 disk error, 4 (write) it is in a drive, 5 bad buffer. */
void lx_api(struct regs *r)
{
    switch (BX(r)) {
    case 0:
        AX(r) = (u16)kh_lx_scan();
        return;
    case 1: {
        int i = CX(r) - 1;
        if (i < 0 || i >= n_lx) { AX(r) = 1; return; }
        struct lx *p = &lx[i];
        u32 o = LIN(r->v86_es, DI(r));
        int rw = 0, l = lx_mounted_at(p->dev, p->start, 1, &rw);
        wr32(o, (u32)p->size); wr32(o + 4, (u32)(p->size >> 32));
        wr8(o + 8, p->fs); wr8(o + 9, (u8)l); wr8(o + 10, (u8)(l && rw)); wr8(o + 11, (u8)p->num);
        for (int k = 0; k < 17; k++) wr8(o + 12 + k, (u8)p->label[k]);
        char disk[64];
        snprintf(disk, sizeof disk, "%s %s", disk_dev_kind(p->dev), disk_dev_name(p->dev));
        for (int k = 0; k < 64; k++) wr8(o + 32 + k, (u8)disk[k]);
        AX(r) = 0;
        return; }
    case 2: case 3: {
        u32 pb = LIN(r->v86_ds, SI(r));
        int i = rd16(pb) - 1, write = BX(r) == 3;
        u32 n = rd16(pb + 2), buf = LIN(rd16(pb + 6), rd16(pb + 4));
        u64 lba = rd32(pb + 8) | (u64)rd32(pb + 12) << 32;
        if (i < 0 || i >= n_lx) { AX(r) = 1; return; }
        struct lx *p = &lx[i];
        if (!n || n > 128 || buf + n * 512 > 0xA0000) { AX(r) = 5; return; }
        if (lba >= p->size || n > p->size - lba) { AX(r) = 2; return; }
        if (write && lx_mounted_at(p->dev, p->start, 1, 0)) { AX(r) = 4; return; }
        AX(r) = kh_lx_rw(p->dev, p->gen, p->start + lba, n, gptr(buf), write) ? 3 : 0;
        if (write && !AX(r)) {                                      /* a new file system there, or none */
            if (lba <= 2 && lba + n > 2 && !disk_dev_rw(p->dev, p->start + 2, 2, lxs, 0)) {
                p->fs = (u8)lx_kind(lxs);
                memcpy(p->label, p->fs ? (char *)lxs + 120 : "", p->fs ? 16 : 1);
                p->label[16] = 0;
            }
        }
        return; }
    }
    AX(r) = 0xFFFF;
}

/* INT 10h through vmdos's video BIOS, straight from the monitor (as
   DOSBox-X's CON device calls its own INT 10h code directly) */
int kh_voodoo3(void) { extern int v3_on; return v3_on; }
void kh_int10(u32 *eax, u32 *ebx, u32 *ecx, u32 *edx, u16 es, u32 *ebp)
{
    static struct regs t;
    memset(&t, 0, sizeof t);
    t.eax = *eax; t.ebx = *ebx; t.ecx = *ecx; t.edx = *edx; t.ebp = *ebp;
    t.v86_es = es; t.eflags = EFL_VM | 2;
    bios_service(&t, 0x10, 0);
    *eax = t.eax; *ebx = t.ebx; *ecx = t.ecx; *edx = t.edx; *ebp = t.ebp;
}

/* floppies (floppy.c): A: and B: for DOSBox-X's FAT driver */
u32 fd_kdos_sectors(int d);
int fd_kdos_rw(int d, u32 lba, u32 n, void *buf, int write);
u32 fd_kdos_gen(int d);
u32 kh_fd_sectors(int d) { return fd_kdos_sectors(d); }
int kh_fd_rw(int d, u32 lba, u32 n, void *buf, int write) { return fd_kdos_rw(d, lba, n, buf, write); }
u32 kh_fd_gen(int d) { return fd_kdos_gen(d); }

/* the CMOS clock, for DOS's date and time */
static u8 cmos(u8 reg) { outb(0x70, reg); return inb(0x71); }
static int bcd(u8 v, int is_bcd) { return is_bcd ? (v >> 4) * 10 + (v & 15) : v; }
void kh_rtc(int *y, int *mo, int *d, int *h, int *mi, int *s)
{
    while (cmos(0x0A) & 0x80) ;                         /* update in progress */
    int isbcd = !(cmos(0x0B) & 4);
    *s = bcd(cmos(0), isbcd); *mi = bcd(cmos(2), isbcd); *h = bcd(cmos(4) & 0x7F, isbcd);
    *d = bcd(cmos(7), isbcd); *mo = bcd(cmos(8), isbcd); *y = 2000 + bcd(cmos(9), isbcd);
}
