/* Machine setup: multiboot info, physical memory, paging, GDT/TSS/IDT,
   the real PIC and PIT, and kmain(). */
#include "kernel.h"
#include "version.h"                /* VMDOS_VERSION (build/version.h, made by make) */

extern u8 __kernel_start[], __kernel_end[];
extern u64 gdt[];
extern u32 isr_table[48];
extern u8 v86_stack_top[];
void reload_gdt(void);

volatile u32 ticks;
int usb_ready;
u8 *disk_image;
u32 disk_size;
char cmdline[512];
int a20_on = 1;

/* ---------------- physical memory ----------------
   Every free stretch of RAM above 16 MiB, as a sorted list of free ranges:
   first fit, and memory given back (EMS pages, XMS blocks) goes back in. */
#define MAX_FREE 256
static struct { u32 lo, hi; } fr[MAX_FREE];
static int nfr;
static u32 ram_top;

static void fr_add(u32 lo, u32 hi)
{
    if (hi <= lo) return;
    int i = 0;
    while (i < nfr && fr[i].lo < lo) i++;
    if (i > 0 && fr[i - 1].hi == lo) {                       /* joins the one before */
        fr[i - 1].hi = hi;
        if (i < nfr && fr[i].lo == hi) { fr[i - 1].hi = fr[i].hi; nfr--; for (int k = i; k < nfr; k++) fr[k] = fr[k + 1]; }
        return;
    }
    if (i < nfr && fr[i].lo == hi) { fr[i].lo = lo; return; } /* joins the one after */
    if (nfr == MAX_FREE) return;                             /* (lost: never happens in practice) */
    for (int k = nfr; k > i; k--) fr[k] = fr[k - 1];
    fr[i].lo = lo; fr[i].hi = hi; nfr++;
}

void *phys_try_alloc(u32 bytes)
{
    bytes = (bytes + 4095) & ~4095u;
    if (!bytes) return 0;
    for (int i = 0; i < nfr; i++)
        if (fr[i].hi - fr[i].lo >= bytes) {
            void *p = (void *)(uintptr_t)fr[i].lo;
            fr[i].lo += bytes;
            if (fr[i].lo == fr[i].hi) { nfr--; for (int k = i; k < nfr; k++) fr[k] = fr[k + 1]; }
            memset(p, 0, bytes);
            return p;
        }
    return 0;
}

void *phys_alloc(u32 bytes)
{
    void *p = phys_try_alloc(bytes);
    if (!p) panic("out of memory (wanted %u KiB, %u KiB left)", ((bytes + 4095) & ~4095u) >> 10, phys_free() >> 10);
    return p;
}

void phys_release(void *p, u32 bytes)
{
    bytes = (bytes + 4095) & ~4095u;
    if (p && bytes) fr_add((u32)(uintptr_t)p, (u32)(uintptr_t)p + bytes);
}

u32 phys_free(void) { u32 n = 0; for (int i = 0; i < nfr; i++) n += fr[i].hi - fr[i].lo; return n; }
u32 phys_largest(void) { u32 n = 0; for (int i = 0; i < nfr; i++) if (fr[i].hi - fr[i].lo > n) n = fr[i].hi - fr[i].lo; return n; }
u32 ram_top_addr(void) { return ram_top; }
static u32 ram_usable;
static u64 ram_high;                           /* RAM above 4 GiB: out of reach, never touched */
u32 phys_total(void) { return ram_usable; }

/* ---- RAM above 4 GiB ----
   Out of the identity map's reach, but a PAE page entry can point
   anywhere: disk.c's read cache lives up here (through kmap_window) and
   leaves the heap below 4 GiB to XMS, EMS, DPMI and VMHV. Handed out once,
   never given back. Only with PAE. */
#define MAX_HIGH 32
static struct { u64 lo, hi; } hr[MAX_HIGH];
static int nhr;
static u64 high_used;
static int pae;
u64 phys_unreachable(void) { return ram_high - high_used; }   /* (virtio-balloon: counted free) */
u64 phys_high_avail(void)
{
    u64 n = 0;
    if (pae) for (int i = 0; i < nhr; i++) n += hr[i].hi - hr[i].lo;
    return n;
}
/* A piece of RAM above 4 GiB: at most max bytes, a multiple of gran (a
   multiple of 4 KiB), from the first range with a granule left. Its
   physical address, *len its length; 0 when there's none. */
u64 phys_high_grab(u64 max, u32 gran, u64 *len)
{
    *len = 0;
    if (!pae || max < gran) return 0;
    for (int i = 0; i < nhr; i++) {
        u64 room = (hr[i].hi - hr[i].lo) / gran * gran;
        if (!room) continue;
        u64 n = room < max / gran * gran ? room : max / gran * gran;
        u64 p = hr[i].lo;
        hr[i].lo += n;
        high_used += n;
        *len = n;
        return p;
    }
    return 0;
}
u32 phys_spare(void) { u32 f = phys_free(); return f > HEAP_RESERVE ? f - HEAP_RESERVE : 0; }

#define LOW_END 0x1000000u
#define ISA_DMA_LEN 0x10000u           /* linear below this: guest + DPMI window, not identity */

/* ---------------- paging ----------------
   Linear 0..0x10FFFF: the guest's 1 MiB + HMA (user pages, backed by guest_ram).
   Linear 0x110000 up to the top of RAM: identity (kernel, heap, boot modules).
   The framebuffer: identity if below 4 GiB, else a window under LOW_ALIAS.
   LOW_ALIAS: physical 0..1 MiB (real VGA text).
   PAE (Pentium Pro and later) when available, so a framebuffer above 4 GiB
   can be mapped; plain 2-level paging on a 386/486. */
#define LOW_ALIAS 0xFF000000u
static u32 *page_dir;                 /* non-PAE: the page directory */
static u64 *pdpt;                     /* PAE: 4 entries, then 4 page directories */
static u64 *pae_pd[4];
static u32 mmio_window = LOW_ALIAS;   /* MMIO above 4 GiB gets linear space below here */
static u8 *guest_ram;
static int paging_on;

/* hv.c (VMHV) points the PDE for linear 0-2 MiB at a temporary table
   while it services the VM's BIOS calls; the real table stays here. */
static u64 pde0_real, *pde0_temp_on;
volatile int hv_tlb_dirty;            /* hv.c: host page tables changed; flush the VM's TLB too */

static void *pt_for(u32 lin)
{
    if (pae) {
        if (pde0_temp_on && lin < 0x200000) return (void *)(uintptr_t)(u32)(pde0_real & ~0xFFFull);
        u64 *pde = &pae_pd[lin >> 30][(lin >> 21) & 511];
        if (!(*pde & 1)) *pde = (u32)(uintptr_t)phys_alloc(4096) | 7;
        return (void *)(uintptr_t)(u32)(*pde & ~0xFFFull);
    }
    u32 *pde = &page_dir[lin >> 22];
    if (!(*pde & 1)) *pde = (u32)(uintptr_t)phys_alloc(4096) | 7;
    return (void *)(uintptr_t)(*pde & ~0xFFFu);
}

void (*hv_map_hook)(u32 lin);          /* hvvmx.c: VT-x's EPT mirrors the host's linear 0-10 MiB */

static void map_page64(u32 lin, u64 phys, u32 flags)
{
    if (pae) ((u64 *)pt_for(lin))[(lin >> 12) & 511] = (phys & ~0xFFFull) | flags;
    else ((u32 *)pt_for(lin))[(lin >> 12) & 1023] = ((u32)phys & ~0xFFFu) | flags;
    if (hv_map_hook && lin < (10u << 20)) hv_map_hook(lin);
    if (pde0_temp_on && lin < 0x200000) { void hv_gview_remap(u32 lin); hv_gview_remap(lin); }
}

int v3_map_own;                        /* voodoo3: v3.c maps the VGA's window itself */
void map_page(u32 lin, u32 phys, u32 flags)
{
    if (v3_on && !v3_map_own && lin - 0xA0000u < 0x20000u) return;   /* voodoo3: the VGA's memory is the card's (v3.c) */
    if (vga_native && lin - 0xA0000u < 0x20000u) phys = lin, flags = 7 | 0x10;   /* video=vbe: the real card's, uncached */
    map_page64(lin, phys, flags);
}

/* Ring 3 can read (write: and write) linear lin without a fault. Makes no
   page tables. */
int page_user(u32 lin, int write)
{
    u64 e;
    if (pae) {
        u64 pde = pae_pd[lin >> 30][(lin >> 21) & 511];
        if ((pde & 5) != 5) return 0;
        if (pde0_temp_on && lin < 0x200000) pde = pde0_real;
        e = ((u64 *)(uintptr_t)(u32)(pde & ~0xFFFull))[(lin >> 12) & 511];
    } else {
        u32 pde = page_dir[lin >> 22];
        if ((pde & 5) != 5) return 0;
        e = ((u32 *)(uintptr_t)(pde & ~0xFFFu))[(lin >> 12) & 1023];
    }
    return (e & 5) == 5 && (!write || (e & 2));
}

/* The physical page behind lin, 0 if it isn't mapped. */
u32 page_phys(u32 lin)
{
    u64 e = pae ? ((u64 *)pt_for(lin))[(lin >> 12) & 511] : ((u32 *)pt_for(lin))[(lin >> 12) & 1023];
    return (e & 1) ? (u32)(e & ~0xFFFull) : 0;
}

static void map_range(u32 lin, u64 phys, u32 len, u32 flags)
{
    u32 off = lin & 0xFFF;
    lin -= off; phys -= off; len += off;
    for (u32 i = 0; i < len; i += 4096) {
        map_page64(lin + i, phys + i, flags);
        if (lin + i + 4096 == 0) break;
    }
}

static void flush_tlb(void)
{
    hv_tlb_dirty = 1;
    if (paging_on) __asm__ volatile("mov %%cr3,%%eax; mov %%eax,%%cr3" ::: "eax", "memory");
}

void set_a20(int on)
{
    a20_on = on;
    for (u32 i = 0; i < 16; i++)
        map_page(0x100000 + i * 4096, (u32)(uintptr_t)guest_ram + (on ? 0x100000 : 0) + i * 4096, 7);
    flush_tlb();
}

/* The guest's A20 changes (8042, port 92h, XMS, INT 15h): only when it
   changes. Each remap flushes the TLBs, the VM's too (hv_tlb_dirty), and
   code that turns A20 on around every access (an XMS local enable, a
   driver polling port 92h) would pay that every time. */
void guest_a20(int on) { if ((on != 0) != (a20_on != 0)) set_a20(on); }

void *phys_low(u32 phys) { return (void *)(uintptr_t)(LOW_ALIAS + phys); }

/* Where the guest's own page for linear address lin is. */
u32 guest_phys(u32 lin) { return (u32)(uintptr_t)guest_ram + lin; }

void tlb_flush(void) { flush_tlb(); }

/* Just the pages [lin, lin + len) out of this CPU's TLB: INVLPG (a 486 or
   later; CPUID is the test) instead of reloading CR3, which throws away
   every entry, the kernel's too (no global pages), and costs the misses to
   fill them again. DOOM remaps the 64 KiB VGA window for every column it
   draws. */
void tlb_flush_range(u32 lin, u32 len)
{
    static int invlpg_ok = -1;
    if (invlpg_ok < 0) {
        u32 a, b;
        __asm__ volatile("pushfl; pop %0; mov %0,%1; xor $0x200000,%0; push %0; popfl; pushfl; pop %0; push %1; popfl"
                         : "=&r"(a), "=&r"(b));
        invlpg_ok = ((a ^ b) & 0x200000) != 0;
    }
    if (!invlpg_ok || len > 64 * 4096) { flush_tlb(); return; }
    hv_tlb_dirty = 1;
    if (!paging_on) return;
    for (u32 a = lin & ~4095u; a < lin + len; a += 4096) __asm__ volatile("invlpg (%0)" :: "r"(a) : "memory");
}

/* ---- for hv.c (VMHV): its nested page tables share the host's page
   tables for linear 0-10 MiB, which hold the VM's memory ---- */
int hv_host_pae(void) { return pae; }
u64 hv_host_pde(u32 lin)                      /* the PDE (making its table if needed) */
{
    pt_for(lin);
    return pae_pd[lin >> 30][(lin >> 21) & 511];
}
u64 *hv_host_pt0(void) { return (u64 *)pt_for(0); }
u64 hv_host_pte(u32 lin) { return ((u64 *)pt_for(lin))[(lin >> 12) & 511]; }   /* PAE only (VMHV needs it) */

/* Swap the table for linear 0-2 MiB (pde != 0), or put the real one back
   (pde == 0). Only the host's view changes: the VM's tables point at the
   real table directly. */
void hv_swap_pde0(u64 pde)
{
    if (pde) {
        if (!pde0_temp_on) pde0_real = pae_pd[0][0];
        pde0_temp_on = &pae_pd[0][0];
        pae_pd[0][0] = pde;
    } else if (pde0_temp_on) {
        pae_pd[0][0] = pde0_real;
        pde0_temp_on = 0;
    }
    __asm__ volatile("mov %%cr3,%%eax; mov %%eax,%%cr3" ::: "eax", "memory");
}

/* The helper CPU's (smp.c) top of the page tables, with PAE: the same as
   the boot CPU's, except that linear 0-2 MiB is always the real table, never
   the one hv_swap_pde0 puts in while VMHV runs a BIOS call (that can last:
   the BIOS idles in it), so its redraw and sound see the guest's memory
   meanwhile. The rest of the first GiB's directory is copied over before
   each round (ap_tables_sync). Returns its CR3, 0 without PAE. */
static u64 *ap_pdpt, *ap_pd0, ap_pde0;
void ap_tables_sync(void)
{
    if (!ap_pd0) return;
    for (int i = 1; i < 512; i++) ap_pd0[i] = pae_pd[0][i];
    ap_pd0[0] = ap_pde0;
}
u32 ap_tables(void)
{
    if (!pae) return 0;
    ap_pdpt = phys_alloc(4096);
    ap_pd0 = phys_alloc(4096);
    ap_pde0 = pde0_temp_on ? pde0_real : pae_pd[0][0];
    ap_tables_sync();
    ap_pdpt[0] = (u32)(uintptr_t)ap_pd0 | 1;
    for (int i = 1; i < 4; i++) ap_pdpt[i] = pdpt[i];
    return (u32)(uintptr_t)ap_pdpt;
}

/* The page table's dirty bit for lin; cleared if clear. */
int page_dirty(u32 lin, int clear)
{
    /* the low 32 bits hold the flags with PAE too */
    u32 *e = pae ? (u32 *)&((u64 *)pt_for(lin))[(lin >> 12) & 511] : &((u32 *)pt_for(lin))[(lin >> 12) & 1023];
    if (!(*(volatile u32 *)e & 0x40)) return 0;
    if (!clear) return 1;
    u8 d;                                         /* locked: another CPU's write may be setting bits in it */
    __asm__ volatile("lock btrl $6,%0; setc %1" : "+m"(*e), "=q"(d) :: "memory");
    return d;
}

/* The dirty bits of the n pages from lin, cleared, each one that was set
   also out of the TLB (else writes through a cached entry wouldn't set it
   again); out[i] = 1 for those. How many. */
u32 page_dirty_scan(u32 lin, u32 n, u8 *out)
{
    u32 got = 0;
    for (u32 i = 0; i < n; ) {
        u32 a = lin + i * 4096, per = pae ? 512 : 1024, idx = (a >> 12) & (per - 1), m = per - idx;
        if (m > n - i) m = n - i;
        void *pt = pt_for(a);
        for (u32 j = 0; j < m; j++, i++) {
            u32 *e = pae ? (u32 *)&((u64 *)pt)[idx + j] : &((u32 *)pt)[idx + j];
            u8 d = 0;
            if (*(volatile u32 *)e & 0x40) {
                __asm__ volatile("lock btrl $6,%0; setc %1" : "+m"(*e), "=q"(d) :: "memory");
                if (d) tlb_flush_range(lin + i * 4096, 4096);
            }
            out[i] = d;
            got += d;
        }
    }
    return got;
}

/* SSE for DOS programs: the CPU runs SSE instructions only once the OS
   says it saves their state (CR4.OSFXSR) and takes their exceptions
   (CR4.OSXMMEXCPT); without, every one is an invalid opcode (AdvanceMAME's
   SSE2 blitters died with SIGILL). vmdos has one guest context and never
   switches FPU state, so that's all there is to it. */
int host_osfxsr;
/* CPUID exists when EFLAGS.ID (bit 21) can be flipped: not on a 386 or an early 486. */
int has_cpuid(void)
{
    u32 a, b;
    __asm__ volatile("pushfl; pop %0; mov %0,%1; xor $0x200000,%0; push %0; popfl; pushfl; pop %0; push %1; popfl"
                     : "=&r"(a), "=&r"(b));
    return ((a ^ b) & 0x200000) != 0;
}

static void sse_on(void)
{
    u32 a, b;
    __asm__ volatile("pushfl; pop %0; mov %0,%1; xor $0x200000,%0; push %0; popfl; pushfl; pop %0; push %1; popfl"
                     : "=&r"(a), "=&r"(b));
    if (!((a ^ b) & 0x200000)) return;            /* no CPUID */
    u32 eax = 1, ebx, ecx, edx;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if (!(edx & (1u << 24)) || !(edx & (1u << 25))) return;   /* FXSR and SSE */
    u32 cr4;
    __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
    __asm__ volatile("mov %0,%%cr4" ::"r"(cr4 | (1u << 9) | (1u << 10)));
    host_osfxsr = 1;
    kprintf("SSE on (%s)\n", ecx & 1 ? "SSE3" : edx & (1u << 26) ? "SSE2" : "SSE");
}

static int cpu_has_pae(void)
{
    u32 a, b;
    __asm__ volatile("pushfl; pop %0; mov %0,%1; xor $0x200000,%0; push %0; popfl; pushfl; pop %0; push %1; popfl"
                     : "=&r"(a), "=&r"(b));
    if (!((a ^ b) & 0x200000)) return 0;          /* no CPUID: 386 or early 486 */
    u32 eax = 1, ebx, ecx, edx;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    return (edx >> 6) & 1;
}

static u64 fb_phys;
static u32 fb_len, fb_lin;
u64 boot_fb_phys(void) { return fb_len ? fb_phys : 0; }
static u32 mod_lo, mod_hi;
static u32 isa_dma_phys;              /* 64 KiB of RAM below 16 MiB for ISA DMA (a real Sound Blaster) */

/* The ISA DMA buffer, mapped through LOW_ALIAS (which reaches 16 MiB). */
void *isa_dma_buffer(u32 *phys)
{
    *phys = isa_dma_phys;
    return isa_dma_phys ? phys_low(isa_dma_phys) : 0;
}

/* Write-combining for the framebuffer: PAT entry 1 (picked by PWT in a
   page entry) becomes WC. The firmware often leaves the framebuffer
   uncached in the MTRRs, where every write is a separate bus transaction;
   WC (it wins over an MTRR's UC) sends them in bursts. nowc: don't. */
static u32 pat_wc;
u32 wc_flags(void) { return pat_wc ? pat_wc : 0x10; }   /* PTE bits: write-combining, else uncached */
static void pat_init(void)
{
    if (!has_cpuid()) return;                          /* a 386 or early 486: no PAT */
    u32 a = 1, b, c, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    if (!(d & (1u << 16)) || strstr(cmdline, "nowc")) return;
    u32 lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0x277));
    lo = (lo & ~0xFF00u) | 0x0100u;                   /* PA1 = WC (01) */
    __asm__ volatile("wbinvd; wrmsr; wbinvd" :: "a"(lo), "d"(hi), "c"(0x277) : "memory");
    pat_wc = 0x08;                                    /* PWT */
}

/* A framebuffer found later (Bochs VBE): write-combining like the boot one. */
void map_fb(u32 phys, u32 len)
{
    map_range(phys, phys, len, 3 | (pat_wc ? pat_wc : 0x10));
    flush_tlb();
}

static void paging_init(void)
{
    pat_init();
    pae = cpu_has_pae() && !strstr(cmdline, "nopae");
    if (pae) {
        pdpt = phys_alloc(4096);
        for (int i = 0; i < 4; i++) {
            pae_pd[i] = phys_alloc(4096);
            pdpt[i] = (u32)(uintptr_t)pae_pd[i] | 1;
        }
    } else page_dir = phys_alloc(4096);
    guest_ram = phys_alloc(GUEST_TOP);
    for (u32 a = 0; a < 0x100000; a += 4096) map_page(a, (u32)(uintptr_t)guest_ram + a, 7);
    set_a20(1);
    map_range(LOW_END, LOW_END, ram_top - LOW_END, 3);
    if (mod_hi > ram_top) map_range(mod_lo, mod_lo, mod_hi - mod_lo, 3);
    map_range(LOW_ALIAS, 0, GUEST_TOP, 3);
    if (isa_dma_phys >= GUEST_TOP) map_range(LOW_ALIAS + isa_dma_phys, isa_dma_phys, ISA_DMA_LEN, 3);
    if (fb_len) {
        if (fb_phys + fb_len <= 0x100000000ull && (u32)fb_phys >= GUEST_TOP) fb_lin = (u32)fb_phys;
        else {
            fb_lin = (LOW_ALIAS - fb_len - 0x400000u) & ~0x3FFFFFu;
            if (fb_lin < ram_top || (fb_phys >> 32 && !pae)) { fb_lin = 0; fb_len = 0; }
            else mmio_window = fb_lin;
        }
        if (fb_len) map_range(fb_lin, fb_phys, fb_len, 3 | pat_wc);
    }
    u32 cr0;
    sse_on();
    if (pae) {
        u32 cr4;
        __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
        __asm__ volatile("mov %0,%%cr4" ::"r"(cr4 | 0x20));
        __asm__ volatile("mov %0,%%cr3" ::"r"(pdpt));
    } else __asm__ volatile("mov %0,%%cr3" ::"r"(page_dir));
    __asm__ volatile("mov %%cr0,%0" : "=r"(cr0));
    cr0 |= 0x80000000u;
    __asm__ volatile("mov %0,%%cr0; jmp 1f; 1:" ::"r"(cr0) : "memory");
    paging_on = 1;
    kprintf("paging on (%s)%s\n", pae ? "PAE" : "32-bit", pat_wc ? ", framebuffer write-combining" : "");
}

/* Map more MMIO later (e.g. a Bochs VBE framebuffer found by PCI scan). */
void map_mmio(u32 phys, u32 len)
{
    map_range(phys, phys, len, 3 | 0x10);         /* PCD: uncached */
    flush_tlb();
}

/* A framebuffer anywhere (another card's: video_screen): write-combining. 0: can't. */
void *map_fb64(u64 phys, u32 len)
{
    void *p = map_mmio64(phys, len);
    if (!p) return 0;
    map_range((u32)(uintptr_t)p & ~0xFFFu, phys & ~0xFFFull, len + ((u32)phys & 0xFFF), 3 | wc_flags());
    flush_tlb();
    return p;
}

/* Let ring 3 (DPMI clients) at these pages, or not. */
void set_user(u32 lin, u32 len, int user)
{
    for (u32 a = lin & ~0xFFFu; a < lin + len; a += 4096) {
        if (pae) { u64 *e = &((u64 *)pt_for(a))[(a >> 12) & 511]; *e = user ? *e | 4 : *e & ~4ull; }
        else { u32 *e = &((u32 *)pt_for(a))[(a >> 12) & 1023]; *e = user ? *e | 4 : *e & ~4u; }
    }
    flush_tlb();
}

void *map_mmio64_user(u64 phys, u32 len)
{
    void *p = map_mmio64(phys, len);
    if (p) set_user((u32)(uintptr_t)p, len, 1);
    return p;
}

/* MMIO anywhere: identity below 4 GiB, else a window below the framebuffer's. */
void *map_mmio64(u64 phys, u32 len)
{
    u32 off = (u32)phys & 0xFFF;
    len = (len + off + 4095) & ~4095u;
    if (phys + len <= 0x100000000ull && (u32)phys >= GUEST_TOP) {
        map_mmio((u32)phys, len);
        return (void *)(uintptr_t)(u32)phys;
    }
    if (!pae) return 0;
    u32 lin = (mmio_window - len) & ~0xFFFu;
    if (lin < ram_top + 0x1000000u) return 0;
    mmio_window = lin;
    map_range(lin, phys - off, len, 3 | 0x10);
    flush_tlb();
    return (void *)(uintptr_t)(lin + off);
}

/* Linear space with nothing mapped in it, len bytes on an align boundary,
   below the MMIO window (which then starts under it): an emulated device's
   memory (the Voodoo 3, voodoo3.h), where every access must fault. 0: none. */
u32 linear_hole(u32 len, u32 align)
{
    for (u32 lin = (mmio_window - len) & ~(align - 1); lin >= ram_top + 0x1000000u && lin < mmio_window; lin -= align) {
        int used = 0;
        for (u32 a = lin; a - lin < len && !used; a += 4096) used = page_phys(a) != 0;
        if (!used) { mmio_window = lin; return lin; }
    }
    return 0;
}

/* A 2 MiB stretch of linear space for looking at RAM above 4 GiB: its
   page table (512 PAE entries, all empty), *lin where it is; 0 without
   PAE. It sits in the top 16 MiB next to LOW_ALIAS, which nothing maps
   identity (MMIO goes below mmio_window, which starts under LOW_ALIAS), so
   a device found later can never land on it. The caller fills the entries
   and INVLPGs what it changes; only the boot CPU looks through it (the
   helper CPU and the VM's nested tables never do). */
u64 *kmap_window(u32 *lin)
{
    if (!pae) return 0;
    for (u32 w = LOW_ALIAS + (2u << 20); w && w < 0xFFE00000u; w += 2u << 20) {
        if (isa_dma_phys >= GUEST_TOP && LOW_ALIAS + isa_dma_phys - w < (2u << 20)) continue;
        int used = 0;
        for (u32 a = w; a - w < (2u << 20) && !used; a += 4096) used = page_phys(a) != 0;
        if (used) continue;
        *lin = w;
        return (u64 *)pt_for(w);
    }
    return 0;
}

/* Firmware tables (ACPI) below 4 GiB, to read: linear space below the
   MMIO window, never identity (below 16 MiB that's the guest's and DPMI's). */
void *map_firmware(u32 phys, u32 len)
{
    if (phys + len <= GUEST_TOP && phys + len > phys) return phys_low(phys);
    u32 off = phys & 0xFFF;
    len = (len + off + 4095) & ~4095u;
    u32 lin = (mmio_window - len) & ~0xFFFu;
    if (lin < ram_top + 0x1000000u) return 0;
    mmio_window = lin;
    map_range(lin, phys - off, len, 3);
    flush_tlb();
    return (void *)(uintptr_t)(lin + off);
}

/* Memory the firmware's own ACPI code reads and writes (battery.c): tables,
   its NVS memory, device registers (uncached by the MTRRs). phys and len
   are whole pages. In linear space nothing uses; a big region (PCI's
   memory-mapped configuration space, 256 MiB) only where it can be
   identity, the way devices are mapped, leaving pages already there. */
void *map_acpi(u64 phys, u32 len)
{
    static u32 total;
    if (phys + len <= GUEST_TOP) return phys_low((u32)phys);
    if (phys_spare() < (1u << 20)) return 0;           /* page tables: pt_for doesn't take no */
    if (len > (1u << 20)) {
        if (phys < ram_top || phys + len > LOW_ALIAS) return 0;
        u32 a = (u32)phys;
        for (u32 i = 0; i < len; i += 4096) { u32 p = page_phys(a + i); if (p && p != a + i) return 0; }
        for (u32 i = 0; i < len; i += 4096) if (!page_phys(a + i)) map_page64(a + i, a + i, 3 | 0x10);
        flush_tlb();
        return (void *)(uintptr_t)a;
    }
    if (phys + len > 0x100000000ull && !pae) return 0;
    if (total + len > (24u << 20)) return 0;
    u32 lin = linear_hole(len, 4096);
    if (!lin) return 0;
    total += len;
    map_range(lin, phys, len, 3);
    flush_tlb();
    return (void *)(uintptr_t)lin;
}

/* ---------------- GDT, TSS, IDT ---------------- */
struct __attribute__((packed)) tss {
    u32 prev, esp0, ss0, esp1, ss1, esp2, ss2, cr3, eip, eflags;
    u32 eax, ecx, edx, ebx, esp, ebp, esi, edi;
    u32 es, cs, ss, ds, fs, gs, ldt;
    u16 trap, iomap;
    u8 intredir[32];
    u8 iobitmap[8192 + 1];
};
static struct tss tss __attribute__((aligned(16)));
static u64 idt[64];                    /* 0-47: isr_table; 30h and 3Fh: the helper CPU's (smp.c) */
extern u8 ap_wake_isr[], ap_spurious_isr[], isr_fast_timer[];
static u64 gate(u32 h) { return (h & 0xFFFF) | ((u64)0x08 << 16) | ((u64)0x8E << 40) | ((u64)(h >> 16) << 48); }

void idt_load(void)                   /* smp.c: the helper CPU uses the same IDT */
{
    struct __attribute__((packed)) { u16 lim; u32 base; } idtr = { sizeof idt - 1, (u32)(uintptr_t)idt };
    __asm__ volatile("lidt %0" ::"m"(idtr));
}

static void tables_init(void)
{
    u32 base = (u32)(uintptr_t)&tss, limit = sizeof tss - 1;
    tss.ss0 = 0x10;
    tss.esp0 = (u32)(uintptr_t)v86_stack_top;
    tss.iomap = offsetof(struct tss, iobitmap);
    memset(tss.iobitmap, 0xFF, sizeof tss.iobitmap);   /* trap every port */
    memset(tss.intredir, 0xFF, sizeof tss.intredir);   /* with VME: every INT n traps (vme_redirect) */
    gdt[3] = (limit & 0xFFFF) | ((u64)(base & 0xFFFFFF) << 16) | ((u64)0x89 << 40) |
             ((u64)((limit >> 16) & 0xF) << 48) | ((u64)(base >> 24) << 56);
    reload_gdt();
    __asm__ volatile("ltr %w0" ::"r"(0x18));

    for (int i = 0; i < 48; i++) idt[i] = gate(isr_table[i]);
    idt[0x30] = gate((u32)(uintptr_t)ap_wake_isr);
    idt[FAST_TIMER_VEC] = gate((u32)(uintptr_t)isr_fast_timer);
    idt[0x3F] = gate((u32)(uintptr_t)ap_spurious_isr);
    idt_load();
}

/* Back to V86 mode from the VM (hv.c): a VT-x exit leaves TR with a 103-byte
   limit, short of the port and INT n bitmaps V86 mode reads. */
void tss_reload(void)
{
    gdt[3] &= ~(0x2ull << 40);                                   /* not busy, or LTR faults */
    __asm__ volatile("ltr %w0" :: "r"(0x18) : "memory");
}

/* VME (CR4 bit 0, CPUID.1:EDX bit 1): in virtual-8086 mode the CPU does
   CLI, STI, PUSHF, POPF and IRET (16-bit) itself on EFLAGS.VIF instead of
   trapping each one to the monitor, and an INT n whose bit is clear in the
   TSS's redirection bitmap goes straight to the guest's IVT. A DOS call
   through FreeDOS is mostly those instructions: about 13 traps for the
   simplest, dozens for a FindFirst. "novme" on the command line: off. */
int vme_supported(void)
{
    if (!has_cpuid() || strstr(cmdline, "novme")) return 0;
    u32 eax = 1, ebx, ecx, edx;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    return (edx >> 1) & 1;
}
void vme_cr4(int on)
{
    u32 cr4;
    __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
    cr4 = on ? cr4 | 1 : cr4 & ~1u;
    __asm__ volatile("mov %0,%%cr4" ::"r"(cr4));
}
void vme_redirect(int vec, int direct)   /* direct: INT vec in V86 goes to the IVT without a trap */
{
    if (direct) tss.intredir[vec >> 3] &= (u8)~(1 << (vec & 7));
    else tss.intredir[vec >> 3] |= (u8)(1 << (vec & 7));
}

/* Ports [port, port + n) straight to the hardware for the guest (v86 and
   ring-3 code): no trap, the real device answers (video=vbe: the card's). */
void io_allow(u16 port, u32 n)
{
    for (u32 p = port; p < (u32)port + n && p < 0x10000; p++) tss.iobitmap[p >> 3] &= (u8)~(1 << (p & 7));
}
int io_allowed(u16 p) { return !(tss.iobitmap[p >> 3] & (1 << (p & 7))); }   /* VMHV: straight to the hardware too */

static void pic_init(void)
{
    outb(0x20, 0x11); outb(0xA0, 0x11);
    outb(0x21, 0x20); outb(0xA1, 0x28);
    outb(0x21, 4);    outb(0xA1, 2);
    outb(0x21, 1);    outb(0xA1, 1);
    outb(0x21, 0xF8); /* timer, keyboard, cascade */
    outb(0xA1, 0xFF);
}

static void pit_init(void)
{
    outb(0x43, 0x34);
    outb(0x40, PIT_PER_TICK & 0xFF);
    outb(0x40, PIT_PER_TICK >> 8);
}

/* A 1.193182 MHz clock built from the tick count and the PIT's counter. */
u32 pit_clock(void)
{
    static u32 last;
    u32 fl;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(fl));
    outb(0x43, 0x00);
    u32 c = inb(0x40);
    c |= inb(0x40) << 8;
    u32 t = ticks;
    outb(0x20, 0x0A);
    if ((inb(0x20) & 1) && c > PIT_PER_TICK / 2) t++;   /* wrapped, IRQ not yet taken */
    if (c > PIT_PER_TICK) c = PIT_PER_TICK;
    u32 now = t * PIT_PER_TICK + (PIT_PER_TICK - c);
    if ((int32_t)(now - last) < 0) now = last;
    last = now;
    if (fl & EFL_IF) sti();
    return now;
}

/* A long stretch with interrupts off (a full-screen redraw on a slow
   machine) loses timer ticks: the PIC holds only one, so the clock, the
   guest's timer and the sound all fall behind. Called often enough (well
   under a tick apart) between tick_poll_begin and tick_poll_end, tick_poll
   counts the ticks the PIC would drop. Not with interrupts on: then they
   are taken as they come. */
static int tp_on, tp_pending;
static u32 tp_count;

static u32 pit_count0(void)
{
    outb(0x43, 0x00);
    u32 c = inb(0x40);
    return c | inb(0x40) << 8;
}

void tick_poll_begin(void)
{
    u32 fl;
    if (smp_on_ap()) return;                          /* the helper's redraw: the PIT is the boot CPU's */
    __asm__ volatile("pushf; pop %0" : "=r"(fl));
    tp_on = !(fl & EFL_IF);
    if (!tp_on) return;
    tp_count = pit_count0();
    outb(0x20, 0x0A);
    tp_pending = inb(0x20) & 1;                       /* a tick already waiting */
}

void tick_poll(void)
{
    if (!tp_on || smp_on_ap()) return;
    u32 c = pit_count0();
    if (c > tp_count) {                               /* reloaded: a tick went by */
        if (tp_pending) { ticks++; smp_tick(); }      /* one already waits: the PIC drops this one */
        else tp_pending = 1;
    }
    tp_count = c;
}

void tick_poll_end(void)
{
    if (smp_on_ap()) return;
    tick_poll();
    tp_on = 0;
}

void idle_wait(void) { __asm__ volatile("sti; hlt; cli" ::: "memory"); }

void reboot(void)
{
    fs9p_flush_all();
    lx9p_quiesce();
    xf9p_quiesce();
    kh_ext4_down(1);
    disk_flush();
    cli();
    usb_shutdown();                   /* hand USB back to the firmware, devices off the bus */
    vmbus_shutdown();                 /* Hyper-V: the host lets go of our rings and buffers */
    hw_reset();
}

/* The machine restarted, nothing flushed or handed back (panic, reboot). */
void hw_reset(void)
{
    cli();
    /* 1. CF9 full reset first: the keyboard controller's reset (below) is
       only a warm CPU reset on many boards, which works, so nothing after it
       ran and USB/AHCI were never re-initialized. FULL_RST (bit 3) is set
       before RST_CPU (bit 2) goes 0 -> 1, as the chipset samples it then. */
    u8 cf9 = inb(0xCF9) & ~0x0E;
    outb(0xCF9, cf9 | 0x0A);          /* full + system reset requested */
    for (volatile int d = 0; d < 10000; d++) ;
    outb(0xCF9, cf9 | 0x0E);          /* go */
    for (volatile int d = 0; d < 1000000; d++) ;

    /* 2. Keyboard-controller pulse reset (classic AT; no CF9 here) */
    for (int i = 0; i < 10000 && (inb(0x64) & 2); i++)
        ;
    outb(0x64, 0xFE);
    for (volatile int d = 0; d < 1000000; d++) ;

    /* 3. Triple-fault as last resort */
    struct __attribute__((packed)) { u16 lim; u32 base; } z = { 0, 0 };
    __asm__ volatile("lidt %0; int3" :: "m"(z));
    for (;;)
        __asm__ volatile("hlt");
}


/* ---------------- multiboot ---------------- */
struct mb_info {
    u32 flags, mem_lower, mem_upper, boot_device, cmdline, mods_count, mods_addr;
    u32 syms[4], mmap_length, mmap_addr, drives_length, drives_addr, config_table;
    u32 boot_loader_name, apm_table, vbe_control_info, vbe_mode_info;
    u16 vbe_mode, vbe_seg, vbe_off, vbe_len;
    u64 fb_addr;
    u32 fb_pitch, fb_width, fb_height;
    u8 fb_bpp, fb_type, pad[2];           /* GRUB aligns the color info to 112 */
    u8 rpos, rsz, gpos, gsz, bpos, bsz;
} __attribute__((packed));

struct mb_mod { u32 start, end, string, reserved; };
static struct { u32 start, end; char name[64]; } cdmod[8];
static u32 vgarom_start, vgarom_end;
static int n_cdmod;

const char *vmdos_version(void) { return VMDOS_VERSION; }

/* INT 2Fh AX=5651h (uname in C:\BIN): the version vmdos was built as, NUL-ended,
   at ES:DI (CX bytes at most); CX = its length, BX = 'VM'. */
void version_api(struct regs *r)
{
    if (CX(r)) snprintf((char *)gptr(LIN(r->v86_es, DI(r))), CX(r), "%s", VMDOS_VERSION);
    CX(r) = (u16)strlen(VMDOS_VERSION);
    BX(r) = 0x564D;
}

void kmain(u32 magic, struct mb_info *mb)
{
    serial_init(magic == 0x2BADB002 && (mb->flags & 4) && mb->cmdline ? (const char *)(uintptr_t)mb->cmdline : 0);
    if (magic == 0x2BADB002 && !((mb->flags & 4) && mb->cmdline && strstr((const char *)(uintptr_t)mb->cmdline, "bootlog=off"))) {
        if ((mb->flags & (1 << 12)) && mb->fb_type == 1)
            bootcon_start(mb->fb_addr, mb->fb_pitch, mb->fb_width, mb->fb_height, mb->fb_bpp, mb->rpos, mb->gpos, mb->bpos);
        else if ((mb->flags & (1 << 12)) && mb->fb_type == 2)          /* EGA text (gfxpayload=text: video=vbe) */
            bootcon_start_text((u32)mb->fb_addr, mb->fb_width, mb->fb_height);
        else if (!(mb->flags & (1 << 12))) {                          /* no word on video: the BIOS's text mode, if it is one */
            u8 mode = *(volatile u8 *)0x449 & 0x7F;
            u32 c = *(volatile u16 *)0x44A, r = *(volatile u8 *)0x484 + 1u;
            if (r < 20) r = 25;
            if (mode == 2 || mode == 3) bootcon_start_text(0xB8000, c, r);
            else if (mode == 7) bootcon_start_text(0xB0000, c, r);
        }
    }
    kprintf("\nvmdos %s: 32-bit v86 monitor\n", VMDOS_VERSION);
    if (magic != 0x2BADB002) panic("not started by a Multiboot loader (magic %x)", magic);

    if ((mb->flags & 4) && mb->cmdline) {
        const char *c = (const char *)(uintptr_t)mb->cmdline;
        size_t n = strlen(c);
        if (n >= sizeof cmdline) n = sizeof cmdline - 1;
        memcpy(cmdline, c, n);
    }
    char *d = strstr(cmdline, "debug=");
    if (d) debug_level = d[6] - '0';
    kprintf("cmdline: %s\n", cmdline);

    /* Ranges the heap must avoid: the kernel, the modules, the boot information. */
    struct { u32 lo, hi; } ex[16];
    int nex = 0;
#define EXCL(a, b) do { if (nex < 16 && (b) > (a)) { ex[nex].lo = (a) & ~4095u; ex[nex].hi = ((b) + 4095) & ~4095u; nex++; } } while (0)
    EXCL((u32)(uintptr_t)__kernel_start, (u32)(uintptr_t)__kernel_end);
    {   /* kdos (DOSBox-X's DOS and shell) is linked after the kernel: its pages
           are the heap's unless shell=kernel will run it (kdos_host.c) */
        extern u8 __kdos_start[], __kdos_end[];
        extern int kdos_wanted(void);
        if (kdos_wanted()) EXCL((u32)(uintptr_t)__kdos_start, (u32)(uintptr_t)__kdos_end);
        else kprintf("kdos: %u KiB given back to the heap (no shell=kernel)\n",
                     (u32)((uintptr_t)__kdos_end - (uintptr_t)__kdos_start) >> 10);
    }
    EXCL((u32)(uintptr_t)mb, (u32)(uintptr_t)mb + sizeof *mb);
    if (mb->flags & 64) EXCL(mb->mmap_addr, mb->mmap_addr + mb->mmap_length);
    u32 mod_start = 0, mod_end = 0;
    if ((mb->flags & 8) && mb->mods_count) {
        struct mb_mod *m = (struct mb_mod *)(uintptr_t)mb->mods_addr;
        mod_start = m[0].start; mod_end = m[0].end;
        EXCL(mb->mods_addr, mb->mods_addr + mb->mods_count * 16);
        for (u32 i = 0; i < mb->mods_count && i < 8; i++) EXCL(m[i].start, m[i].end);
        /* the others are CD images: note them (names too) before anything is allocated */
        for (u32 i = 1; i < mb->mods_count && i < 8; i++) {
            if (m[i].string && !strncmp((const char *)(uintptr_t)m[i].string, "vgarom", 7)) {   /* vmdos.efi: video=vbe's card BIOS */
                vgarom_start = m[i].start; vgarom_end = m[i].end;
                continue;
            }
            cdmod[n_cdmod].start = m[i].start; cdmod[n_cdmod].end = m[i].end;
            const char *nm = m[i].string ? (const char *)(uintptr_t)m[i].string : "image.iso";
            for (const char *q = nm; *q && *q != ' '; q++) if (*q == '/' || *q == '\\') nm = q + 1;   /* file name only */
            int j = 0;
            for (; nm[j] && j < 63; j++) cdmod[n_cdmod].name[j] = nm[j];
            cdmod[n_cdmod].name[j] = 0;
            n_cdmod++;
        }
        kprintf("module: %x-%x (%u KiB)\n", mod_start, mod_end, (mod_end - mod_start) >> 10);
        mod_lo = mod_start & ~4095u; mod_hi = (mod_end + 4095) & ~4095u;
    }
    for (int i = 0; i < nex; i++)                 /* sort by start */
        for (int j = i + 1; j < nex; j++)
            if (ex[j].lo < ex[i].lo) { u32 t = ex[i].lo; ex[i].lo = ex[j].lo; ex[j].lo = t;
                                       t = ex[i].hi; ex[i].hi = ex[j].hi; ex[j].hi = t; }

    /* The heap: every free stretch of RAM between 16 MiB and 4 GiB. */
    struct { u32 b, t; } rgn[128];
    int nr = 0;
    if (mb->flags & 64) {
        u8 *p = (u8 *)(uintptr_t)mb->mmap_addr, *e = p + mb->mmap_length;
        for (; p < e && nr < 128; p += *(u32 *)p + 4) {
            u64 b = *(u64 *)(p + 4), l = *(u64 *)(p + 12);
            if (*(u32 *)(p + 20) != 1) continue;
            u64 top = b + l;
            if (top > 0x100000000ull) {
                u64 lo = b > 0x100000000ull ? b : 0x100000000ull;
                ram_high += top - lo;
                lo = (lo + 4095) & ~4095ull;
                u64 hi = top & ~4095ull;
                if (hi > lo && nhr < MAX_HIGH) { hr[nhr].lo = lo; hr[nhr].hi = hi; nhr++; }
            }
            if (b >= 0xFFFFF000ull) continue;
            if (top > 0xFFFFF000ull) top = 0xFFFFF000ull;
            rgn[nr].b = (u32)b; rgn[nr].t = (u32)top; nr++;
        }
    } else {
        rgn[0].b = 0x100000; rgn[0].t = 0x100000 + mb->mem_upper * 1024; nr = 1;
    }
    for (int r = 0; r < nr; r++) {
        u32 lo = (rgn[r].b + 4095) & ~4095u, hi = rgn[r].t & ~4095u;
        if (hi > ram_top) ram_top = hi;
        if (hi > lo) ram_usable += hi - lo;
        if (lo < LOW_END) lo = LOW_END;              /* below 16 MiB: the guest and DPMI window */
        for (int i = 0; i <= nex && lo < hi; i++) {
            u32 end = i < nex && ex[i].lo < hi ? ex[i].lo : hi;
            if (end >= lo + 65536) fr_add(lo, end);
            if (i < nex && ex[i].hi > lo) lo = ex[i].hi;
        }
    }
    /* 64 KiB below 16 MiB for ISA DMA: the highest free one in 1-16 MiB (out
       of the guest's way: nothing else uses physical 1-16 MiB once the
       module is moved), else in conventional memory above 128 KiB. */
    for (int pass = 0; pass < 2 && !isa_dma_phys; pass++) {
        u32 floor = pass ? 0x20000 : 0x100000, ceil = pass ? 0x90000 : LOW_END;
        for (int r = 0; r < nr && !isa_dma_phys; r++) {
            u32 lo = rgn[r].b < floor ? floor : rgn[r].b, hi = rgn[r].t > ceil ? ceil : rgn[r].t;
            if (hi < lo + ISA_DMA_LEN) continue;
            for (u32 a = (hi - ISA_DMA_LEN) & ~(ISA_DMA_LEN - 1); a >= lo && a + ISA_DMA_LEN <= hi; a -= ISA_DMA_LEN) {
                int clash = 0;
                for (int i = 0; i < nex; i++) if (a < ex[i].hi && ex[i].lo < a + ISA_DMA_LEN) clash = 1;
                if (!clash) { isa_dma_phys = a; break; }
                if (a < ISA_DMA_LEN) break;
            }
        }
    }
    dbg(1, "ISA DMA buffer at %x\n", isa_dma_phys);
    /* A page below 1 MiB to start the helper CPU from (smp.c; put back after). */
    u32 tramp = 0;
    for (int r = 0; r < nr && !tramp; r++)
        for (u32 a = rgn[r].b < 0x1000 ? 0x1000 : (rgn[r].b + 4095) & ~4095u; a + 4096 <= rgn[r].t && a + 4096 <= 0x9F000; a += 4096) {
            int clash = isa_dma_phys && a < isa_dma_phys + ISA_DMA_LEN && isa_dma_phys < a + 4096;
            for (int i = 0; i < nex; i++) if (a < ex[i].hi && ex[i].lo < a + 4096) clash = 1;
            if (!clash) { tramp = a; break; }
        }
    kprintf("RAM top %u MiB, heap %u MiB in %d piece%s\n", ram_top >> 20, phys_free() >> 20, nfr, nfr == 1 ? "" : "s");
    for (int i = 0; i < nfr; i++) dbg(1, "  heap %x-%x\n", fr[i].lo, fr[i].hi);
    if (phys_largest() < (2u << 20)) panic("not enough memory");

    int have_fb = 0;
    struct mb_info fbi = *mb;
    if ((mb->flags & (1 << 12)) && mb->fb_type == 1) {
        fb_phys = mb->fb_addr;
        fb_len = mb->fb_pitch * mb->fb_height;
        have_fb = 1;
    } else if (mb->flags & (1 << 12)) {
        kprintf("framebuffer type %u (not a linear RGB framebuffer)\n", mb->fb_type);
    }

    if (mod_end > mod_start) {        /* module 0: dos.img (may be empty: vmdos.efi with C: on disk) */
        if (mod_start < LOW_END) {        /* below 16 MiB: move it out of the guest's / DPMI's way */
            u8 *p = phys_alloc(mod_end - mod_start);
            memcpy(p, (void *)(uintptr_t)mod_start, mod_end - mod_start);
            mod_end = (u32)(uintptr_t)p + (mod_end - mod_start);
            mod_start = (u32)(uintptr_t)p;
        }
        disk_image = (u8 *)(uintptr_t)mod_start;
        disk_size = mod_end - mod_start;
    }
    if (vgarom_end > vgarom_start && vgarom_end - vgarom_start <= 0x20000) {   /* the card's legacy BIOS (vgabios.c) */
        u8 *p = phys_alloc(vgarom_end - vgarom_start);
        memcpy(p, (void *)(uintptr_t)vgarom_start, vgarom_end - vgarom_start);
        vga_native_rom_module(p, vgarom_end - vgarom_start);
    }
    {
        for (int i = 0; i < n_cdmod; i++) {
            u32 a = cdmod[i].start, n = cdmod[i].end - cdmod[i].start;
            if (a < LOW_END) {                   /* below 16 MiB: move it, as dos.img */
                u8 *p = phys_try_alloc(n);
                if (!p) { kprintf("cd: no room to move %s\n", cdmod[i].name); continue; }
                memcpy(p, (void *)(uintptr_t)a, n);
                a = (u32)(uintptr_t)p;
            }
            cd_add((u8 *)(uintptr_t)a, n, cdmod[i].name);
        }
    }

    paging_init();
    if (bootcon_on) bootcon_remap(fb_len ? fb_lin : 0);
    else if (have_fb && fb_len && !strstr(cmdline, "bootlog=off") &&   /* above 4 GiB: only now */
             bootcon_start(fb_lin, fbi.fb_pitch, fbi.fb_width, fbi.fb_height, fbi.fb_bpp, fbi.rpos, fbi.gpos, fbi.bpos))
        log_to_bootcon();
    tables_init();
    dpmi_probe_dr();
    pic_init();
    pit_init();

    if (have_fb && !fb_len)
        kprintf("framebuffer at %x:%08x can't be mapped (needs PAE)\n", (u32)(fbi.fb_addr >> 32), (u32)fbi.fb_addr);
    else if (have_fb)
        video_framebuffer(fb_lin, fbi.fb_pitch, fbi.fb_width, fbi.fb_height, fbi.fb_bpp,
                          fbi.rpos, fbi.rsz, fbi.gpos, fbi.gsz, fbi.bpos, fbi.bsz);
    video_init();

    pvpanic_init();                               /* first: a panic finding C: is told too */
    if (!strstr(cmdline, "usb=off")) usb_start(cmdline);   /* before C:, which may be a USB stick */
    disk_init();
    vdev_init();
    speed_init();
    serial_dos_init();                            /* DOS's UARTs: before the BIOS lists the ports */
    bios_init();
    sound_init();
    net_init();
    v3_init();                                    /* voodoo3: its memory before EMS, XMS and DPMI take the heap */
    ems_init();                                   /* before XMS: the page frame takes E000h from the UMBs */
    xms_init();
    balloon_init();
    acpi_init();
    agent_init();
    mouse_ps2_init();
    usb_ready = 1;
    thermal_init();                               /* before the helpers: they look after their own turbo */
    smp_start(tramp);
    v3_mp_start();                                /* voodoo3: its triangles on the render helpers */
    perf_io_probe();
    { void module_builtin(void); module_builtin(); }   /* make BUILTIN=...: as VMMOD LOAD would */
    kprintf("starting DOS\n");
    if (vga_native_logscreen()) bootcon_dos_started();   /* video=vbe on another card: the log stays here */
    else bootcon_stop();
    gpu_virtio_init();                            /* a virtio-vga: from the firmware's framebuffer to its own */
    if (!gpu_virtio_on()) gpu_dispi_init();
    smp_go();
    guest_start();
}
