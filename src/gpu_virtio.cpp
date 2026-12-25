// virtio-gpu, 2D (QEMU: -device virtio-vga or virtio-gpu-pci; libvirt: <model
// type='virtio'/>; Linux: drm/virtio): a screen of any size, set at any time.
//
// The framebuffer is a piece of vmdos's own memory that the host has a copy
// of ("resource"). video.c draws in it and marks the rows it wrote; after
// each redraw push() has the host copy those rows and show them. It doesn't
// wait: a frame drawn while the last one is still on its way goes with the next.
//
// The host says what size it would like (its window resized, a SPICE or VNC
// client's screen): a "display" event, polled from the timer, then
// GET_DISPLAY_INFO; video.c follows it (video_host_size). Games' own modes
// (monitor=match) and DESK's Settings set one through struct vmd_modes.
//
// A virtio-vga is a plain VGA with a linear framebuffer until its first
// scanout is set, so the boot log is the firmware's screen as ever, and this
// takes over as DOS starts. A virtio-gpu-pci has no other framebuffer.
// "virtiogpu=off" leaves the card alone; "resize=off" doesn't follow the host.
#include "virtio.hpp"
#include "vmd.h"

extern "C" {
extern int vga_native;
int video_screen(vmd_screen* now, const vmd_screen* to);
int video_screen_ram(uint8_t* mem, uint32_t w, uint32_t h, void (*push)(volatile uint8_t* dirty, uint32_t rows, int wait));
int video_modes(const vmd_modes* m);
void video_host_size(uint32_t w, uint32_t h);
void video_hold(void);
void video_release(void);
}

namespace {

enum : uint32_t { C_DISPLAY_INFO = 0x100, C_CREATE_2D = 0x101, C_UNREF = 0x102, C_SET_SCANOUT = 0x103,
                  C_FLUSH = 0x104, C_TRANSFER_2D = 0x105, C_ATTACH_BACKING = 0x106 };
const uint32_t R_OK = 0x1100, R_ERR = 0x1200;
const uint32_t FMT_BGRX = 2;                    // B8G8R8X8: blue in the lowest byte
enum { CFG_EVENTS = 0, CFG_CLEAR = 4 };
const uint32_t EV_DISPLAY = 1;

struct Hdr { uint32_t type, flags; uint64_t fence; uint32_t ctx, pad; };
struct Rect { uint32_t x, y, w, h; };
struct Create { Hdr h; uint32_t id, format, w, hgt; };
struct Unref { Hdr h; uint32_t id, pad; };
struct Attach { Hdr h; uint32_t id, n; uint64_t addr; uint32_t len, pad; };
struct Scanout { Hdr h; Rect r; uint32_t scanout, id; };
struct Transfer { Hdr h; Rect r; uint64_t offset; uint32_t id, pad; };
struct Flush { Hdr h; Rect r; uint32_t id, pad; };
struct Info { Hdr h; struct { Rect r; uint32_t enabled, flags; } m[16]; };
static_assert(sizeof(Hdr) == 24 && sizeof(Attach) == 48 && sizeof(Transfer) == 56 && sizeof(Info) == 408, "virtio-gpu layouts");

const int SPANS = 4;                            // pieces of the screen sent a frame, at most
const int FIRST = 2;                            // descriptors 0, 1: cmd()'s; the frame's from here
const uint32_t MIN_W = 640, MIN_H = 400, MAX_W = 4096, MAX_H = 4096;   // what video.c draws on
const uint32_t ROOM = 1920 * 1080 * 4;          // taken at the start where there's plenty, so growing doesn't have to find it

struct Slot { uint8_t req[64]; uint8_t resp[64]; };

VirtioDev v;
Virtq q;
uint8_t* ctl;                                   // a page: cmd()'s request, its answer at 1024
Slot* slots;                                    // a page: the frame's
bool on, dead;
int inflight;                                   // the frame's commands still out
uint32_t sent_at, errors;

uint8_t* mem;                                   // the framebuffer, mem_len of memory
uint32_t mem_len, cur_w, cur_h, cur_id;
uint32_t host_w, host_h;                        // the size the host would like

void reap()
{
    while (q.has_used()) {
        VirtqUsed u = q.take();
        if ((int)u.id < FIRST || !inflight) continue;
        inflight--;
        uint32_t r = *(volatile uint32_t*)slots[(u.id - FIRST) / 2].resp;
        if (r >= R_ERR && errors++ < 5) kprintf("virtio-gpu: a redraw: error %x\n", r);
    }
}

bool drain(uint32_t ms)                         // the frame on its way, there
{
    for (uint32_t i = 0; i < ms * 20; i++) {
        reap();
        if (!inflight) return true;
        kdelay_us(50);
    }
    return false;
}

void chain(int d, void* req, uint32_t n, void* resp, uint32_t rn)
{
    volatile VirtqDesc* t = q.desc();
    t[d].addr = (uint32_t)(uintptr_t)req; t[d].len = n; t[d].flags = VQ_NEXT; t[d].next = (uint16_t)(d + 1);
    t[d + 1].addr = (uint32_t)(uintptr_t)resp; t[d + 1].len = rn; t[d + 1].flags = VQ_WRITE; t[d + 1].next = 0;
    q.push((uint16_t)d);
}

// One command, waited for. The answer is at ctl + 1024. With video_hold.
bool cmd(const void* req, uint32_t n, uint32_t rn = sizeof(Hdr))
{
    if (dead) return false;
    volatile uint32_t* resp = (volatile uint32_t*)(ctl + 1024);
    if (drain(1000)) {
        memcpy(ctl, req, n);
        *resp = 0;
        chain(0, ctl, n, ctl + 1024, rn);
        virtio_notify(v, 0, q);
        for (int i = 0; i < 100000; i++) {
            if (q.has_used()) {
                q.take();
                if (*resp >= R_OK && *resp < R_ERR) return true;
                kprintf("virtio-gpu: command %x: error %x\n", *(const uint32_t*)req, *resp);
                return false;
            }
            kdelay_us(10);
        }
    }
    dead = true;                                // (its answer may still come: the queue isn't used again)
    kprintf("virtio-gpu: command %x: no answer\n", *(const uint32_t*)req);
    return false;
}

// video.c, after a redraw (one CPU at a time): rows marked in dirty go to
// the host. wait: the last picture there'll be (vmdos stopped).
void push(volatile uint8_t* dirty, uint32_t rows, int wait)
{
    if (dead || !cur_id) return;
    reap();
    if (inflight && !(wait && drain(200))) {
        if (ticks - sent_at > 5000 && errors++ < 5) { kprintf("virtio-gpu: a redraw isn't answered\n"); sent_at = ticks; }
        return;                                 // the marks stay
    }
    if (rows > cur_h) rows = cur_h;
    struct { uint32_t y0, y1; } s[SPANS];
    int n = 0;
    for (uint32_t y = 0; y < rows; y++) {
        if (!dirty[y]) continue;
        dirty[y] = 0;
        if (n && (y - s[n - 1].y1 < 16 || n == SPANS)) s[n - 1].y1 = y + 1;
        else { s[n].y0 = y; s[n].y1 = y + 1; n++; }
    }
    if (!n) return;
    __sync_synchronize();                       // the marks are off before the host reads: a row written from now on is marked again
    int k = 0;
    for (int i = 0; i < n; i++) {
        Rect r = { 0, s[i].y0, cur_w, s[i].y1 - s[i].y0 };
        Transfer t = {};
        t.h.type = C_TRANSFER_2D; t.r = r; t.offset = (uint64_t)r.y * cur_w * 4; t.id = cur_id;
        Flush f = {};
        f.h.type = C_FLUSH; f.r = r; f.id = cur_id;
        memcpy(slots[k].req, &t, sizeof t);
        chain(FIRST + 2 * k, slots[k].req, sizeof t, slots[k].resp, sizeof(Hdr)); k++;
        memcpy(slots[k].req, &f, sizeof f);
        chain(FIRST + 2 * k, slots[k].req, sizeof f, slots[k].resp, sizeof(Hdr)); k++;
    }
    inflight = k;
    sent_at = ticks;
    virtio_notify(v, 0, q);
}

void clamp(uint32_t& w, uint32_t& h)
{
    w = w < MIN_W ? MIN_W : w > MAX_W ? MAX_W : w;
    h = h < MIN_H ? MIN_H : h > MAX_H ? MAX_H : h;
}

bool ask_host()                                 // host_w, host_h; false: it doesn't say
{
    Hdr h = {};
    h.type = C_DISPLAY_INFO;
    if (!cmd(&h, sizeof h, sizeof(Info))) return false;
    const Info* in = (const Info*)(ctl + 1024);
    if (!in->m[0].enabled || !in->m[0].r.w || !in->m[0].r.h) return false;   // (its window closed: as it was)
    host_w = in->m[0].r.w; host_h = in->m[0].r.h;
    clamp(host_w, host_h);
    return true;
}

void unref(uint32_t id)
{
    Unref u = {};
    u.h.type = C_UNREF; u.id = id;
    cmd(&u, sizeof u);
}

// The screen w x h. The old one stays until the new one is up.
bool set_size(uint32_t w, uint32_t h)
{
    if (dead) return false;
    if (cur_id && w == cur_w && h == cur_h) return true;
    video_hold();
    uint32_t len = w * h * 4, nlen = mem_len;
    uint8_t* m = mem;
    bool ok = false;
    if (len > mem_len) {
        nlen = len;
        if (!mem && len < ROOM && phys_spare() / 8 > ROOM) nlen = ROOM;
        m = nlen + 4096 <= phys_spare() ? (uint8_t*)phys_try_alloc(nlen) : nullptr;
        if (!m) kprintf("virtio-gpu: no memory for %ux%u\n", w, h);
    }
    uint32_t id = cur_id == 1 ? 2 : 1;
    if (m) {
        Create c = {};
        c.h.type = C_CREATE_2D; c.id = id; c.format = FMT_BGRX; c.w = w; c.hgt = h;
        if (cmd(&c, sizeof c)) {
            Attach a = {};
            a.h.type = C_ATTACH_BACKING; a.id = id; a.n = 1; a.addr = (uint32_t)(uintptr_t)m; a.len = len;
            Scanout s = {};
            s.h.type = C_SET_SCANOUT; s.r = { 0, 0, w, h }; s.id = id;
            ok = cmd(&a, sizeof a) && cmd(&s, sizeof s);
            if (!ok) unref(id);
        }
    }
    if (ok) {
        uint32_t old = cur_id;
        video_screen_ram(m, w, h, push);
        cur_id = id; cur_w = w; cur_h = h;
        if (old) unref(old);
        if (m != mem) {
            if (mem && !dead) phys_release(mem, mem_len);
            mem = m; mem_len = nlen;
        }
    } else if (m && m != mem && !dead) phys_release(m, nlen);   // (dead: the host may still have it)
    video_release();
    return ok;
}

// ---- struct vmd_modes: monitor=match, DESK's Settings ----
int list(vmd_mode* m, int max)
{
    static const uint16_t sz[][2] = { { 640, 400 }, { 640, 480 }, { 720, 400 }, { 720, 480 }, { 800, 600 }, { 1024, 768 },
        { 1152, 864 }, { 1280, 720 }, { 1280, 800 }, { 1280, 960 }, { 1280, 1024 }, { 1366, 768 }, { 1440, 900 }, { 1600, 900 },
        { 1600, 1200 }, { 1680, 1050 }, { 1920, 1080 }, { 1920, 1200 }, { 2560, 1440 }, { 3840, 2160 } };
    if (!on || dead) return 0;
    int n = 0;
    bool now = false;
    auto add = [&](uint32_t w, uint32_t h, uint16_t flags) {
        for (int i = 0; i < n; i++) if (m[i].w == w && m[i].h == h) return;
        if (n == max) return;
        if (w == cur_w && h == cur_h) { flags |= 1; now = true; }
        m[n++] = vmd_mode{ (uint16_t)w, (uint16_t)h, 60, flags };
    };
    add(host_w, host_h, 2);
    if (cur_w != host_w || cur_h != host_h) add(cur_w, cur_h, 0);
    uint32_t most = mem_len > phys_spare() / 2 ? mem_len : phys_spare() / 2;
    for (auto& s : sz) if ((uint32_t)s[0] * s[1] * 4 <= most) add(s[0], s[1], 0);
    return n;
}

int set(int w, int h, int)
{
    if (!on || dead) return -1;
    if (!w) { w = (int)host_w; h = (int)host_h; }
    if ((uint32_t)w < MIN_W || (uint32_t)w > MAX_W || (uint32_t)h < 350 || (uint32_t)h > MAX_H) return -1;
    return set_size((uint32_t)w, (uint32_t)h) ? 0 : -1;
}

const vmd_modes modes = { "virtio-gpu", list, set };

bool probe(const PciDevice& pd)
{
    // Another card's screen is the one in use: this one stays dark.
    vmd_screen was = {};
    video_screen(&was, nullptr);
    uint64_t boot = boot_fb_phys();
    if (was.w) {
        bool ours = false;
        for (int b = 0; b < 6; b++) {
            uint32_t bar = pci_read(pd, 0x10 + 4 * b);
            if (bar & 1) continue;
            uint64_t base = bar & ~0xFull;
            if ((bar & 6) == 4 && b < 5) base |= (uint64_t)pci_read(pd, 0x14 + 4 * ++b) << 32;
            if (base && base == boot) ours = true;   // (a virtio-vga's framebuffer is at the start of its BAR 0)
        }
        if (!ours) { kprintf("virtio-gpu %02x:%02x.%u: the screen is another card's: not used\n", pd.bus, pd.dev, pd.fn); return false; }
    }
    if (!virtio_open(v, pd)) return false;      // (reset: a virtio-vga goes on showing its VGA side)
    uint32_t got;
    if (!virtio_features(v, 0, &got) || !virtio_queue(v, 0, q, 64) || q.size < FIRST + 4 * SPANS) {
        kprintf("virtio-gpu %02x:%02x.%u: can't be used\n", pd.bus, pd.dev, pd.fn);
        virtio_fail(v);
        return false;
    }
    ctl = (uint8_t*)phys_alloc(4096);
    slots = (Slot*)phys_alloc(4096);
    virtio_ready(v);
    uint32_t w = was.w, h = was.h;
    if (!ask_host()) { host_w = w ? w : 1280; host_h = h ? h : 800; clamp(host_w, host_h); }
    // The size the host would like, unless one was asked for
    if (!w || !(strstr(cmdline, "resize=off") || strstr(cmdline, "vga="))) { w = host_w; h = host_h; }
    clamp(w, h);
    if (dead || !set_size(w, h)) { virtio_fail(v); return false; }
    on = true;
    video_modes(&modes);
    kprintf("virtio-gpu %02x:%02x.%u: %ux%u%s\n", pd.bus, pd.dev, pd.fn, w, h,
            strstr(cmdline, "resize=off") ? "" :
            strstr(cmdline, "monitor=window") ? ", follows the host's window" : ", takes the size of DOS's mode");
    return true;
}

} // namespace

// Called by video_init with no framebuffer at all, else as DOS starts. 1: it has the screen.
extern "C" int gpu_virtio_init(void)
{
    static bool tried;
    if (tried) return on;
    tried = true;
    if (vga_native || strstr(cmdline, "virtiogpu=off")) return 0;
    for (int bus = 0; bus < 256 && !on; bus++)
        for (int dv = 0; dv < 32 && !on; dv++) {
            PciDevice pd{(uint8_t)bus, (uint8_t)dv, 0};
            uint32_t id0 = pci_read(pd, 0);
            if ((id0 & 0xFFFF) == 0xFFFF) continue;
            int fns = (pci_read(pd, 0x0C) >> 16) & 0x80 ? 8 : 1;
            for (int fn = 0; fn < fns && !on; fn++) {
                pd.fn = (uint8_t)fn;
                if (pci_read(pd, 0) == 0x10501AF4 && probe(pd)) return 1;
            }
        }
    return 0;
}

extern "C" int gpu_virtio_on(void) { return on && !dead; }

// From video_match_tick (ordinary code): has the host's window changed? Told
// to video.c once it has stayed so for a moment (it is being dragged).
extern "C" void gpu_virtio_tick(void)
{
    static uint32_t looked, since;
    static bool moving;
    if (!on || dead || ticks - looked < 50) return;
    looked = ticks;
    if (virtio_cfg32(v, CFG_EVENTS) & EV_DISPLAY) {
        virtio_cfg32_write(v, CFG_CLEAR, EV_DISPLAY);
        uint32_t w = host_w, h = host_h;
        video_hold();
        bool ok = ask_host();
        video_release();
        if (ok && (w != host_w || h != host_h)) { moving = true; since = ticks; }
    }
    if (moving && ticks - since >= 250) { moving = false; video_host_size(host_w, host_h); }
}
