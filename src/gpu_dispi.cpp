// The Bochs display interface (ports 1CEh, 1CFh), which virtual machines'
// VGA cards take a mode of any size through at any time: QEMU's and Bochs's
// standard VGA, VirtualBox's (VBoxVGA, VBoxSVGA, and VMSVGA as long as
// nothing has turned its own mode on). The picture is a plain linear
// framebuffer in the card's memory. video.c sets DOS's modes with it
// (exact_tick). "dispi=off" leaves the boot's mode, and the scaling.
#include "pci.hpp"
#include "hw.hpp"
#include "vmd.h"

extern "C" {
extern int vga_native;
int video_screen(vmd_screen* now, const vmd_screen* to);
int video_screen_lin(uint8_t* lin, uint64_t phys, uint32_t w, uint32_t h);
int video_modes(const vmd_modes* m);
void video_hold(void);
void video_release(void);
}

namespace {

enum { ID = 0, XRES = 1, YRES = 2, BPP = 3, ENABLE = 4, BANK = 5, VIRT_W = 6, X_OFF = 8, Y_OFF = 9 };
const uint16_t ON = 0x41, KEEP = 0x80;          // enabled, linear; the memory isn't cleared

bool on;
uint32_t phys, vram;                            // the card's memory
uint8_t* lin;
uint32_t cur_w, cur_h;

uint16_t rd(int i) { outw(0x1CE, (uint16_t)i); return inw(0x1CF); }
void wr(int i, uint32_t v) { outw(0x1CE, (uint16_t)i); outw(0x1CF, (uint16_t)v); }

bool program(uint32_t w, uint32_t h)
{
    wr(ENABLE, 0);
    wr(XRES, w); wr(YRES, h); wr(BPP, 32);
    wr(ENABLE, ON | KEEP);
    wr(BANK, 0); wr(VIRT_W, w); wr(X_OFF, 0); wr(Y_OFF, 0);
    return rd(XRES) == w && rd(YRES) == h && rd(BPP) == 32 && (rd(ENABLE) & 1) && rd(VIRT_W) == w;
}

int set(int w, int h, int)
{
    if (!on || w < 640 || h < 350 || w > 4096 || h > 4096 || (w & 7) || (uint32_t)w * h * 4 > vram) return -1;
    video_hold();
    memset(lin, 0, (uint32_t)w * h * 4);
    bool ok = program((uint32_t)w, (uint32_t)h);
    if (ok) { cur_w = (uint32_t)w; cur_h = (uint32_t)h; }
    else {
        kprintf("dispi: the card doesn't take %dx%d (it says %ux%u)\n", w, h, rd(XRES), rd(YRES));
        program(cur_w, cur_h);
    }
    video_screen_lin(lin, phys, cur_w, cur_h);
    video_release();
    return ok ? 0 : -1;
}

int list(vmd_mode* m, int max)
{
    static const uint16_t sz[][2] = { { 640, 400 }, { 640, 480 }, { 720, 400 }, { 720, 480 }, { 800, 600 }, { 1024, 768 },
        { 1280, 720 }, { 1280, 800 }, { 1280, 1024 }, { 1440, 900 }, { 1600, 900 }, { 1600, 1200 }, { 1920, 1080 }, { 2560, 1440 } };
    int n = 0;
    if (!on) return 0;
    for (auto& s : sz)
        if (n < max && (uint32_t)s[0] * s[1] * 4 <= vram)
            m[n++] = vmd_mode{ s[0], s[1], 60, (uint16_t)(s[0] == cur_w && s[1] == cur_h ? 1 : 0) };
    return n;
}

const vmd_modes modes = { "dispi", list, set };

bool probe(const PciDevice& pd, uint32_t id, const vmd_screen& was)
{
    // The memory BAR vmdos's picture is in (VMSVGA has its I/O ports in BAR 0)
    uint32_t cmd = pci_read(pd, 0x04) & 0xFFFF;
    for (int b = 0; b < 3; b++) {
        int off = 0x10 + 4 * b;
        uint32_t bar = pci_read(pd, off);
        if ((bar & 7) == 4 && pci_read(pd, off + 4)) return false;   // above 4 GiB
        uint32_t base = bar & ~0xFu;
        if ((bar & 1) || !base || was.phys != base) { if ((bar & 7) == 4) b++; continue; }
        pci_write(pd, 0x04, cmd & ~2u);         // its size, with the memory off a moment
        pci_write(pd, off, 0xFFFFFFFF);
        uint32_t mask = pci_read(pd, off) & ~0xFu;
        pci_write(pd, off, bar);
        pci_write(pd, 0x04, cmd | 2);
        phys = base; vram = ~mask + 1;
        break;
    }
    if (vram < 640 * 480 * 4) return false;
    if (vram > (32u << 20)) vram = 32u << 20;
    uint16_t ver = rd(ID);
    if (!((ver >= 0xB0C0 && ver <= 0xB0CF) || (ver >= 0xBE00 && ver <= 0xBE0F))) {
        kprintf("dispi %02x:%02x.%u: %04x:%04x without the interface (%x)\n", pd.bus, pd.dev, pd.fn, id & 0xFFFF, id >> 16, ver);
        return false;
    }
    if (ver < 0xBE00) wr(ID, 0xB0C4);           // (the version we speak: linear, offsets, 32 bits)
    lin = (uint8_t*)map_fb64(phys, vram);
    if (!lin) return false;
    cur_w = was.w; cur_h = was.h;
    on = true;
    video_modes(&modes);
    kprintf("dispi %02x:%02x.%u: %04x:%04x version %x, %u KiB: takes the size of DOS's mode\n", pd.bus, pd.dev, pd.fn,
            id & 0xFFFF, id >> 16, ver, vram >> 10);
    return true;
}

} // namespace

extern "C" int gpu_dispi_on(void) { return on; }

// As DOS starts, when no virtio-gpu has the screen.
extern "C" void gpu_dispi_init(void)
{
    vmd_screen was = {};
    if (on || vga_native || strstr(cmdline, "dispi=off") || video_screen(&was, nullptr)) return;
    for (int bus = 0; bus < 256 && !on; bus++)
        for (int dv = 0; dv < 32 && !on; dv++) {
            PciDevice pd{(uint8_t)bus, (uint8_t)dv, 0};
            uint32_t id0 = pci_read(pd, 0);
            if ((id0 & 0xFFFF) == 0xFFFF) continue;
            int fns = (pci_read(pd, 0x0C) >> 16) & 0x80 ? 8 : 1;
            for (int fn = 0; fn < fns && !on; fn++) {
                pd.fn = (uint8_t)fn;
                uint32_t id = pci_read(pd, 0);   // QEMU, Bochs; VirtualBox; VMSVGA (VirtualBox's, QEMU's)
                if (id == 0x11111234 || id == 0xBEEF80EE || id == 0x040515AD) probe(pd, id, was);
            }
        }
}
