/* VMHV: DOS in a hardware virtual machine (AMD-V), with memory it manages
   itself.

   vmdos normally runs DOS in virtual-8086 mode, so a program that wants
   the bare CPU (HIMEM, EMM386, Windows 3.x, DOS extenders' raw/VCPI
   kernels) can't have it. VMHV restarts the PC's DOS inside an AMD-V
   guest instead: the guest owns ring 0, its own descriptor tables, paging
   and memory manager, and sees a 386 with 640 KB of conventional memory
   and extended memory up to 32-512 MB by the free RAM (vmmem=N for N MB), nothing else. vmdos stays
   underneath as the hardware:

   - Memory: the nested page tables (NPT) give guest-physical 0-1 MB the
     usual guest RAM (BIOS segment, video memory and the VGA window
     included) and 1 MB up a block of its own (above 10 MB mapped
     only in the VM's tables; the VESA framebuffer at E0000000h). They share the host's page
     tables for linear 0-10 MiB, where the host maps the same thing, so
     A20 and the VGA window's trapping work unchanged, and the guest's
     memory is at the same linear address for the host (Sound Blaster DMA
     and the disk code use it directly).
   - BIOS: the F000h stubs ("HLT; db id") reach bios_service() as before:
     HLT exits in real mode; in virtual-8086 mode (under EMM386, Windows)
     HLT raises #GP, which is intercepted first. For a guest that pages,
     the BIOS code sees linear 0-1 MiB through the guest's own page
     tables (gview), so buffers in UMBs or the EMS frame are found.
   - Ports: every IN/OUT exits to the virtual PIC, PIT, 8042, VGA, Sound
     Blaster and the rest (vdev.c). The PCI ports read FFh: no devices.
   - Interrupts: real ones end the run and the host takes them as usual;
     the virtual PIC's are injected when the guest's IF allows.

   The guest owns the machine until it reboots (Ctrl+Alt+Del, port 64h
   FEh, a triple fault...), which restarts vmdos: Ctrl+Alt+End sends
   Ctrl+Alt+Del in (SMARTDRV and DOS flush on it, Windows shows its
   reboot screen), twice within 3 s offers a forced restart.

   This is a draft: AMD-V only (no Intel VT-x yet), a 32-bit (non-PAE)
   guest paging walk, planar VGA only from code below 1 MiB. VMCD and
   DMESG reach vmdos through its BIOS's INT 2Fh stub (dos/vmapi.inc): DOS
   ends the INT 2Fh chain before it gets there. */
#include "kernel.h"

/* ---- the VMCB ---- */
#define C_CR      0x000
#define C_EXC     0x008
#define C_MISC1   0x00C
#define C_MISC2   0x010
#define C_IOPM    0x040
#define C_MSRPM   0x048
#define C_ASID    0x058
#define C_TLB     0x05C
#define C_VINTR   0x060
#define C_SHADOW  0x068
#define C_EXIT    0x070
#define C_INFO1   0x078
#define C_INFO2   0x080
#define C_EXITINT 0x088
#define C_NP      0x090
#define C_EVENT   0x0A8
#define C_NCR3    0x0B0
#define C_CLEAN   0x0C0
#define S_ES      0x400
#define S_CS      0x410
#define S_SS      0x420
#define S_DS      0x430
#define S_FS      0x440
#define S_GS      0x450
#define S_GDTR    0x460
#define S_LDTR    0x470
#define S_IDTR    0x480
#define S_TR      0x490
#define S_CPL     0x4CB
#define S_EFER    0x4D0
#define S_CR4     0x548
#define S_CR2     0x640
#define S_CR3     0x550
#define S_CR0     0x558
#define S_DR7     0x560
#define S_DR6     0x568
#define S_RFLAGS  0x570
#define S_RIP     0x578
#define S_RSP     0x5D8
#define S_RAX     0x5F8
#define S_GPAT    0x668

/* intercepts */
#define I1_INTR     (1u << 0)
#define I1_VINTR    (1u << 4)
#define I1_HLT      (1u << 24)
#define I1_IOIO     (1u << 27)
#define I1_MSR      (1u << 28)
#define I1_SHUTDOWN (1u << 31)
#define I2_SVM      0x7Fu            /* VMRUN VMMCALL VMLOAD VMSAVE STGI CLGI SKINIT */

/* exit codes */
#define X_EXC(n)  (0x40 + (n))
#define X_INTR    0x60
#define X_VINTR   0x64
#define X_HLT     0x78
#define X_IOIO    0x7B
#define X_CPUID   0x72
#define I1_CPUID  (1u << 18)
#define X_MSR     0x7C
#define X_SHUT    0x7F
#define X_NPF     0x400

#define EV_VALID  (1u << 31)
#define EV_EXC    (3u << 8)
#define EV_ERR    (1u << 11)

static u32 vm_top = 9u << 20;         /* guest RAM: 0-640K, (UMB area), 1 MB up to here (vmmem=, MB) */
#define VM_TOP    vm_top
#define VM_AUTO_MIN 32                  /* MB: the VM's RAM without vmmem= (from the free heap) */
#define VM_AUTO_MAX 512
#define VM_MAX_MB (HV_LFB >> 20)          /* vmmem= at most: up to the VESA framebuffer (3.5 GB) */
#define HV_LFB    0xE0000000u           /* the VESA framebuffer, as the VM sees it */
#define HV_BAR_MAX (512u << 20)         /* video=vbe: at most this much of a card BAR in the VM */
#define EXT_START 0x110000u           /* above the HMA, which is guest_ram's */

static u8 *vmcb, *hsave, *hvsave, *iopm, *msrpm, *ext;
static u64 *npt_pdpt, *npt_pd[4];
static u64 *gview_pt;
static u32 g[6];                      /* guest EBX ECX EDX ESI EDI EBP */
int hv_active;
static volatile int hv_force;
static u8 menu_key;                   /* the FDCONFIG menu choice to type (scan code) */
static int menu_wait;                 /* found by VMHV, not given: let the user pick first */
static u32 menu_t0, menu_ms = 3000;  /* how long it waits: MENUDEFAULT's timeout less 1/2 s */

void svm_run(u32 vmcb_pa, u32 host_save_pa, u32 *g);
int hv_host_pae(void);
u64 hv_host_pde(u32 lin);
u64 *hv_host_pt0(void);
u64 hv_host_pte(u32 lin);
void hv_swap_pde0(u64 pde);
extern volatile int hv_tlb_dirty;
u32 video_vram_base(u32 *size);
void vkbd_inject(u8 sc);

#define V8(o)  (*(volatile u8 *)(vmcb + (o)))
#define V16(o) (*(volatile u16 *)(vmcb + (o)))
#define V32(o) (*(volatile u32 *)(vmcb + (o)))
#define V64(o) (*(volatile u64 *)(vmcb + (o)))

static void rdmsr(u32 m, u32 *lo, u32 *hi) { __asm__ volatile("rdmsr" : "=a"(*lo), "=d"(*hi) : "c"(m)); }
static void wrmsr(u32 m, u32 lo, u32 hi) { __asm__ volatile("wrmsr" :: "a"(lo), "d"(hi), "c"(m)); }
static void cpuid(u32 leaf, u32 *a, u32 *b, u32 *c, u32 *d)
{
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(0));
}

static void setseg(u32 o, u16 sel, u32 base, u32 limit, u16 attr)
{
    V16(o) = sel; V16(o + 2) = attr; V32(o + 4) = limit; V64(o + 8) = base;
}

/* ---------------- memory ---------------- */

/* Host pointer for a guest-physical address (NULL: not RAM the VM has). */
static u8 *gpa_ptr(u32 gpa)
{
    if (gpa < 0x100000) return (u8 *)(uintptr_t)guest_phys(gpa);
    if (gpa < EXT_START) return (u8 *)(uintptr_t)guest_phys(a20_on ? gpa : gpa - 0x100000);
    if (gpa < VM_TOP) return ext + (gpa - EXT_START);
    u32 vsize, vbase = video_vram_base(&vsize);
    if (gpa >= HV_LFB && gpa - HV_LFB < vsize) return (u8 *)(uintptr_t)(vbase + (gpa - HV_LFB));
    return 0;
}

static u64 *npt_pt(u32 gpa)                    /* NPT page table for gpa (made if needed) */
{
    u64 *pd = npt_pd[gpa >> 30];
    u64 *e = &pd[(gpa >> 21) & 511];
    if (!(*e & 1)) *e = (u32)(uintptr_t)phys_alloc(4096) | 7;
    return (u64 *)(uintptr_t)(u32)(*e & ~0xFFFull);
}

/* Guest-physical page gpa onto host page host (0: not present), for an
   emulated device's memory (the Voodoo 3's frame buffer). Both kinds of
   nested tables: VT-x's EPT through hv_ept_map (hvvmx.c). */
void (*hv_ept_map)(u32 gpa, u32 host);
void hv_map_gpa(u32 gpa, u32 host)
{
    if (!npt_pdpt) return;                                      /* no VM yet: v3_hv_sync later */
    npt_pt(gpa)[(gpa >> 12) & 511] = host ? host | 7 : 0;
    if (hv_ept_map) hv_ept_map(gpa, host);
    hv_tlb_dirty = 1;
}

/* host linear 1 MB+64K..9 MB: the VM's extended memory (the DPMI window's
   place; nothing else runs meanwhile), 9-10 MB unmapped. Off: what was
   there before, for V86 mode again. */
static void vm_window(int on)
{
    static u64 *was;
    static int is_on;
    if (on == is_on) return;
    if (!was) was = phys_alloc(((10u << 20) - EXT_START) / 4096 * 8);
    for (u32 a = EXT_START, i = 0; a < 10u << 20; a += 4096, i++) {
        if (on) {
            was[i] = hv_host_pte(a);
            map_page(a, a < VM_TOP ? (u32)(uintptr_t)ext + (a - EXT_START) : 0, a < VM_TOP ? 7 : 0);
        } else map_page(a, (u32)was[i] & ~0xFFFu, (u32)was[i] & 0xFFF);
    }
    is_on = on;
    tlb_flush();
}

static int npt_init(void)
{
    vm_window(1);
    npt_pdpt = phys_alloc(4096);
    for (int i = 0; i < 4; i++) {
        npt_pd[i] = phys_alloc(4096);
        npt_pdpt[i] = (u32)(uintptr_t)npt_pd[i] | 1;
    }
    for (u32 a = 0; a < 10u << 20; a += 2u << 20)              /* shared with the host */
        npt_pd[0][a >> 21] = hv_host_pde(a) | 7;
    for (u32 a = 10u << 20; a < VM_TOP; a += 4096)             /* RAM above 10 MB: not shared with the host */
        npt_pt(a)[(a >> 12) & 511] = ((u32)(uintptr_t)ext + (a - EXT_START)) | 7;
    u32 vsize, vbase = video_vram_base(&vsize);                 /* the VBE framebuffer, at HV_LFB */
    if (!vga_native)
        for (u32 a = 0; a < vsize; a += 4096)
            npt_pt(HV_LFB + a)[((HV_LFB + a) >> 12) & 511] = (vbase + a) | 7;
    for (int i = 0; i < 6; i++) {                               /* video=vbe: the card's memory where it is (its LFB) */
        u32 base, len;
        if (!vga_native_bar(i, &base, &len) || base < VM_TOP) continue;
        if (len > HV_BAR_MAX) len = HV_BAR_MAX;
        for (u32 a = 0; a < len && base + a >= base; a += 4096)
            npt_pt(base + a)[((base + a) >> 12) & 511] = (base + a) | 7 | wc_flags();
    }
    gview_pt = phys_alloc(4096);
    v3_hv_sync();
    return 0;
}

/* The guest's paging, for the BIOS code: guest linear -> guest physical.
   32-bit two-level tables, 4 MB pages with PSE. -1: not present. */
static int gwalk(u32 lin, u32 *gpa)
{
    u32 cr0 = V32(S_CR0), cr4 = V32(S_CR4);
    if (!(cr0 & 0x80000000u)) { *gpa = lin; return 0; }
    if (cr4 & 0x20) return -1;                                  /* PAE guest: not yet */
    u8 *pd = gpa_ptr(V32(S_CR3) & ~0xFFFu);
    if (!pd) return -1;
    u32 pde = ((u32 *)pd)[lin >> 22];
    if (!(pde & 1)) return -1;
    if ((pde & 0x80) && (cr4 & 0x10)) { *gpa = (pde & 0xFFC00000u) | (lin & 0x3FFFFF); return 0; }
    u8 *pt = gpa_ptr(pde & ~0xFFFu);
    if (!pt) return -1;
    u32 pte = ((u32 *)pt)[(lin >> 12) & 1023];
    if (!(pte & 1)) return -1;
    *gpa = (pte & ~0xFFFu) | (lin & 0xFFF);
    return 0;
}

/* One guest byte at a guest linear address (string I/O). */
static u8 *glin(u32 lin)
{
    u32 gpa;
    if (gwalk(lin, &gpa)) return 0;
    return gpa_ptr(gpa);
}

/* While the BIOS code runs for a guest that pages, the host's linear
   0-1 MiB+64K is what the guest's page tables make of it. */
static int gview;
static u8 gview_absent[(GUEST_TOP + 0xFFF) >> 12];
static u32 *gview_gpt;                                        /* the guest's page table for it */
static u32 gview_gpa[(GUEST_TOP + 0xFFF) >> 12];              /* the guest-physical page each shows */

/* What the host sees at guest-physical page gpa (below 2 MiB). A page of
   the VGA window that is trapped (the planes are there: not present) would
   fault in vmdos itself: the VM's RAM behind it instead. */
static u64 gview_entry(u32 gpa)
{
    u64 e = hv_host_pt0()[gpa >> 12];
    return (e & 1) || gpa >= GUEST_TOP ? e : guest_phys(gpa) | 7;
}
/* map_page (cpu.c) while the BIOS code runs in the guest's view: a mode set
   puts the text memory back at B8000h, say, and clears it at once. */
void hv_gview_remap(u32 lin)
{
    if (!gview) return;
    for (u32 i = 0; i < (GUEST_TOP + 0xFFF) >> 12; i++)
        if (gview_gpa[i] == (lin & ~0xFFFu)) {
            gview_pt[i] = (gview_entry(gview_gpa[i]) & ~0x60ull) | (gview_pt[i] & 0x60);
            __asm__ volatile("invlpg (%0)" :: "r"(i << 12) : "memory");
        }
}
static int gview_begin(void)
{
    if (gview || !(V32(S_CR0) & 0x80000000u)) return 0;
    u32 cr4 = V32(S_CR4);
    if (cr4 & 0x20) return -1;
    u64 *pt0 = hv_host_pt0();                                  /* (512 entries: the rest as they are) */
    /* Every BIOS call (each INT 13h sector read DOS asks for) comes
       through here, so this is gwalk() unrolled: linear 0-1 MiB+64K is
       all under the guest's first PDE, read once, then its page table
       entry by entry (it was a full walk per page, 512 of them). */
    u8 *pd = gpa_ptr(V32(S_CR3) & ~0xFFFu);
    u32 pde = pd ? ((u32 *)pd)[0] : 0, big = 0;
    u32 *gpt = 0;
    if (pde & 1) {
        if ((pde & 0x80) && (cr4 & 0x10)) big = 1;              /* a 4 MB page */
        else gpt = (u32 *)gpa_ptr(pde & ~0xFFFu);
    }
    u32 i = 0;
    for (; i < (GUEST_TOP + 0xFFF) >> 12; i++) {
        /* Not mapped by the guest (Windows leaves video memory unmapped
           in its DOS sessions to catch the first touch): the VM's own page
           at that address, where the write would go once it is mapped.
           The host must never fault on the guest's behalf. */
        u64 e = gview_entry(i << 12);
        u32 gpa = 0, ok = 0;
        gview_gpa[i] = i << 12;
        if (big) { gpa = (pde & 0xFFC00000u) | (i << 12); ok = 1; }
        else if (gpt && (gpt[i] & 1)) { gpa = gpt[i] & ~0xFFFu; ok = 1; }
        if (ok) {
            gview_gpa[i] = gpa;
            if (gpa < 0x200000) e = gview_entry(gpa);           /* as the VM sees it (A20, VGA window) */
            else { u8 *p = gpa_ptr(gpa); if (p) e = (u32)(uintptr_t)p | 7; }
        }
        gview_absent[i] = !ok;
        gview_pt[i] = e & ~0x60ull;                             /* (accessed: gview_missed looks) */
    }
    for (; i < 512; i++) gview_pt[i] = pt0[i];
    hv_swap_pde0((u32)(uintptr_t)gview_pt | 7);
    gview = 1;
    gview_gpt = gpt;
    return 0;
}
static void gview_end(void)
{
    if (!gview) return;
    /* What vmdos read and wrote counts as the guest's own accesses: the
       accessed and dirty bits in its page tables. Without them Windows takes
       a page DOS or the BIOS has just filled for unchanged, and throws it
       away instead of writing it to the swap file. */
    if (gview_gpt)
        for (u32 i = 0; i < (GUEST_TOP + 0xFFF) >> 12; i++)
            if (!gview_absent[i] && (gview_pt[i] & 0x60)) gview_gpt[i] |= (u32)gview_pt[i] & 0x60;
    gview_gpt = 0;
    hv_swap_pde0(0);
    gview = 0;
}

/* ---------------- guest registers <-> struct regs ---------------- */
static void get_regs(struct regs *r)
{
    memset(r, 0, sizeof *r);
    r->eax = V32(S_RAX);
    r->ebx = g[0]; r->ecx = g[1]; r->edx = g[2]; r->esi = g[3]; r->edi = g[4]; r->ebp = g[5];
    r->eip = V32(S_RIP); r->eflags = V32(S_RFLAGS); r->esp = V32(S_RSP);
    r->cs = V16(S_CS); r->ss = V16(S_SS);
    r->v86_es = V16(S_ES); r->v86_ds = V16(S_DS); r->v86_fs = V16(S_FS); r->v86_gs = V16(S_GS);
}

static void put_seg(u32 o, u32 sel)               /* real / v86 mode: base = selector * 16 */
{
    if (V16(o) == (u16)sel) return;
    V16(o) = (u16)sel;
    V64(o + 8) = (u32)(u16)sel << 4;
}

static void put_regs(struct regs *r)
{
    V32(S_RAX) = r->eax;
    g[0] = r->ebx; g[1] = r->ecx; g[2] = r->edx; g[3] = r->esi; g[4] = r->edi; g[5] = r->ebp;
    V32(S_RIP) = r->eip; V32(S_RFLAGS) = r->eflags; V32(S_RSP) = r->esp;
    put_seg(S_CS, r->cs); put_seg(S_SS, r->ss);
    put_seg(S_ES, r->v86_es); put_seg(S_DS, r->v86_ds); put_seg(S_FS, r->v86_fs); put_seg(S_GS, r->v86_gs);
}

static int real_or_v86(void) { return !(V32(S_CR0) & 1) || (V32(S_RFLAGS) & EFL_VM); }

/* shell=kernel (kdos): DOSBox-X's DOS and shell in the monitor, in the VM
   as in V86 mode. Its callbacks in guest code (FE 38 nn nn) are invalid
   opcodes, which exit here (C_EXC/EXC_BITMAP bit 6) before the guest's
   own handler. 1: one of them, run. */
extern int kdos_on;
int kdos_wanted(void);
int kdos_hv_ud(struct regs *r);
int kdos_is_cb(struct regs *r);
int kdos_is_int21(struct regs *r);
void kdos_boot(u32 *cs, u32 *eip, u32 *ss, u32 *esp);
static u8 *glin(u32 lin);
static int kdos_buffer_fault(struct regs *r);
static void gview_missed(const struct regs *r);
static int kdos_vm_ud(void)
{
    /* The guest pages (Windows): kdos sees its memory through its tables,
       as the BIOS does; a page of a buffer that isn't there yet is the
       guest's to bring in first (kdos can't be stopped half way). */
    {   /* (Windows' own invalid opcodes in V86 code are many: a cheap look first) */
        u32 a = (u32)V64(S_CS + 8) + (V32(S_RIP) & 0xFFFF);
        u8 *p = glin(a), *q = glin(a + 1);
        if (!p || !q || *p != 0xFE || *q != 0x38) return 0;
    }
    if (gview_begin()) return 0;
    struct regs r;
    get_regs(&r);
    if (gview && kdos_is_cb(&r) && kdos_buffer_fault(&r)) return 1;
    if (!kdos_hv_ud(&r)) return 0;
    if (gview) gview_missed(&r);
    put_regs(&r);
    return 1;
}

/* The VM's exits, counted: Ctrl+Shift+F10 (v86.c, hv_debug) says where the
   guest is and what it last left the VM for, to see where a frozen game is. */
static struct { u32 n, nio, nhlt, ngp, nintr, npf, code, info1, info2; } hx;
void hv_debug(void)
{
    if (!hv_active) return;
    kprintf("log: VMHV: guest at %04x:%08x (CPL %u, %s), FL %x; exits %u (io %u hlt %u gp %u npf %u intr %u), last %x i1 %x i2 %x\n",
            V16(S_CS), V32(S_RIP), V8(S_CPL), real_or_v86() ? "real/V86" : "protected", V32(S_RFLAGS),
            hx.n, hx.nio, hx.nhlt, hx.ngp, hx.npf, hx.nintr, hx.code, hx.info1, hx.info2);
    void hv_dump_here(const char *why);
    hv_dump_here("where the guest is");      /* its code and stack: what a loop it's stuck in is waiting for */
}
/* For vgalog: hex of the VM's code around CS:EIP and the top of its stack
   (what WIN386 does around a VGA access, for disassembling). */
static u8 *glin(u32 lin);
void hv_dump_here(const char *why)
{
    u32 a = (u32)V64(S_CS + 8) + V32(S_RIP) - 0x100;
    kprintf("code %s: %04x:%08x, from %08x:\n", why, V16(S_CS), V32(S_RIP), V32(S_RIP) - 0x100);
    for (u32 l = 0; l < 0x200; l += 32) {
        char b[100]; int n = 0;
        for (u32 i = 0; i < 32; i++) { u8 *p = glin(a + l + i); n += snprintf(b + n, sizeof b - n, "%02x", p ? *p : 0); }
        kprintf("  %s\n", b);
    }
    u32 sp = (u32)V64(S_SS + 8) + (V16(S_SS + 2) & 0x400 ? V32(S_RSP) : (V32(S_RSP) & 0xFFFF));
    char b[200]; int n = 0;
    for (u32 i = 0; i < 24; i++) { u8 *q = glin(sp + i * 4); n += snprintf(b + n, sizeof b - n, " %08x", q ? *(u32 *)q : 0xDEADDEAD); }
    kprintf("stack %04x:%08x:%s\n", V16(S_SS), V32(S_RSP), b);
}
/* For vgalog: bytes of the VM's linear memory, as hex and text. */
void hv_dump_lin(u32 a, u32 len)
{
    for (u32 l = 0; l < len; l += 32) {
        char h[70], t[40]; int n = 0;
        for (u32 i = 0; i < 32; i++) {
            u8 *p = glin(a + l + i), c = p ? *p : 0;
            n += snprintf(h + n, sizeof h - n, "%02x", c);
            t[i] = c >= 32 && c < 127 ? (char)c : '.';
        }
        t[32] = 0;
        kprintf("  %08x %s %s\n", a + l, h, t);
    }
}
/* vgalog: a fault the guest's ring 0 (WIN386) takes, the first 400. */
static int guest_fault_log(const char *what, u32 err, u32 cr2)
{
    static int n;
    if (n++ >= 400) return 0;
    kprintf("guest ring-0 %s err %x cr2 %x at %04x:%08x\n", what, err, cr2, V16(S_CS), V32(S_RIP));
    if (n <= 3) hv_dump_here(what);
    return 1;
}
/* faultlog: an invalid opcode or general protection fault in the VM's
   protected-mode code at any privilege level (a program or a driver dying:
   Windows closes it, often without a word): each place once, the first
   300 places, the first few with their code and stack. Not V86 mode: WIN386 uses #UD (ARPL) there. */
static int faultlog;
static void prog_fault_log(const char *what, u32 err)
{
    static int n;
    static u32 seen[512];                                         /* CS:EIP already logged: Windows' own #GPs */
    static int nseen;                                             /* (16-bit drivers' port I/O) repeat endlessly */
    if (!faultlog || real_or_v86()) return;
    u32 key = (u32)V16(S_CS) << 20 ^ V32(S_RIP);
    for (int i = 0; i < nseen; i++) if (seen[i] == key) return;
    if (nseen >= 512 || n++ >= 300) return;
    seen[nseen++] = key;
    kprintf("guest %s err %x at %04x:%08x (ring %u) eax %08x ecx %08x edx %08x ebx %08x esi %08x edi %08x esp %08x\n",
            what, err, V16(S_CS), V32(S_RIP), V8(S_CPL), V32(S_RAX), g[1], g[2], g[0], g[3], g[4], V32(S_RSP));
    if (n <= 6) hv_dump_here(what);
}
/* For vgalog: the VM is in protected mode (not v86); its CS:EIP. */
u32 hv_guest_cr0(void) { return hv_active ? V32(S_CR0) : 0; }   /* mememu.c: TS and EM before running its x87 */
int hv_guest_pe(void) { return hv_active ? V32(S_CR0) & 1 : 0; }   /* nodrive.c */
u32 hv_guest_cr4(void) { return hv_active ? V32(S_CR4) : 0; }   /* mememu.c: OSFXSR before running its SSE */
int hv_guest_pm(u16 *cs, u32 *eip)
{
    if (!hv_active || real_or_v86()) return 0;
    *cs = V16(S_CS); *eip = V32(S_RIP);
    return 1;
}

/* ---------------- stopping ---------------- */
__attribute__((noreturn)) static void hv_stop(const char *fmt, ...)
{
    char msg[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    extern volatile int watchdog_quiet;
    watchdog_quiet = 1;                          /* stopped on purpose: no NMI (smp.c) */
    gview_end();
    disk_flush();
    kprintf("VMHV: %s\n", msg);
    char full[800];
    snprintf(full, sizeof full, "%s\n\nCS:EIP %04x:%08x  CR0 %08x  EFLAGS %08x\n\nPress a key to restart vmdos.",
             msg, V16(S_CS), V32(S_RIP), V32(S_CR0), V32(S_RFLAGS));
    video_console_attr("VMHV stopped", full, 0x4F);
    while (vkbd_take() >= 0) ;
    for (;;) { int k = vkbd_take(); if (k >= 0 && k < 0x80) break; idle_wait(); }
    reboot();
}

/* Ctrl+Alt+End (vdev.c). */
void hv_hotkey(void)
{
    static u32 last;
    if (last && ticks - last < 3000) { hv_force = 1; last = 0; return; }
    last = ticks;
    vkbd_inject(0xE0); vkbd_inject(0x53);              /* Del, with the Ctrl and Alt already held */
    vkbd_inject(0xE0); vkbd_inject(0xD3);
    video_osd("Ctrl+Alt+End again: force restart");
}

static void force_exit(void)
{
    hv_force = 0;
    video_console_save();
    video_console_attr("VMHV",
        "Restart vmdos now?\n\nAnything the VM hasn't written to the disk yet (open files,\n"
        "SMARTDRV's cache, unsaved work in Windows) is lost.\n\n"
        "Y: restart    any other key: back to the VM", 0x1F);
    while (vkbd_take() >= 0) ;
    for (;;) {
        int k = vkbd_take();
        if (k == 0x15) { disk_flush(); reboot(); }
        if (k >= 0 && k < 0x80 && k != 0x1D && k != 0x38 && k != 0xE0) break;
        idle_wait();
    }
    video_console_restore();
}

/* ---------------- BIOS stubs ---------------- */
static void iret16(struct regs *r, u32 keep)
{
    u32 cur = r->eflags, sp = SP(r);
    u16 ip = rd16(LIN(r->ss, sp)), cs = rd16(LIN(r->ss, sp + 2)), fl = rd16(LIN(r->ss, sp + 4));
    SP(r) = (u16)(sp + 6);
    r->eip = ip; r->cs = cs;
    u32 f = (cur & 0xFFFF0000u) | fl | 2;
    if (cur & EFL_VM) f = (f & ~0x3000u) | (cur & 0x3000u);  /* v86: IOPL stays */
    r->eflags = (f & ~keep) | (cur & keep);
}

static int wait_irq;                  /* the guest waits (HLT, a BIOS call that needs input) */

/* The guest's page for lin: present, user (v86 code reaches it) and, for
   a write, writable? With paging off, always. */
static int gpage_ok(u32 lin, int write)
{
    u32 cr0 = V32(S_CR0), cr4 = V32(S_CR4);
    if (!(cr0 & 0x80000000u)) return 1;
    u8 *pd = gpa_ptr(V32(S_CR3) & ~0xFFFu);
    if (!pd) return 0;
    u32 pde = ((u32 *)pd)[lin >> 22], need = 5 | (write ? 2 : 0);
    if ((pde & need) != need) return 0;
    if ((pde & 0x80) && (cr4 & 0x10)) return 1;
    u8 *pt = gpa_ptr(pde & ~0xFFFu);
    if (!pt) return 0;
    u32 pte = ((u32 *)pt)[(lin >> 12) & 1023];
    return (pte & need) == need;
}

/* A disk transfer's buffer (INT 13h AH=02h/03h, 42h/43h): if a page of it
   isn't the guest's yet (Windows maps a DOS session's pages on first
   touch), a #PF at the stub, as the BIOS's own REP MOVS would take: the
   guest maps the page and runs the INT 13h stub again. 1 if delivered. */
static int buffer_fault(struct regs *r, int id)
{
    if (id != 0x13 || !(V32(S_CR0) & 0x80000000u)) return 0;
    u32 lin, len;
    int write;                                                    /* the BIOS writes the buffer (a read) */
    switch (AH(r)) {
    case 0x02: case 0x03: lin = LIN(r->v86_es, BX(r)); len = AL(r) * 512u; write = AH(r) == 0x02; break;
    case 0x42: case 0x43: {
        u32 p = LIN(r->v86_ds, SI(r));
        lin = LIN(rd16(p + 6), rd16(p + 4)); len = rd16(p + 2) * 512u; write = AH(r) == 0x42; break; }
    default: return 0;
    }
    if (!len || len > 0x20000) return 0;
    for (u32 a = lin & ~0xFFFu; a < lin + len; a += 4096) {
        u32 at = a < lin ? lin : a;
        if (gpage_ok(at, write)) continue;
        bios_disklog_fault(at, write);
        V64(S_CR2) = at;
        V64(C_EVENT) = 14 | EV_EXC | EV_ERR | EV_VALID | (u64)(4u | (write ? 2u : 0u) | (gpage_ok(at, 0) ? 1u : 0u)) << 32;
        return 1;
    }
    return 0;
}

/* A page kdos is about to use that the guest hasn't mapped: a #PF at the
   callback, as DOS's own code would take; it runs again after. By INT 21h
   function: the buffers and names it reads and writes. */
static int page_fault_for(u32 lin, u32 len, int write)
{
    if (!len) return 0;
    if (len > 0x10000) len = 0x10000;
    for (u32 a = lin & ~0xFFFu; a < lin + len && a < 0xA0000; a += 4096) {
        u32 at = a < lin ? lin : a;
        if (gpage_ok(at, write)) continue;
        V64(S_CR2) = at;
        V64(C_EVENT) = 14 | EV_EXC | EV_ERR | EV_VALID | (u64)(4u | (write ? 2u : 0u) | (gpage_ok(at, 0) ? 1u : 0u)) << 32;
        return 1;
    }
    return 0;
}
/* DOS or the BIOS is about to write to the text screen, and the guest has no
   page there: Windows leaves a DOS session's out until it's touched, and
   gives it the real one or one of its own (a session in a window) then. */
static int screen_fault(void)
{
    static u32 at, tries;
    u8 *m = glin(0x449), *o = glin(0x44E), *o1 = glin(0x44F);
    if (!(V32(S_CR0) & 0x80000000u) || !m || !o || !o1 || (*m > 3 && *m != 7)) return 0;   /* not a text mode */
    u32 a = (*m == 7 ? 0xB0000 : 0xB8000) + (*o | *o1 << 8), here = V32(S_CS + 8) + V32(S_RIP);
    for (u32 p = a & ~0xFFFu; p < a + 4000 && p < 0xC0000; p += 4096) {
        if (gpage_ok(p, 1)) continue;
        if (at != here) { at = here; tries = 0; }
        if (++tries > 4) return 0;                                /* the guest won't have it: on without */
        V64(S_CR2) = p < a ? a : p;
        V64(C_EVENT) = 14 | EV_EXC | EV_ERR | EV_VALID | (u64)(6u | (gpage_ok(p, 0) ? 1u : 0u)) << 32;
        return 1;
    }
    tries = 0;
    return 0;
}
static int kdos_buffer_fault(struct regs *r)
{
    if (page_fault_for(LIN(r->ss, SP(r)), 6, 1)) return 1;
    if (!kdos_is_int21(r)) return screen_fault();                 /* INT 29h, the shell */
    if ((AH(r) && AH(r) <= 0x0C) || AH(r) == 0x3F || AH(r) == 0x40) if (screen_fault()) return 1;   /* CON */
    u32 dsdx = LIN(r->v86_ds, DX(r)), dssi = LIN(r->v86_ds, SI(r)), esdi = LIN(r->v86_es, DI(r)), esbx = LIN(r->v86_es, BX(r));
    switch (AH(r)) {
    case 0x3F: return page_fault_for(dsdx, CX(r), 1);                            /* read */
    case 0x40: return page_fault_for(dsdx, CX(r), 0);                            /* write */
    case 0x09: case 0x39: case 0x3A: case 0x3B: case 0x3C: case 0x3D: case 0x41: /* a string or name */
    case 0x43: case 0x4E: case 0x5A: case 0x5B: return page_fault_for(dsdx, 128, 0);
    case 0x0F: case 0x10: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17: /* FCBs */
    case 0x21: case 0x22: case 0x27: case 0x28: case 0x0A: return page_fault_for(dsdx, 256, 1);
    case 0x4B: return page_fault_for(dsdx, 128, 0) || page_fault_for(esbx, 32, 1);
    case 0x56: return page_fault_for(dsdx, 128, 0) || page_fault_for(esdi, 128, 0);
    case 0x60: return page_fault_for(dssi, 128, 0) || page_fault_for(esdi, 128, 1);
    case 0x6C: return page_fault_for(dssi, 128, 0);
    case 0x47: return page_fault_for(dssi, 64, 1);
    case 0x44:
        if (AL(r) == 2 || AL(r) == 4) return page_fault_for(dsdx, CX(r), 1);
        if (AL(r) == 3 || AL(r) == 5) return page_fault_for(dsdx, CX(r), 0);
        return 0;
    case 0x71:
        if (AL(r) == 0x4E || AL(r) == 0x4F) return (AL(r) == 0x4E && page_fault_for(dsdx, 260, 0)) || page_fault_for(esdi, 0x13E, 1);
        return page_fault_for(dsdx, 260, 0);
    }
    return 0;
}
/* Pages kdos used all the same though the guest had none there: what it read
   and wrote is not what the guest sees. In the log (the first 40). */
static void gview_missed(const struct regs *r)
{
    static int n;
    for (u32 i = 0; i < 0xA0 && n < 40; i++)
        if (gview_absent[i] && (gview_pt[i] & 0x20)) {
            n++;
            kprintf("VMHV: DOS used page %x, not mapped by Windows (AX=%04x BX=%04x CX=%04x DX=%04x DS=%04x ES=%04x after the call)\n",
                    i << 12, r->eax & 0xFFFF, r->ebx & 0xFFFF, r->ecx & 0xFFFF, r->edx & 0xFFFF, r->v86_ds & 0xFFFF, r->v86_es & 0xFFFF);
        }
}

/* "HLT; db id" at F000:xxxx? Then run the service. 1 if it was one. */
static int win_is_gone(void);
static int leaving;                    /* back to V86 mode after this exit */
static int screen_fault(void);
static int hv_reset_done;              /* hv_restart_floppy: the VM restarted inside a BIOS call */
static int bios_stub(void)
{
    if (V32(S_CS + 8) != 0xF0000u || (V32(S_RIP) & 0xFFFF) >= 0x8000 || !real_or_v86()) return 0;
    if (gview_begin()) hv_stop("the guest uses PAE paging (not supported yet)");
    u32 a = 0xF0000u + (V32(S_RIP) & 0xFFFF);
    if (rd8(a) != 0xF4) return 0;
    int id = rd8(a + 1);
    struct regs r;
    get_regs(&r);
    if (id == 0x16 && menu_key) {                                   /* type the menu choice */
        int now = !menu_wait;                                       /* VMHV n: at once */
        if (menu_wait) {                                            /* VMHV: the user may pick first */
            if (!menu_t0) menu_t0 = ticks | 1;                      /* the menu's first look at the keyboard */
            if (rd16(BDA + 0x1A) != rd16(BDA + 0x1C)) menu_key = 0; /* a key is waiting: theirs */
            else if (ticks - menu_t0 >= menu_ms) now = 1;
        }
        if (now && menu_key) {
            vkbd_inject(menu_key); vkbd_inject(menu_key | 0x80);
            menu_key = 0;
        }
    }
    {
        static int holelog = -1, n;
        if (holelog < 0) holelog = strstr(cmdline, "holelog") != 0;
        int es_u = r.v86_es >= 0xC800 && r.v86_es < 0xF000, ds_u = r.v86_ds >= 0xC800 && r.v86_ds < 0xF000;
        if (holelog && (es_u || ds_u) && n++ < 300)
            kprintf("hole: BIOS %02x AX=%04x BX=%04x CX=%04x DX=%04x ES=%04x DS=%04x SI=%04x DI=%04x\n", id, AX(&r), BX(&r),
                    CX(&r), DX(&r), r.v86_es, r.v86_ds, SI(&r), DI(&r));
    }
    if (id == 0x16 && win_is_gone()) return 1;                    /* V86 mode runs this stub instead */
    if (id == 0x10 && (AH(&r) == 0 ? (AL(&r) & 0x7F) <= 3 || (AL(&r) & 0x7F) == 7 : (AH(&r) >= 6 && AH(&r) <= 0x0A) || AH(&r) == 0x0E || AH(&r) == 0x13))
        if (screen_fault()) return 1;                             /* INT 10h: text written */
    if (buffer_fault(&r, id)) return 1;                           /* the guest maps the page, then INT 13h again */
    int res = bios_service(&r, id, 1);
    if (hv_reset_done) { hv_reset_done = 0; return 1; }       /* VMFD /BOOT: the VM restarted, its registers are new */
    switch (res) {
    case BIOS_DONE: iret16(&r, 0); break;
    case BIOS_DONEF: iret16(&r, EFL_CF | EFL_ZF); break;
    case BIOS_CONT: IP(&r) += 2; break;
    case BIOS_RETRY: r.eflags |= EFL_IF; wait_irq = 1; break;       /* run it again after an interrupt */
    default: hv_stop("BIOS service %02x returned %d", id, res);
    }
    put_regs(&r);
    return 1;
}

/* The VESA protected-mode interface (INT 10h 4F0Ah): programs copy its
   routines ("HLT; db id; RET") into their own code and call them near, in
   protected mode at any privilege level: HLT exits at ring 0 and faults at
   ring 3. Set window, display start, palette (from ES:EDI, copied out of
   the guest through its page tables). 1 if it was one. */
static int vbe_pm_stub(void)
{
    if (real_or_v86()) return 0;
    u32 a = (u32)V64(S_CS + 8) + V32(S_RIP);
    u8 *p0 = glin(a), *p1 = glin(a + 1), *p2 = glin(a + 2);
    if (!p0 || !p1 || !p2 || *p0 != 0xF4 || *p1 < 0x47 || *p1 > 0x49 || *p2 != 0xC3) return 0;
    static u8 pal[256 * 4];
    u32 pal_lin = 0;
    if (*p1 == 0x49) {
        u32 src = (u32)V64(S_ES + 8) + ((V16(S_CS + 2) & 0x400) ? g[4] : (g[4] & 0xFFFF));
        u32 n = (g[1] & 0xFFFF) > 256 ? 256 : (g[1] & 0xFFFF);
        for (u32 i = 0; i < n * 4; i++) { u8 *q = glin(src + i); pal[i] = q ? *q : 0; }
        pal_lin = (u32)(uintptr_t)pal;
    }
    video_vbe_pm(*p1, g[0], g[1], g[2], pal_lin);
    V32(S_RIP) += 2;                                              /* on to the RET */
    return 1;
}

/* A string instruction that ran off the end of a 64 KB segment in real or
   V86 mode: an 8086 wraps the offset around, a 386 raises #GP, and old
   programs (Caveman Ugh-Lympics) count on the wrap. vmdos's V86 monitor
   emulates it; in the VM the #GP is intercepted before EMM386 gets it
   (which doesn't), and the same code runs here. 1 if it was one. */
static int wrap_string(void)
{
    /* Every other #GP in V86 mode (EMM386's and its clients' own) comes
       through here too: look at the opcode first, through the guest's
       page tables, and build the BIOS view only for a string op. */
    u32 cs = (u32)V64(S_CS + 8), ip = V32(S_RIP) & 0xFFFF;
    u8 op = 0;
    for (int n = 0; n < 15; n++, ip = (ip + 1) & 0xFFFF) {
        u8 *p = glin(cs + ip);
        if (!p) return 0;
        op = *p;
        if (op == 0x66 || op == 0x67 || op == 0xF2 || op == 0xF3 || op == 0xF0 || op == 0x26 || op == 0x2E ||
            op == 0x36 || op == 0x3E || op == 0x64 || op == 0x65) continue;
        break;
    }
    if (op < 0xA4 || op > 0xAF || op == 0xA8 || op == 0xA9) return 0;   /* MOVS CMPS STOS LODS SCAS only */
    if (gview_begin()) return 0;
    struct regs r;
    get_regs(&r);
    if (!v86_wrap_string(&r)) return 0;
    put_regs(&r);
    return 1;
}

/* ---------------- I/O ---------------- */
/* video=vbe: the ports io_allow gave DOS (the VGA, the card's I/O BARs)
   go straight to the card, as in V86 mode; the I/O permission map lets
   them through without an exit (VT-x: its I/O bitmaps, if it has them),
   and these catch the rest. */
static u32 hv_port_in(u16 port, int sz)
{
    if (!io_allowed(port)) return port_in(port, sz);
    return sz == 1 ? inb(port) : sz == 2 ? inw(port) : inl(port);
}
static void hv_port_out(u16 port, u32 v, int sz)
{
    if (!io_allowed(port)) { port_out(port, v, sz); return; }
    if (sz == 1) outb(port, (u8)v); else if (sz == 2) outw(port, (u16)v); else outl(port, v);
}
/* Bits 0-65535 as AMD's IOPM and VT-x's I/O bitmaps A and B lay them out:
   every port exits but those io_allow opened (video=vbe's card, serial=dos's UARTs). */
void hv_io_bitmap(u8 *bm)
{
    memset(bm, 0xFF, 8192);
    for (u32 p = 0; p < 0x10000; p++)
        if (io_allowed((u16)p)) bm[p >> 3] &= (u8)~(1 << (p & 7));
}

static void io_exit(void)
{
    u32 info = V32(C_INFO1), next = V32(C_INFO2);
    u16 port = (u16)(info >> 16);
    int in = info & 1, str = info & 4, rep = info & 8;
    int sz = (info & 0x10) ? 1 : (info & 0x20) ? 2 : 4;
    if (!str) {
        u32 m = sz == 1 ? 0xFF : sz == 2 ? 0xFFFF : 0xFFFFFFFFu;
        if (in) V32(S_RAX) = (V32(S_RAX) & ~m) | (hv_port_in(port, sz) & m);
        else hv_port_out(port, V32(S_RAX) & m, sz);
        V32(S_RIP) = next;
        return;
    }
    /* INS / OUTS */
    int a32 = (info >> 8) & 1;                                    /* bits 7-9: A16 A32 A64 */
    u32 am = a32 ? 0xFFFFFFFFu : 0xFFFF;
    static const u32 segs[6] = { S_ES, S_CS, S_SS, S_DS, S_FS, S_GS };
    u32 sbase = (u32)V64(segs[(info >> 10) & 7] + 8), dbase = (u32)V64(S_ES + 8);
    int step = (V32(S_RFLAGS) & EFL_DF) ? -sz : sz;
    u32 count = rep ? (g[1] & am) : 1;
    for (; count; count--) {
        if (in) {
            u32 v = hv_port_in(port, sz);
            for (int i = 0; i < sz; i++) { u8 *p = glin(dbase + ((g[4] + i) & am)); if (p) *p = (u8)(v >> (8 * i)); }
            g[4] = (g[4] & ~am) | ((g[4] + step) & am);
        } else {
            u32 v = 0;
            for (int i = 0; i < sz; i++) { u8 *p = glin(sbase + ((g[3] + i) & am)); v |= (u32)(p ? *p : 0xFF) << (8 * i); }
            hv_port_out(port, v, sz);
            g[3] = (g[3] & ~am) | ((g[3] + step) & am);
        }
        if (rep) g[1] = (g[1] & ~am) | ((g[1] - 1) & am);
    }
    V32(S_RIP) = next;
}

/* ---------------- MSRs: the guest sees its own EFER and PAT; the rest
   read 0 (the time stamp counter: the real one) and writes are dropped ---------------- */
static void msr_exit(void)
{
    u32 m = g[1];
    if (V32(C_INFO1) & 1) {                                        /* WRMSR */
        u64 v = (u64)g[2] << 32 | V32(S_RAX);
        if (m == 0xC0000080) V64(S_EFER) = v | 0x1000;            /* SVME stays on for the guest */
        else if (m == 0x277) V64(S_GPAT) = v;
        else dbg(1, "VMHV: WRMSR %x <- %x:%x ignored\n", m, g[2], V32(S_RAX));
    } else {
        u32 lo = 0, hi = 0;
        if (m == 0x10) __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
        else if (m == 0xC0000080) lo = (u32)V64(S_EFER) & ~0x1000u;
        else if (m == 0x277) { lo = (u32)V64(S_GPAT); hi = (u32)(V64(S_GPAT) >> 32); }
        else dbg(1, "VMHV: RDMSR %x\n", m);
        V32(S_RAX) = lo; g[2] = hi;
    }
    V32(S_RIP) += 2;
}

/* ---------------- nested page faults ----------------
   The trapped VGA window (planar modes), and writes to the empty upper
   memory area: guest-physical C0000-EFFFF reads FFh like a PC's empty bus
   (so EMM386 finds it free for UMBs and the EMS page frame) and drops
   writes. Both emulate the instruction (mememu.c), reading the guest's
   memory through its own page tables (emu_ptr). */
static u8 *hole_page, *vrom;
u8 *hv_hole_page(void) { return hv_active ? hole_page : 0; }
u32 hv_lfb(void) { return HV_LFB; }
u32 hv_vm_top(void) { return VM_TOP; }
u8 *hv_gpa_ptr(u32 gpa) { return gpa_ptr(gpa); }
static int gwalk(u32 lin, u32 *gpa);
/* disklog: the guest's byte at linear lin, through its own page tables
   (independent of gview); -1 if not mapped. */
int hv_guest_byte(u32 lin, u32 *gpa_out)
{
    u32 gpa;
    if (!hv_active || gwalk(lin, &gpa)) return -1;
    if (gpa_out) *gpa_out = gpa;
    u8 *p = gpa_ptr(gpa);
    if (gpa < 0x200000) {                                         /* as the VM sees it: the host's low table */
        u64 e = hv_host_pt0()[gpa >> 12];
        if (!(e & 1)) return -1;
        p = (u8 *)(uintptr_t)((u32)(e & ~0xFFFull) + (gpa & 0xFFF));
    }
    return p ? *p : -1;
}
#define VROM_SIZE 0x8000u
#define HOLE_LO 0xC0000u
#define HOLE_HI 0xF0000u

/* The emulator's view of guest memory: guest linear -> guest physical
   (the guest's paging), then the VGA window's logic, or the page the VM
   has there (below 2 MB as the host's page table maps it now: A20, a
   mapped VGA plane, the read-only empty area). */
static u8 *emu_ptr(u32 lin, u32 *gpa, int write)
{
    if (gwalk(lin, gpa)) return 0;
    if (*gpa < 0x200000) {
        u64 e = hv_host_pt0()[*gpa >> 12];
        if (!(e & 1) || (write && !(e & 2))) return 0;
        return (u8 *)(uintptr_t)((u32)(e & ~0xFFFull) + (*gpa & 0xFFF));
    }
    return gpa_ptr(*gpa);
}
int hv_emu_check(u32 lin, int write)
{
    u32 gpa = ~0u;
    u8 *p = emu_ptr(lin, &gpa, write);
    if (gpa >= 0xA0000 && gpa < 0xC0000 && vga16_window(gpa)) return 2;
    if (v3_window(gpa)) return 2;                                 /* the Voodoo 3's BARs */
    return p ? 1 : 0;
}
int hv_emu_gpa(u32 lin, u32 *gpa) { return gwalk(lin, gpa); }   /* 0: *gpa is where lin is */
u8 hv_emu_rd8(u32 lin)
{
    u32 gpa;
    u8 *p = emu_ptr(lin, &gpa, 0);
    if (gpa >= 0xA0000 && gpa < 0xC0000 && vga16_window(gpa)) return vga16_read(gpa);
    return p ? *p : 0xFF;
}
void hv_emu_wr8(u32 lin, u8 v)
{
    u32 gpa;
    u8 *p = emu_ptr(lin, &gpa, 1);
    if (gpa >= 0xA0000 && gpa < 0xC0000 && vga16_window(gpa)) vga16_write(gpa, v);
    else if (p) *p = v;                                           /* else dropped (empty space) */
}

static void emulate_at(u32 gpa, int vga)
{
    u32 csb = (u32)V64(S_CS + 8), eip = V32(S_RIP);
    if (V32(S_CR4) & 0x20) hv_stop("the guest uses PAE paging (not supported yet)");
    u32 r[8] = { V32(S_RAX), g[1], g[2], g[0], V32(S_RSP), g[5], g[3], g[4] };
    u32 rip = eip, fl = V32(S_RFLAGS);
    int code32 = !real_or_v86() && (V16(S_CS + 2) & 0x400);
    struct emu_cpu e = { { &r[0], &r[1], &r[2], &r[3], &r[4], &r[5], &r[6], &r[7] }, &rip, &fl,
                         { (u32)V64(S_ES + 8), csb, (u32)V64(S_SS + 8), (u32)V64(S_DS + 8),
                           (u32)V64(S_FS + 8), (u32)V64(S_GS + 8) }, code32 };
    if (!(vga ? vga16_fault(&e, gpa) : mem_emulate(&e))) {
        u32 a = csb + (code32 ? eip : (eip & 0xFFFF));
        u8 b[8];
        for (int i = 0; i < 8; i++) {
            u32 ga;
            b[i] = !gwalk(a + i, &ga) && v3_window(ga) ? (u8)v3_mmio_read(ga, 1) : hv_emu_rd8(a + i);
        }
        hv_stop("an access the emulator can't do, address %x: %02x %02x %02x %02x %02x %02x %02x %02x (%d-bit)",
                gpa, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], code32 ? 32 : 16);
    }
    V32(S_RAX) = r[0]; g[1] = r[1]; g[2] = r[2]; g[0] = r[3]; V32(S_RSP) = r[4];
    g[5] = r[5]; g[3] = r[6]; g[4] = r[7];
    V32(S_RIP) = rip; V32(S_RFLAGS) = fl;
}

static void npf_exit(void)
{
    u32 gpa = (u32)V64(C_INFO2);
    if (gpa >= 0xA0000 && gpa < 0xC0000 && vga16_window(gpa)) { emulate_at(gpa, 1); return; }
    if (v3_window(gpa)) { emulate_at(gpa, 1); return; }        /* the Voodoo 3 (voodoo3.h) */
    if (gpa >= HOLE_LO && gpa < HOLE_HI && (V32(C_INFO1) & 2) && vga_native) {
        /* video=vbe: the card's BIOS writing into the upper memory area,
           where the PC's BIOS gave it room at POST (SeaBIOS's PMM: its extra
           stack in E000h; in V86 mode that is RAM anyway): that page is
           RAM from now on, for the card's BIOS to keep using. */
        u32 lin = (u32)V64(S_CS + 8) + V32(S_RIP), rl = vga_native_rom_len();
        if (lin >= HOLE_LO && lin < HOLE_LO + rl && gpa >= HOLE_LO + rl) {
            u32 pg = gpa & ~0xFFFu;
            map_page(pg, guest_phys(pg), 7);
            tlb_flush();
            kprintf("VMHV: video=vbe: the card's BIOS uses %05x-%05x, RAM there now\n", pg, pg + 0xFFF);
            return;                                               /* the write again, onto RAM */
        }
    }
    if (gpa >= HOLE_LO && gpa < HOLE_HI && (V32(C_INFO1) & 2)) {
        static int holelog = -1, n;
        if (holelog < 0) holelog = strstr(cmdline, "holelog") != 0;
        if (holelog && n++ < 300)
            kprintf("hole: write to physical %05x (dropped) from %04x:%08x %s\n", gpa, V16(S_CS), V32(S_RIP),
                    real_or_v86() ? (V32(S_RFLAGS) & EFL_VM ? "v86" : "real") : "pm");
        emulate_at(gpa, 0);
        return;
    }
    if (gpa >= 0xB0000 && gpa < 0xB8000 && (V32(C_INFO1) & 2)) { emulate_at(gpa, 0); return; }   /* empty B000h (video_b000_map) */
    hv_stop("the guest touched memory it doesn't have: physical %x (%s)", gpa,
            (V32(C_INFO1) & 2) ? "write" : "read");
}

/* ---------------- perf ----------------
   VM exits are vmdos's time, not the guest's: what kind, how long, for
   perf_report (v86.c). The VGA's memory (A0000h-BFFFFh, trapped when the
   Voodoo's VGA is in a text or planar mode), other memory (the cards'
   registers), the VGA's ports, other ports, the BIOS (INT 13h and the
   rest, through HLT and #GP), the rest. */
enum { HX_VGAMEM, HX_FB, HX_MMIO, HX_VGAIO, HX_IO, HX_BIOS, HX_OTHER, HX_N };
static const char *const hx_name[HX_N] = { "VGA memory", "Voodoo frame buffer", "card registers", "VGA ports", "other ports",
                                           "BIOS (INT 13h ...)", "other" };
int v3_is_fb(u32 phys);
static u64 hx_tsc[HX_N];
static u32 hx_cnt[HX_N];
static void hx_account(u32 code, u64 t)
{
    int k = HX_OTHER;
    if (code == X_NPF) {
        u32 gpa = (u32)V64(C_INFO2);
        k = gpa - 0xA0000 < 0x20000 ? HX_VGAMEM : v3_is_fb(gpa) ? HX_FB : HX_MMIO;
    }
    else if (code == X_IOIO) { u32 port = (u32)(V64(C_INFO1) >> 16) & 0xFFFF; k = port - 0x3B0 < 0x30 ? HX_VGAIO : HX_IO; }
    else if (code == X_HLT || code == X_EXC(13)) k = HX_BIOS;
    else if (code == X_INTR || code == X_VINTR) return;           /* the host's interrupts: the ISR counts them */
    hx_tsc[k] += t; hx_cnt[k]++;
}
u64 hv_perf_total(void)
{
    u64 t = 0;
    for (int i = 0; i < HX_N; i++) t += hx_tsc[i];
    return t;
}
void hv_perf_print(u64 total, u32 (*pct)(u64, u64))
{
    u64 all = hv_perf_total();
    if (!all) return;
    char b[400]; int n;
    u32 a = pct(all, total);
    n = snprintf(b, sizeof b, "perf: VMHV exits %u.%u%%:", a / 10, a % 10);
    for (int i = 0; i < HX_N; i++) {
        if (!hx_cnt[i]) continue;
        u32 p = pct(hx_tsc[i], total);
        n += snprintf(b + n, sizeof b - n, " %s %u.%u%% (%u/s)", hx_name[i], p / 10, p % 10, hx_cnt[i] / 5);
    }
    kprintf("%s\n", b);
    for (int i = 0; i < HX_N; i++) { hx_tsc[i] = 0; hx_cnt[i] = 0; }
}

/* ---------------- interrupts ---------------- */
static u32 vintr_base = 1u << 24;                                 /* V_INTR_MASKING */

static void inject(void)
{
    if ((u32)V64(C_EVENT) & EV_VALID) return;                     /* something already going in */
    vkbd_refill();
    int vec = vpic_pending();
    if (vec < 0) { V32(C_VINTR) = vintr_base; V32(C_MISC1) &= ~I1_VINTR; return; }
    if ((V32(S_RFLAGS) & EFL_IF) && !(V32(C_SHADOW) & 1)) {
        vpic_ack(vec);
        V64(C_EVENT) = (u32)vec | EV_VALID;                       /* external interrupt */
        V32(C_VINTR) = vintr_base;
        V32(C_MISC1) &= ~I1_VINTR;
    } else {                                                      /* tell us when it can take one */
        V32(C_VINTR) = vintr_base | (1u << 8) | (0xFu << 16) | (1u << 20);
        V32(C_MISC1) |= I1_VINTR;
    }
}

static void wait_for_guest_irq(void)
{
    for (;;) {
        vkbd_refill();
        if (vpic_pending() >= 0 || hv_force) return;
        idle_wait();
    }
}

/* ---------------- setup ---------------- */
static int svm_check(void)
{
    if (!has_cpuid()) return 1;                                    /* a 386 or early 486 */
    u32 a, b, c, d;
    cpuid(0, &a, &b, &c, &d);
    if (b == 0x756E6547) return 5;                                 /* "Genu"ineIntel: VT-x (hvvmx.c) */
    cpuid(0x80000000, &a, &b, &c, &d);
    if (a < 0x8000000A) return 1;
    cpuid(0x80000001, &a, &b, &c, &d);
    if (!(c & 4)) return 1;
    u32 lo, hi;
    rdmsr(0xC0010114, &lo, &hi);                                  /* VM_CR */
    if (lo & 0x10) return 2;                                      /* SVMDIS: off in the firmware */
    cpuid(0x8000000A, &a, &b, &c, &d);
    if (!(d & 1)) return 3;                                       /* no nested paging */
    if (!hv_host_pae()) return 6;
    return 0;
}

static const char *const hv_err[] = {
    "", "this CPU has no hardware virtualization (AMD-V or VT-x)", "AMD-V is turned off in the firmware setup",
    "this CPU's AMD-V has no nested paging", "not enough memory for the VM",
    "", "vmdos runs without PAE paging (nopae)",
    "VT-x is turned off in the firmware setup",
    "this CPU's VT-x lacks EPT or unrestricted guest (Intel CPUs from 2010 on have them)",
    "VT-x could not be started",
    "not with video=vbe (the VM has no way to the video card's own BIOS)",
};
static int vmx;                       /* Intel VT-x (hvvmx.c) instead of AMD-V */
void xms_restart(void);
void ems_restart(void);
int vmx_check(void);
int vmx_setup(u8 *shadow);
void vmx_guest_init(void);
void vmx_run(u8 *shadow, u32 *g);

/* The VM's RAM above 1 MB+64K, mb MB in all (vm_top set): one piece of
   the heap, with room left after it for the nested tables built next
   (NPT, and VT-x's EPT too: a 4 KB table per 2 MB each) and the heap's
   reserve. NULL when it isn't there. */
static u8 *vm_ram(u32 mb)
{
    vm_top = mb << 20;
    u8 *p = phys_try_alloc(VM_TOP - EXT_START);
    if (p && phys_spare() < ((mb >> 1) + 16) * 4096u * 2) { phys_release(p, VM_TOP - EXT_START); p = 0; }
    return p;
}

/* most: MB at most when vmmem= isn't given. Once: the VM's RAM and tables
   stay for the next time. */
static int hv_setup(u32 most)
{
    static int ready;
    if (ready) { vm_window(1); return 0; }
    int e = svm_check();
    if (e == 5) { e = vmx_check(); vmx = !e; }
    if (e) return e;
    if (!hv_host_pae()) return 6;
    if (!ext) {                                                   /* vmmem=N (MB; not given: VM_AUTO_*): halved until it fits */
        /* Not given: half of what the heap has spare now (the outgoing
           DOS's XMS and EMS come from it as they're used, so this is what
           vmdos can do without), 32-512 MB. 32 MB was too little for a
           program on CWSDPMI that wants room (DOSBox and its emulated
           RAM: it swapped to C:\CWSDPMI.SWP). vmmem=N: as much as asked,
           up to VM_MAX_MB (the VESA framebuffer's place), if it's there. */
        u32 mb = phys_spare() >> 21;
        if (mb < VM_AUTO_MIN) mb = VM_AUTO_MIN;
        if (mb > most) mb = most;
        const char *m = strstr(cmdline, "vmmem=");
        if (m) { mb = 0; for (m += 6; *m >= '0' && *m <= '9'; m++) if (mb < 100000) mb = mb * 10 + (u32)(*m - '0'); }
        if (mb < 9) mb = 9;
        if (mb > VM_MAX_MB) mb = VM_MAX_MB;
        u32 asked = mb;
        ext = vm_ram(mb);
        if (!ext) {                                               /* the DOS being replaced still holds its XMS and EMS: */
            ems_restart();                                        /* they go back now rather than in vm_reset_machine, */
            xms_restart();                                        /* so the VM isn't made smaller for memory about to be free */
            ext = vm_ram(mb);
        }
        while (!ext && mb > 9) {
            mb = mb / 2 < 9 ? 9 : mb / 2;
            ext = vm_ram(mb);
        }
        if (ext && mb < asked) kprintf("VMHV: only %u MB free in one piece for the VM (vmmem=%u)\n", mb, asked);
        if (ext) kprintf("VMHV: the VM has %u MB of RAM%s\n", mb, m ? "" : " (vmmem=N for another size)");
    }
    if (!ext) return 4;
    if (vmx) {                                                    /* the VMCB is VT-x's shadow of the VMCS */
        vmcb = phys_alloc(4096);
        npt_init();                                               /* (maps the VM's memory into the host) */
        if ((e = vmx_setup(vmcb))) { vm_window(0); return e; }
        ready = 1;
        return 0;
    }
    vmcb = phys_alloc(4096); hsave = phys_alloc(4096); hvsave = phys_alloc(4096);
    iopm = phys_alloc(12288); msrpm = phys_alloc(8192);
    memset(iopm, 0xFF, 12288);                                    /* every port exits ... */
    hv_io_bitmap(iopm);                                           /* ... but video=vbe's card's, serial=dos's UARTs */
    memset(msrpm, 0xFF, 8192);                                    /* every MSR exits */
    npt_init();
    u32 lo, hi;
    rdmsr(0xC0000080, &lo, &hi);
    wrmsr(0xC0000080, lo | 0x1000, hi);                           /* EFER.SVME */
    wrmsr(0xC0010117, (u32)(uintptr_t)hsave, 0);                  /* VM_HSAVE_PA */
    ready = 1;
    return 0;
}

/* CPUID's answer for the guest. A program (ring 3 or V86 mode) asking with
   CR4.OSFXSR clear is told of no SSE: the system it runs under doesn't know
   it, and any SSE instruction is #UD. Under Windows 3.x, OpenSSL (SSH, SFTP,
   SCP) found AES-NI in CPUID, used it, and died of SIGILL. Ring 0 and real
   mode see it all: a system asks there before it sets OSFXSR. */
void hv_cpuid_filter(u32 leaf, u32 *o)                            /* o: EAX, EBX, ECX, EDX */
{
    if (V8(S_CPL) != 3 || (V32(S_CR4) & 0x200)) return;
    if (leaf == 1) {
        /* SSE3, PCLMULQDQ, SSSE3, FMA, SSE4.1, SSE4.2, AES, XSAVE, OSXSAVE, AVX, F16C; FXSR, SSE, SSE2 */
        o[2] &= ~(1u << 0 | 1u << 1 | 1u << 9 | 1u << 12 | 1u << 19 | 1u << 20 | 1u << 25 | 7u << 26 | 1u << 29);
        o[3] &= ~(7u << 24);
    } else if (leaf == 7) {
        /* AVX2, AVX-512, SHA; GFNI, VAES, VPCLMULQDQ and AVX-512's; AVX-512's */
        o[1] &= ~(1u << 5 | 3u << 16 | 1u << 21 | 0xFu << 26 | 3u << 30);
        o[2] &= ~(1u << 1 | 1u << 6 | 0x1Fu << 8 | 1u << 14);
        o[3] &= ~(3u << 2 | 1u << 8 | 1u << 23);
    } else if (leaf == 0x80000001u) {
        o[2] &= ~(1u << 6 | 1u << 7 | 1u << 11 | 1u << 16);       /* SSE4A, misaligned SSE, XOP, FMA4 */
        o[3] &= ~(1u << 25);                                      /* fast FXSAVE */
    }
}

static void cpuid_exit(void)                                      /* AMD-V; VT-x: do_cpuid in hvvmx.c */
{
    u32 leaf = V32(S_RAX), o[4];
    __asm__ volatile("cpuid" : "=a"(o[0]), "=b"(o[1]), "=c"(o[2]), "=d"(o[3]) : "a"(leaf), "c"(g[1]));
    if (leaf == 1) o[2] = (o[2] & ~(1u << 27)) | ((V32(S_CR4) >> 18 & 1) << 27);   /* OSXSAVE: the guest's CR4 */
    hv_cpuid_filter(leaf, o);
    V64(S_RAX) = o[0]; g[0] = o[1]; g[1] = o[2]; g[2] = o[3];
    V64(S_RIP) = V32(S_RIP) + 2;
}

static void vmcb_init(struct regs *r)
{
    memset(vmcb, 0, 4096);
    V32(C_EXC) = 1u << 13;                                        /* #GP: HLT in v86 mode (BIOS stubs) */
    if (strstr(cmdline, "vgalog")) V32(C_EXC) |= 1u << 0 | 1u << 6 | 1u << 14;   /* vgalog: the guest's ring-0 faults, logged */
    faultlog = strstr(cmdline, "faultlog") != 0;
    if (kdos_on) V32(C_EXC) |= 1u << 6;                           /* shell=kernel: its callbacks are #UD (kdos_host.c) */
    if (faultlog) V32(C_EXC) |= 1u << 6;                          /* faultlog: #UD and #GP in protected mode, logged */
    V32(C_MISC1) = I1_INTR | I1_HLT | I1_IOIO | I1_MSR | I1_SHUTDOWN | I1_CPUID;
    V32(C_MISC2) = I2_SVM;
    V64(C_IOPM) = (u32)(uintptr_t)iopm;
    V64(C_MSRPM) = (u32)(uintptr_t)msrpm;
    V32(C_ASID) = 1;
    V8(C_TLB) = 1;
    V32(C_VINTR) = vintr_base;
    V64(C_NP) = 1;
    V64(C_NCR3) = (u32)(uintptr_t)npt_pdpt;

    setseg(S_CS, (u16)r->cs, (u32)(u16)r->cs << 4, 0xFFFF, 0x009B);
    setseg(S_SS, (u16)r->ss, (u32)(u16)r->ss << 4, 0xFFFF, 0x0093);
    setseg(S_DS, (u16)r->v86_ds, (u32)(u16)r->v86_ds << 4, 0xFFFF, 0x0093);
    setseg(S_ES, (u16)r->v86_es, (u32)(u16)r->v86_es << 4, 0xFFFF, 0x0093);
    setseg(S_FS, (u16)r->v86_fs, (u32)(u16)r->v86_fs << 4, 0xFFFF, 0x0093);
    setseg(S_GS, (u16)r->v86_gs, (u32)(u16)r->v86_gs << 4, 0xFFFF, 0x0093);
    setseg(S_GDTR, 0, 0, 0xFFFF, 0);
    setseg(S_IDTR, 0, 0, 0x3FF, 0);
    setseg(S_LDTR, 0, 0, 0xFFFF, 0x0082);
    setseg(S_TR, 0, 0, 0xFFFF, 0x008B);
    V8(S_CPL) = 0;
    V64(S_EFER) = 0x1000;
    V64(S_CR0) = 0x10;                                            /* real mode, ET */
    V64(S_DR6) = 0xFFFF0FF0; V64(S_DR7) = 0x400;
    V64(S_RFLAGS) = 0x202;
    V64(S_RIP) = r->eip & 0xFFFF;
    V64(S_RSP) = r->esp & 0xFFFF;
    V64(S_RAX) = r->eax;
    V64(S_GPAT) = 0x0007040600070406ull;
    g[0] = r->ebx; g[1] = r->ecx; g[2] = r->edx; g[3] = r->esi; g[4] = r->edi; g[5] = r->ebp;
}

/* The FDCONFIG.SYS menu choice for the VM: the first "MENU n = ..." line
   that mentions VMHV. 0 if none (or no FDCONFIG.SYS). Also notes
   MENUDEFAULT's timeout, so the choice goes in just before it runs out. */
int fdconfig_read(u8 *buf, u32 max);
static int menu_choice(void)
{
    static u8 buf[4096 + 1];
    if (!fdconfig_read(buf, 4096)) return 0;
    int choice = 0;
    for (char *l = (char *)buf; *l; ) {
        if (!strncmp(l, "MENUDEFAULT", 11) || !strncmp(l, "menudefault", 11)) {
            char *c = l;
            while (*c && *c != '\n' && *c != ',') c++;
            if (*c == ',') {
                u32 sec = 0;
                for (c++; *c == ' '; c++) ;
                while (*c >= '0' && *c <= '9') sec = sec * 10 + (u32)(*c++ - '0');
                menu_ms = sec ? sec * 1000 - 500 : 0;
            }
        }
        if (!choice && (l[0] | 32) == 'm' && (l[1] | 32) == 'e' && (l[2] | 32) == 'n' && (l[3] | 32) == 'u' &&
            l[4] == ' ' && l[5] >= '1' && l[5] <= '9')
            for (char *p = l; *p && *p != '\n'; p++)
                if ((p[0] | 32) == 'v' && (p[1] | 32) == 'm' && (p[2] | 32) == 'h' && (p[3] | 32) == 'v') { choice = l[5]; break; }
        while (*l && *l != '\n') l++;
        if (*l) l++;
    }
    return choice;
}

/* Restart the PC's DOS in the VM. Returns only on failure (an hv_err code). */
void vpic_reset(void);
void xms_restart(void);
void ems_restart(void);
void mouse_restart(void);
void cdaudio_stop(void);
void sb_out_stop(void);
void gus_stop(void);
extern int xms_hidden;

/* The VM's video ROM. Filled each time, not just the first: on a restart
   bios_init clears the first MB while this is still mapped at C000h. */
static void vrom_make(void)
{
    if (!vrom) vrom = phys_alloc(VROM_SIZE);
    memset(vrom, 0xFF, VROM_SIZE);
    u16 svc10 = rd16(0xF0000u + 0x10 * 2);
    u8 hdr[] = { 0x55, 0xAA, VROM_SIZE / 512, 0xCB,              /* init entry: RETF */
                 0xEA, (u8)svc10, (u8)(svc10 >> 8), 0x00, 0xF0 };   /* C000:0004: JMP F000:int10 */
    memcpy(vrom, hdr, sizeof hdr);
    memcpy(vrom + 0x1E, "IBM VGA", 7);                            /* where some software looks for the name */
    u8 sum = 0;
    for (u32 i = 0; i < VROM_SIZE - 1; i++) sum += vrom[i];
    vrom[VROM_SIZE - 1] = (u8)-sum;
}

/* The empty bus: reads FFh (filled each time too). */
static void hole_make(void)
{
    if (!hole_page) hole_page = phys_alloc(4096);
    memset(hole_page, 0xFF, 4096);
}

/* The VM's machine as at power-on: vmdos's devices and BIOS reset, its
   extended memory cleared, the upper memory area empty and the video ROM
   at C000h as the VM has them. */
static int takeover;                          /* the VM runs the DOS V86 mode had (hv_win_enter): 1 Enhanced mode, 2 Standard */
static int win_ran;                           /* ... and protected mode has been seen, or time enough for it */
static u32 win_t0, win_pm;                    /* when it started; protected mode last seen */
void xms_pool(u8 *mem, u32 len, u32 gpa);
void xms_pool_off(void);
static void vm_reset_machine(void)
{
    takeover = 0;
    nodrive_reset();
    xms_pool_off();
    disk_flush();
    rlock_take(&sound_lock);                     /* the helper CPU's render */
    cdaudio_stop();
    sb_out_stop();
    gus_stop();
    rlock_drop(&sound_lock);
    mouse_restart();
    ems_restart();
    xms_restart();
    xms_hidden = 1;                                               /* the VM brings its own (HIMEM) */
    vpic_reset();
    vdev_init();
    bios_init();
    memset(ext, 0, VM_TOP - EXT_START);
    hole_make();
    for (u32 a = HOLE_LO; a < HOLE_HI; a += 4096) map_page(a, (u32)(uintptr_t)hole_page, 5);   /* read-only */
    /* A video BIOS ROM at C000h (32 KB), as on any PC with a VGA card: the
       55AAh signature, a checksum, and INT 10h entering it (a far jump to
       vmdos's INT 10h stub). Windows' display code expects one there. */
    u32 v3len = 0;
    if (!v3_rom(&v3len) && vga_native) v3len = vga_native_rom_len();   /* video=vbe: likewise, the card's BIOS (vga_native_bios) */
    if (v3len && (v3_on || vga_native)) {                         /* voodoo3: the card's own BIOS there (bios_init copied it) */
        for (u32 a = 0; a < v3len; a += 4096)                    /* video=vbe: writable, as shadow RAM while its init runs again */
            map_page(HOLE_LO + a, guest_phys(HOLE_LO + a), vga_native ? 7 : 5);
    } else {
    vrom_make();
    for (u32 a = 0; a < VROM_SIZE; a += 4096) map_page(HOLE_LO + a, (u32)(uintptr_t)vrom + a, 5);
    wr16(0x10 * 4, 0x0004); wr16(0x10 * 4 + 2, 0xC000);     /* INT 10h into the ROM */
    }
    tlb_flush();
}

/* Into the VM at r0's registers (real mode). */
static void vm_go(struct regs *r0)
{
    vmcb_init(r0);
    if (vmx) vmx_guest_init();
    hv_active = 1;
    video_b000_map();                                             /* B000h: empty bus, as on a color VGA */
}

/* VMFD A: /BOOT in the VM: it restarts from the floppy, on a machine as at
   power-on (VMHV's, not V86 mode's). -1: the drive is empty (nothing
   changed). The BIOS stub leaves the new registers alone (hv_reset_done). */
int hv_restart_floppy(int d)
{
    static u8 sec[512];
    static struct regs r0;
    if (!hv_active || fd_boot_sector(d, sec)) return -1;
    kprintf("VMHV: restarting the VM from floppy %c:\n", 'A' + d);
    vm_reset_machine();
    memset(&r0, 0, sizeof r0);
    if (bios_boot_floppy(&r0, d)) return -1;
    vm_go(&r0);
    hv_reset_done = 1;
    return 0;
}

/* A soft restart in the VM (Ctrl+Shift+F6 reboot, REBOOT /S; bios.c):
   DOS again from C: (or a floppy) on the VM's machine as at power-on. The
   menu choice: the one asked for at once, else as hv_start picks it. */
extern volatile int soft_boot_req;
extern u8 boot_menu_key;
int bios_soft_boot(struct regs *r, void (*reset)(void));
static void hv_soft_boot(void)
{
    static struct regs r0;
    u8 key = boot_menu_key;
    if (kdos_on && !key) {                                        /* shell=kernel: it starts again (no FreeDOS menu) */
        soft_boot_req = 0;                                        /* (bios_soft_boot's job, not called here) */
        fs9p_flush_all();
        fs9p_dos_gone();                                          /* the old DOS's drives: unmounted, clean */
        kh_ext4_down(1);
        vm_reset_machine();
        memset(&r0, 0, sizeof r0);
        kdos_boot(&r0.cs, &r0.eip, &r0.ss, &r0.esp);
        menu_key = 0;
        vm_go(&r0);
        return;
    }
    int e = bios_soft_boot(&r0, vm_reset_machine);               /* sees key: FreeDOS, not kdos, for a menu choice */
    boot_menu_key = 0;                                            /* VMHV types it itself (menu_key) */
    if (e) { video_osd("Soft restart: that floppy drive is empty"); return; }
    menu_t0 = 0;
    menu_wait = !key;
    menu_key = key;
    if (!key) { int c = menu_choice(); if (c >= '1' && c <= '9') menu_key = (u8)(c - '1' + 2); }
    if ((r0.edx & 0xFF) != 0x80) menu_key = 0;                   /* a floppy: no FDCONFIG menu to answer */
    vm_go(&r0);
}

static void hv_loop(void);
int hv_start(int key)
{
    if (kdos_wanted()) kdos_on = 1;                               /* shell=kernel: it, not FreeDOS, in the VM */
    int e = hv_setup(VM_AUTO_MAX);
    if (e) { kprintf("VMHV: %s\n", hv_err[e]); return e; }
    kprintf("VMHV: restarting DOS in a virtual machine (%s, 640 KB + %u KB)\n", vmx ? "Intel VT-x" : "AMD-V", (VM_TOP >> 10) - 1024);
    smp_park();                                                   /* VMHV on the boot CPU alone */
    vm_reset_machine();
    menu_wait = !key;
    menu_t0 = 0;
    if (!key && !kdos_on) key = menu_choice();                   /* shell=kernel: no FreeDOS menu to answer */
    dbg(1, "VMHV: menu choice %c, after %u ms\n", key ? key : '-', menu_ms);
    if (key >= '1' && key <= '9') menu_key = (u8)(key - '1' + 2); /* scan codes 02h-0Ah */
    static struct regs r0;
    memset(&r0, 0, sizeof r0);
    if (kdos_on) {                                                /* shell=kernel: started again, in the VM */
        menu_key = 0;
        kdos_boot(&r0.cs, &r0.eip, &r0.ss, &r0.esp);
    } else bios_boot(&r0);
    vm_go(&r0);
    hv_loop();
    return 4;                                                     /* (never: it only leaves a takeover) */
}

/* Run the VM. Returns only when Windows gives the CPU back (hv_win_leave). */
/* Windows ended without a word (no AX=1, no INT 2Fh 1606h)? In Enhanced
   mode the CPU isn't in real mode again until Windows is done with it: DOS
   looking at the keyboard there is DOS on its own, and goes back to V86
   mode. (Standard mode runs DOS programs in real mode: 1606h only.) */
static int win_is_gone(void)
{
    if (takeover != 1 || !win_ran || (V32(S_CR0) & 1) || ticks - win_pm < 500) return 0;   /* (a DPMI program's visits to real mode are short) */
    /* shell=kernel: only at its prompt. A program run in between (from a
       batch file: no keyboard asked for till then) may have a DPMI host of
       its own here, CWSDPMI's, and hung when V86 mode took it over. */
    if (kdos_on && !kh_at_shell()) return 0;
    kprintf("VMHV: Windows is gone without giving the CPU back\n");
    if (kdos_on) kh_ems_back();                                   /* (1606h would have) */
    xms_pool_off();
    leaving = 1;
    return 1;
}
static void hv_loop(void)
{
    for (;;) {
        if (hv_force) force_exit();
        if (soft_boot_req && usb_quiet() && !disk_busy() && !hd_busy()) {
            if (takeover) {                                       /* restarted while Windows ran: in V86 mode, as DOS was */
                wr16(0x7C00, 0xFEEB);                             /* (v86.c does it on the way out; till then DOS stands still) */
                put_seg(S_CS, 0); put_seg(S_SS, 0);
                V32(S_RIP) = 0x7C00; V32(S_RSP) = 0x7C00; V32(S_RFLAGS) = 2;
                return;
            }
            hv_soft_boot();
        }
        if (takeover && (V32(S_CR0) & 1)) { win_ran = 1; win_pm = ticks; }
        if (takeover && ticks - win_t0 > 3000) win_ran = 1;
        if (debug_level >= 3 && !v3_on) {                         /* debug=3: the text screen to the log, every 20 s */
            static u32 last_dump;
            if (ticks - last_dump >= 20000) {
                last_dump = ticks;
                kprintf("---- screen (mode %02x) ----\n", video_mode);
                for (int y = 0; y < 25; y++) {
                    char line[81];
                    int n = 0;
                    for (int x = 0; x < 80; x++) { u8 c = rd8(0xB8000 + (y * 80 + x) * 2); line[x] = c >= 32 && c < 127 ? (char)c : ' '; if (c > 32) n = x + 1; }
                    line[n] = 0;
                    kprintf("%s\n", line);
                }
            }
        }
        if (wait_irq) {
            wait_irq = 0;
            wait_for_guest_irq();
        }
        thermal_rest();                                           /* the CPU is too hot (thermal.c) */
        {   /* VMSPEED, Ctrl+Shift+F11: as at the end of a tick in V86 mode (v86.c), once a tick */
            static u32 slowed;
            if (ticks != slowed) { speed_throttle(); slowed = ticks; }
        }
        {   /* the monitor in the size of the guest's mode: from the timer interrupt in V86 mode (v86.c). Here only
               keyboard polls got there, so Windows' screen stayed stretched until a key was pressed */
            void video_match_tick(void);
            static u32 matched;
            if (ticks != matched && usb_quiet()) { matched = ticks; video_match_tick(); }
        }
        if (!takeover && !hd_busy()) nodrive_tick();              /* empty drives have no letter */
        inject();
        V8(C_TLB) = hv_tlb_dirty ? 1 : 0;
        hv_tlb_dirty = 0;
        V32(C_CLEAN) = 0;
        if (vmx) vmx_run(vmcb, g);
        else svm_run((u32)(uintptr_t)vmcb, (u32)(uintptr_t)hvsave, g);

        u64 hx_t0 = perf_on ? tsc_read() : 0;
        u64 ei = V64(C_EXITINT);                                  /* an event cut short: send it again */
        V64(C_EVENT) = (ei & EV_VALID) ? ei : 0;
        u32 code = V32(C_EXIT);
        {
            static u32 last;
            u32 n = ++hx.n;
            hx.code = code; hx.info1 = (u32)V64(C_INFO1); hx.info2 = (u32)V64(C_INFO2);
            if (code == X_NPF) hx.npf++;
            if (debug_level >= 3 && n < 300)
                kprintf("x%u %x %04x:%04x i1 %x i2 %x fl %x\n", n, code, V16(S_CS), V32(S_RIP), (u32)V64(C_INFO1), (u32)V64(C_INFO2), V32(S_RFLAGS));
            if (code == X_IOIO) hx.nio++; else if (code == X_HLT) hx.nhlt++; else if (code == X_EXC(13)) hx.ngp++; else if (code == X_INTR) hx.nintr++;
            if (debug_level >= 2 && ticks - last >= 2000) {
                last = ticks;
                kprintf("VMHV: %u exits (io %u hlt %u gp %u intr %u), last %x, at %04x:%08x CR0 %x FL %x\n",
                        n, hx.nio, hx.nhlt, hx.ngp, hx.nintr, code, V16(S_CS), V32(S_RIP), V32(S_CR0), V32(S_RFLAGS));
            }
        }
        {   /* wdtest: vmdos hangs 20 s after VMHV started, interrupts off (smp.c's watchdog's test) */
            static int wdt = -1; static u32 wd0;
            if (wdt < 0) { wdt = strstr(cmdline, "wdtest") != 0; wd0 = ticks; }
            if (wdt && ticks - wd0 > 20000) { kprintf("wdtest: hanging now\n"); for (;;) __asm__ volatile("pause"); }
        }
        switch (code) {
        case X_INTR: break;
        case X_VINTR:
            V32(C_VINTR) = vintr_base;
            V32(C_MISC1) &= ~I1_VINTR;
            break;
        case X_IOIO: io_exit(); break;
        case X_MSR: msr_exit(); break;
        case X_CPUID: cpuid_exit(); break;
        case X_HLT:
            if (bios_stub() || vbe_pm_stub()) break;
            V32(S_RIP) += 1;
            if (!(V32(S_RFLAGS) & EFL_IF)) hv_stop("the guest has halted (HLT with interrupts off): it is safe to restart");
            wait_irq = 1;
            break;
        case X_EXC(13):
            if ((V32(S_RFLAGS) & EFL_VM) ? bios_stub() : vbe_pm_stub()) break;
            if (real_or_v86() && wrap_string()) break;
            if (!real_or_v86() && V8(S_CPL) == 0) guest_fault_log("#GP", (u32)V64(C_INFO1), 0);
            else prog_fault_log("#GP", (u32)V64(C_INFO1));
            if (debug_level >= 2) {
                static int shown;
                if (shown++ < 8) {
                    u32 a = (u32)V64(S_CS + 8) + V32(S_RIP);
                    u8 *p = glin(a);
                    kprintf("VMHV: #GP err %x at %04x:%08x (lin %x): %02x %02x %02x %02x, IDTR %x/%x\n",
                            (u32)V64(C_INFO1), V16(S_CS), V32(S_RIP), a, p ? p[0] : 0, p ? p[1] : 0, p ? p[2] : 0, p ? p[3] : 0,
                            (u32)V64(S_IDTR + 8), V32(S_IDTR + 4));
                    u32 sp = (u32)V64(S_SS + 8) + (V16(S_SS + 2) & 0x400 ? V32(S_RSP) : (V32(S_RSP) & 0xFFFF));
                    u32 st[4];
                    for (int i = 0; i < 4; i++) { u8 *q = glin(sp + i * 4); st[i] = q ? *(u32 *)q : 0xDEAD; }
                    u32 gd = (u32)V64(S_GDTR + 8);
                    u8 *d8 = glin(gd + 8);
                    kprintf("      SS %04x attr %x ESP %x stack %x %x %x %x; GDT %x/%x [8] = %08x %08x; CS attr %x CPL %u\n",
                            V16(S_SS), V16(S_SS + 2), V32(S_RSP), st[0], st[1], st[2], st[3], gd, V32(S_GDTR + 4),
                            d8 ? ((u32 *)d8)[0] : 0, d8 ? ((u32 *)d8)[1] : 0, V16(S_CS + 2), V8(S_CPL));
                }
            }
            V64(C_EVENT) = 13 | EV_EXC | EV_ERR | EV_VALID | (u64)(u32)V64(C_INFO1) << 32;
            break;
        case X_NPF: npf_exit(); break;
        case X_EXC(0): case X_EXC(6):                             /* vgalog: logged, then the guest's own */
            if (code == X_EXC(6) && real_or_v86() && kdos_vm_ud()) break;   /* shell=kernel: a callback */
            if (!real_or_v86() && V8(S_CPL) == 0 && !faultlog) guest_fault_log(code == X_EXC(0) ? "#DE" : "#UD", 0, 0);
            else if (code == X_EXC(6)) prog_fault_log("#UD", 0);
            V64(C_EVENT) = (u32)(code - X_EXC(0)) | EV_EXC | EV_VALID;
            break;
        case X_EXC(14):
            if (!real_or_v86() && V8(S_CPL) == 0) guest_fault_log("#PF", (u32)V64(C_INFO1), (u32)V64(C_INFO2));
            V64(S_CR2) = V64(C_INFO2);                            /* the intercept doesn't set it */
            V64(C_EVENT) = 14 | EV_EXC | EV_ERR | EV_VALID | (u64)(u32)V64(C_INFO1) << 32;
            break;
        case X_SHUT:
            kprintf("VMHV: the guest triple-faulted: restarting\n");
            reboot();
        case 0xF00: break;                                        /* VT-x: done in hvvmx.c (CPUID, CR access) */
        case 0xF01:                                               /* VT-x: entry failed, or an exit it can't do */
            hv_stop("VT-x: %s %u (%x)", (V32(C_INFO1) >> 16) == 1 ? "VM entry failed, VMX instruction error" :
                    (V32(C_INFO1) >> 16) == 2 ? "VM entry failed on the guest state, reason" : "unexpected VM exit, reason",
                    V32(C_INFO1) & 0xFFFF, (u32)V64(C_INFO2));
        default:
            if (code >= 0x80 && code <= 0x86) {                   /* SVM instructions: not for the guest */
                V64(C_EVENT) = 6 | EV_EXC | EV_VALID;
                break;
            }
            hv_stop("unexpected exit %x (info %x %x)", code, (u32)V64(C_INFO1), (u32)V64(C_INFO2));
        }
        gview_end();
        if (perf_on) hx_account(code, tsc_read() - hx_t0);
        __asm__ volatile("sti; nop; cli" ::: "memory");          /* the host's interrupts */
        if (leaving) { leaving = 0; return; }
    }
}

/* ---------------- Windows 3.x takes the CPU ----------------
   386 Enhanced mode starts from real mode. When a memory manager has DOS in
   V86 mode, Windows asks it over INT 2Fh AX=1605h for a routine that turns
   V86 mode off, and calls it (AX=0) just before it switches to protected
   mode itself; AX=1 turns it on again when Windows ends. (The interface is
   in the Windows 3.1 Device Driver Adaptation Guide.) Standard mode has no
   such routine: real mode by the time INT 2Fh 1605h returns.

   V86 mode is all vmdos can turn off; the BIOS and the devices are its own.
   So "real mode" is VMHV's VM, not restarted but handed the DOS that is
   running: its first 1 MB + 64 KB is guest_ram in V86 mode and in the VM
   alike, and the same BIOS stubs and virtual devices serve both. What
   changes is extended memory (kernel RAM out of the guest's sight in V86
   mode): from 1605h on, XMS blocks come from the VM's RAM and Lock gives
   the address the VM has them at (xms.c, xms_pool).

   It runs in the V86 monitor's own trap (win_api, v86.c): hv_win_enter
   returns, with the registers the VM left off at, and V86 mode goes on. */
#define WIN_MB 64                              /* the VM's RAM for it, without vmmem= (XMS 2.0 can't tell of more) */
int dpmi_client_active(void);
int ems_idle(void);
int fs9p_win_hook(void);                      /* fs9p.cpp: mounted drives work in the VM */

int hv_win_prepare(char *msg, u32 max)
{
    if (hv_active) { snprintf(msg, max, "vmdos: this is VMHV's virtual machine already."); return 1; }
    if (dpmi_client_active()) { snprintf(msg, max, "vmdos: a DPMI program is running; exit it, then start Windows."); return 2; }
    if (!fs9p_win_hook()) { snprintf(msg, max, "vmdos: the network drives can't go along; unmount them."); return 3; }
    int e = hv_setup(WIN_MB);
    if (e) {
        snprintf(msg, max, "vmdos: %s.", hv_err[e]);
        kprintf("VMHV: Windows can't have the CPU: %s\n", hv_err[e]);
        return e + 16;
    }
    vm_window(0);                                                 /* not yet */
    xms_pool(ext, VM_TOP - EXT_START, EXT_START);
    return 0;
}

/* C0000h-EFFFFh for Windows, on or off. It looks there for ROMs and for
   room: the video ROM at C000h with INT 10h entering it, as in VMHV; the EMS
   page frame, if nobody uses it, an empty bus. UMBs stay what they are. */
static void win_upper(int on)
{
    static u8 mine[(HOLE_HI - HOLE_LO) >> 12];
    static int vec10;
    u16 svc10 = rd16(0xF0000u + 0x10 * 2);
    if (on) {
        hole_make();
        if (!v3_on && !vga_native) {
            vrom_make();
            for (u32 a = 0; a < VROM_SIZE; a += 4096) { map_page(HOLE_LO + a, (u32)(uintptr_t)vrom + a, 5); mine[a >> 12] = 1; }
            vec10 = rd16(0x10 * 4 + 2) == 0xF000 && rd16(0x10 * 4) == svc10;
            if (vec10) { wr16(0x10 * 4, 0x0004); wr16(0x10 * 4 + 2, 0xC000); }
        }
        if (ems_idle())
            for (u32 a = 0xE0000; a < 0xF0000; a += 4096) { map_page(a, (u32)(uintptr_t)hole_page, 5); mine[(a - HOLE_LO) >> 12] = 1; }
    } else {
        for (u32 a = HOLE_LO; a < HOLE_HI; a += 4096) {
            u32 i = (a - HOLE_LO) >> 12, p = page_phys(a) & ~0xFFFu;
            if (mine[i] && (p == (u32)(uintptr_t)hole_page || (vrom && p - (u32)(uintptr_t)vrom < VROM_SIZE)))
                map_page(a, guest_phys(a), 7);                    /* (else something was mapped there since: EMS) */
            mine[i] = 0;
        }
        if (vec10 && rd16(0x10 * 4 + 2) == 0xC000 && rd16(0x10 * 4) == 4) { wr16(0x10 * 4, svc10); wr16(0x10 * 4 + 2, 0xF000); }
        vec10 = 0;
    }
    tlb_flush();
}

u32 hv_win_enter(struct regs *r, int iflag, int std)
{
    kprintf("VMHV: Windows takes the CPU: DOS goes on in the virtual machine (%s, %u MB)\n", vmx ? "Intel VT-x" : "AMD-V", VM_TOP >> 20);
    nodrive_show_all();                                           /* (Windows copies DOS's tables: one put in later would stay hidden) */
    disk_flush();
    smp_park();
    vm_window(1);
    win_upper(1);
    guest_a20(1);                                                 /* Windows 3.1 counts on it before it asks */
    menu_key = 0;
    vm_go(r);
    takeover = std ? 2 : 1;
    win_ran = 0;
    win_t0 = win_pm = ticks;
    V32(S_RFLAGS) = (r->eflags & 0x0CD5u) | 2 | (iflag ? EFL_IF : 0);

    hv_loop();

    struct regs t;
    get_regs(&t);
    r->eax = t.eax; r->ebx = t.ebx; r->ecx = t.ecx; r->edx = t.edx; r->esi = t.esi; r->edi = t.edi; r->ebp = t.ebp;
    r->eip = t.eip & 0xFFFF; r->esp = t.esp & 0xFFFF; r->cs = t.cs; r->ss = t.ss;
    r->v86_es = t.v86_es; r->v86_ds = t.v86_ds; r->v86_fs = t.v86_fs; r->v86_gs = t.v86_gs;
    hv_active = 0;
    takeover = 0;
    win_upper(0);
    vm_window(0);
    video_b000_map();
    tss_reload();
    smp_unpark();
    kprintf("VMHV: Windows gave the CPU back: V86 mode again\n");
    return t.eflags;                                              /* (win_api makes them V86 mode's) */
}

int hv_win_leave(void)
{
    if (!takeover) return 1;
    if ((V32(S_CR0) & 1) || (V32(S_RFLAGS) & EFL_VM)) {           /* from real mode only */
        kprintf("VMHV: asked to give V86 mode back, but not from real mode (CR0 %x, FL %x at %04x:%x)\n", V32(S_CR0), V32(S_RFLAGS), V16(S_CS), V32(S_RIP));
        return 2;
    }
    leaving = 1;
    return 0;
}

void hv_win_done(void)
{
    kprintf("VMHV: Windows says it has ended%s\n", hv_active ? " (the virtual machine still has DOS)" : "");
    if (!hv_active) xms_pool_off();
}

/* CMOS extended memory sizes (registers 17h/18h, 30h/31h) and the INT 15h
   memory calls, for the VM (bios.c, vdev.c). None while Windows has V86
   mode's DOS in the VM: it is all XMS's, as HIMEM reports it. */
u32 hv_ext_kb(void) { return hv_active && !takeover ? (VM_TOP >> 10) - 1024 : 0; }

int hv_e820(struct regs *r)
{
    const struct { u32 base, len, type; } map[] = {
        { 0, 0xA0000, 1 }, { 0xF0000, 0x10000, 2 }, { 0x100000, VM_TOP - 0x100000, 1 },
    };
    u32 i = r->ebx;
    if (i >= 3 || r->ecx < 20) return -1;
    u32 a = LIN(r->v86_es, DI(r));
    wr32(a, map[i].base); wr32(a + 4, 0); wr32(a + 8, map[i].len); wr32(a + 12, 0); wr32(a + 16, map[i].type);
    r->eax = 0x534D4150;
    r->ecx = 20;
    r->ebx = i + 1 < 3 ? i + 1 : 0;
    return 0;
}
