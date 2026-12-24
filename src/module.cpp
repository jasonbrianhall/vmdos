// Loadable kernel modules (.VMD): see vmd.h.
//
// VMMOD.COM (dos/vmmod.asm) reads the file with DOS and hands it over in
// pieces (INT 2Fh AX=564Fh), so a module can come from any drive DOS has.
// The kernel only lays it out and links it: modules reach the kernel through
// struct vmd_kapi alone, and drivers in them become ordinary net cards.
//
//   BL=0  begin: DX:CX = its size                       AX=0, or an error
//   BL=1  a piece: DS:SI, CX bytes
//   BL=2  link it (not started): AX=0 / error; ES:DI gets its firmware list
//         (names, each NUL-ended, then an empty one), at most 1024 bytes
//   BL=3  begin a firmware file: DS:SI its name, DX:CX its size
//   BL=4  a piece of it: DS:SI, CX bytes
//   BL=5  start the linked module (its init)          AX=0 / its error
//   BL=6  list: ES:DI gets text (CX bytes room)
//   BL=7  drop a module that was linked but not started
//   BL=8  a module's status / BL=9 its control: DS:SI "name op args" in,
//         ES:DI text out (CX room)
//
// Errors (AX): 1 no memory, 2 not a module, 3 wrong ABI, 4 relocation or
// symbol it can't resolve, 5 loaded already, 6 nothing pending, 7 bad call,
// 8 no such module, 9 init failed (then CX = its code) / the command
// failed, 10 the command isn't done yet (BL=9: ask again in a moment).
#include "net.hpp"                              // (hw.hpp: kernel.h, as C)
#include "vmd.h"
#include <stdarg.h>


namespace {

int strcmp(const char* a, const char* b) { while (*a && *a == *b) a++, b++; return (uint8_t)*a - (uint8_t)*b; }

// ---- ELF (32-bit, relocatable) ----
struct Ehdr { uint8_t ident[16]; uint16_t type, machine; uint32_t version, entry, phoff, shoff, flags;
              uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; };
struct Shdr { uint32_t name, type, flags, addr, offset, size, link, info, addralign, entsize; };
struct Sym  { uint32_t name, value, size; uint8_t info, other; uint16_t shndx; };
struct Rel  { uint32_t offset, info; };
struct Rela { uint32_t offset, info; int32_t addend; };
enum { SHT_PROGBITS = 1, SHT_SYMTAB = 2, SHT_RELA = 4, SHT_NOBITS = 8, SHT_REL = 9, SHF_ALLOC = 2,
       SHN_UNDEF = 0, SHN_ABS = 0xFFF1, SHN_COMMON = 0xFFF2,
       R_386_NONE = 0, R_386_32 = 1, R_386_PC32 = 2, R_386_PLT32 = 4 };

const int MAXMOD = 16, MAXFW = 16;

struct Module {
    char name[16];
    const vmd_module* m;
    const char* const* (*fw)(const vmd_kapi*);  // its vmd_firmware (vmd.h), 0: none
    uint8_t* mem; uint32_t mem_len;             // its sections
    bool started;
    int cards;
    int (*ctl)(int op, void* buf, unsigned len);   // its own VMMOD commands (set_control), 0: none
};
Module mods[MAXMOD];
int nmods;

// the file coming in (BL=0/1) and the module linked but not yet started (BL=2)
uint8_t* img; uint32_t img_len, img_got;
Module* pending;

struct Firmware { char name[64]; uint8_t* data; uint32_t len, got; };
Firmware fws[MAXFW];
int nfws;
Firmware* fw_in;

// what VMD modules' cards are, to net.cpp
struct ModCard { net::Card* c; vmd_card vc; const Module* mod; };
ModCard mcards[net::MAXCARDS];
int nmcards;

vmd_card* vc_of(net::Card& c) { return (vmd_card*)c.m.vc; }
void copy_back(net::Card& c)
{
    vmd_card* v = vc_of(c);
    memcpy(c.mac, v->mac, 6);
    memcpy(c.name, v->name, sizeof c.name);
    c.name[sizeof c.name - 1] = 0;
}

// the NicDriver every module card goes through
bool m_match(uint32_t, uint32_t) { return false; }      // modules' cards are found by register_netdev
bool m_init(net::Card& c) { vmd_card* v = vc_of(c); bool ok = v->ops->start(v); copy_back(c); return ok; }
bool m_link(net::Card& c) { vmd_card* v = vc_of(c); return v->ops->link && v->ops->link(v); }
void m_mode(net::Card& c, int m) { vmd_card* v = vc_of(c); if (v->ops->set_mode) v->ops->set_mode(v, m); }
void m_mac(net::Card& c, const uint8_t* a) { vmd_card* v = vc_of(c); if (v->ops->set_mac) v->ops->set_mac(v, a); }
void m_poll(net::Card& c) { vmd_card* v = vc_of(c); if (v->ops->poll) v->ops->poll(v); }
bool m_send(net::Card& c, const uint8_t* f, unsigned len) { vmd_card* v = vc_of(c); return v->ops->send(v, f, len); }
const net::NicDriver nic_module = { net::KIND_MODULE, m_match, m_init, m_link, m_mode, m_mac, m_poll, m_send, 0, 0 };

// ---- the kernel's side of vmd_kapi ----
void k_log(const char* fmt, ...) { va_list ap; va_start(ap, fmt); kvprintf(fmt, ap); va_end(ap); }
void k_logv(const char* fmt, __builtin_va_list ap) { kvprintf(fmt, ap); }
void* k_page_alloc(uint32_t n) { return phys_try_alloc(n); }
void k_page_free(void* p, uint32_t n) { phys_release(p, n); }
void k_udelay(uint32_t us) { kdelay_us(us); }
PciDevice pd(const vmd_pci* d) { PciDevice p; p.bus = d->bus; p.dev = d->dev; p.fn = d->fn; return p; }
uint32_t k_pci_read(const vmd_pci* d, int off) { return pci_read(pd(d), off & ~3); }
void k_pci_write(const vmd_pci* d, int off, uint32_t v) { pci_write(pd(d), off & ~3, v); }
volatile void* k_map_bar(const vmd_pci* d, int bar, uint32_t len) { return net::map_bar_n(pd(d), bar, len); }
int k_pci_d0(const vmd_pci* d) { return net::pci_d0(pd(d)); }

int k_register_netdev(const vmd_netdev_ops* ops)
{
    if (!net::ready()) { kprintf("module: the network is off (net=off): no cards\n"); return 0; }
    int started = 0;
    static const uint8_t subs[] = { 0x80, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07 };   // other (wireless), Ethernet, ...
    for (uint8_t sub : subs) {
        PciDevice d;
        for (int i = 0; pci_find_class(0x02, sub, -1, &d, i); i++) {
            uint32_t id = pci_read(d, 0), sid = pci_read(d, 0x2C);
            if (!ops->match(id, sid) || net::pci_claimed(d)) continue;
            if (nmcards == net::MAXCARDS) return started;
            net::Card* c = net::add_card();
            if (!c) { kprintf("module: no room for another card\n"); return started; }
            ModCard& mc = mcards[nmcards++];
            memset(&mc.vc, 0, sizeof mc.vc);
            mc.c = c;
            mc.mod = pending;
            mc.vc.ops = ops;
            mc.vc.pci.bus = d.bus; mc.vc.pci.dev = d.dev; mc.vc.pci.fn = d.fn;
            mc.vc.vendor = id & 0xFFFF; mc.vc.device = id >> 16;
            mc.vc.sub_vendor = sid & 0xFFFF; mc.vc.sub_device = sid >> 16;
            mc.vc.kernel = c;
            c->drv = &nic_module; c->kind = net::KIND_MODULE; c->pci = d;
            c->vendor = mc.vc.vendor; c->device = mc.vc.device;
            c->m.vc = &mc.vc;
            kprintf("module: PCI %02x:%02x.%u %04x:%04x\n", d.bus, d.dev, d.fn, c->vendor, c->device);
            if (net::start_card(*c)) { net::card_started(*c); started++; }
            else kprintf("module: %04x:%04x didn't start\n", c->vendor, c->device);
        }
    }
    if (pending) pending->cards += started;
    return started;
}
void k_rx(vmd_card* v, const uint8_t* f, unsigned len) { net::card_rx(*(net::Card*)v->kernel, f, len); }
int k_rx_room(vmd_card* v) { return net::card_room(*(net::Card*)v->kernel); }

const void* k_firmware(const char* name, uint32_t* len)
{
    for (int i = 0; i < nfws; i++)
        if (fws[i].got == fws[i].len && !strcmp(fws[i].name, name)) { if (len) *len = fws[i].len; return fws[i].data; }
    return 0;
}

volatile void* k_map_phys(uint64_t phys, uint32_t len) { return (volatile void*)map_mmio64(phys, len); }
int k_set_control(int (*fn)(int, void*, unsigned))
{
    if (!pending) return 1;
    pending->ctl = fn;
    return 0;
}
}   // namespace
extern "C" int audio_hda_quirk(const vmd_hda_quirk* q);  // audio.cpp
extern "C" int video_scaler(const vmd_scaler* s);         // video.c
extern "C" int video_screen(vmd_screen* now, const vmd_screen* to);   // video.c
extern "C" void video_scaler_why(const char* why);         // video.c
extern "C" int video_modes(const vmd_modes* m);            // video.c
extern "C" int video_scaler_screens(int n, int (*select)(int));   // video.c
extern "C" int audio_started(void (*fn)(const vmd_pci* hda));   // audio.cpp
extern "C" int audio_sounding(void (*fn)(const vmd_pci* hda));  // audio.cpp
extern "C" void audio_use(const vmd_pci* hda);              // sound.c
extern "C" int audio_rescan(void);                         // sound.c
namespace {

const vmd_kapi kapi = {
    sizeof(vmd_kapi), VMD_ABI,
    k_log, k_logv,
    k_page_alloc, k_page_free,
    k_udelay, &ticks,
    k_pci_read, k_pci_write, k_map_bar, k_pci_d0,
    k_register_netdev, k_rx, k_rx_room,
    k_firmware,
    k_map_phys,
    k_set_control,
    audio_hda_quirk,
    audio_rescan,
    video_scaler,
    video_screen,
    video_scaler_why,
    audio_use,
    audio_started,
    video_scaler_screens,
    audio_sounding,
    video_modes,
};

// ---- linking ----
void drop_img() { if (img) phys_release(img, img_len); img = 0; img_len = img_got = 0; }

int link(const char* want_name)
{
    const Ehdr* e = (const Ehdr*)img;
    if (img_got < sizeof(Ehdr) || memcmp(e->ident, "\x7f" "ELF\x01\x01", 6) || e->type != 1 || e->machine != 3 ||
        e->shentsize != sizeof(Shdr) || (uint64_t)e->shoff + (uint64_t)e->shnum * sizeof(Shdr) > img_got) return 2;
    const Shdr* sh = (const Shdr*)(img + e->shoff);
    int n = e->shnum;
    for (int i = 0; i < n; i++)
        if (sh[i].type != SHT_NOBITS && (uint64_t)sh[i].offset + sh[i].size > img_got) return 2;

    // lay out the SHF_ALLOC sections (and COMMON symbols after them)
    static uint32_t at[256];
    if (n > 256) return 2;
    uint32_t total = 0;
    for (int i = 0; i < n; i++) {
        at[i] = 0;
        if (!(sh[i].flags & SHF_ALLOC) || !sh[i].size) continue;
        uint32_t a = sh[i].addralign > 1 ? sh[i].addralign : 1;
        total = (total + a - 1) & ~(a - 1);
        at[i] = total;
        total += sh[i].size;
    }
    int symtab = -1;
    for (int i = 0; i < n; i++) if (sh[i].type == SHT_SYMTAB) symtab = i;
    if (symtab < 0) return 2;
    const Sym* syms = (const Sym*)(img + sh[symtab].offset);
    uint32_t nsyms = sh[symtab].size / sizeof(Sym);
    const char* strs = (const char*)(img + sh[sh[symtab].link].offset);
    uint32_t common_at = (total + 15) & ~15u;
    for (uint32_t s = 0; s < nsyms; s++)
        if (syms[s].shndx == SHN_COMMON) {
            uint32_t a = syms[s].value > 1 ? syms[s].value : 1;
            common_at = (common_at + a - 1) & ~(a - 1);
            common_at += syms[s].size;
        }
    total = common_at ? common_at : 16;
    uint32_t mem_len = (total + 4095) & ~4095u;
    uint8_t* mem = (uint8_t*)phys_try_alloc(mem_len);
    if (!mem) return 1;
    for (int i = 0; i < n; i++)
        if ((sh[i].flags & SHF_ALLOC) && sh[i].type != SHT_NOBITS && sh[i].size)
            memcpy(mem + at[i], img + sh[i].offset, sh[i].size);

    // symbol values
    static uint32_t* val;
    static uint32_t val_cap;
    if (nsyms > val_cap) {
        if (val) phys_release(val, (val_cap * 4 + 4095) & ~4095u);
        val_cap = (nsyms + 1023) & ~1023u;
        val = (uint32_t*)phys_try_alloc((val_cap * 4 + 4095) & ~4095u);
        if (!val) { val_cap = 0; phys_release(mem, mem_len); return 1; }
    }
    uint32_t common_next = (([&] { uint32_t t = 0; for (int i = 0; i < n; i++) if ((sh[i].flags & SHF_ALLOC) && sh[i].size && at[i] + sh[i].size > t) t = at[i] + sh[i].size; return t; })() + 15) & ~15u;
    const vmd_module* mod = 0;
    uint32_t fwfn = 0;
    for (uint32_t s = 1; s < nsyms; s++) {
        const Sym& y = syms[s];
        const char* nm = strs + y.name;
        if (y.shndx == SHN_UNDEF) {
            if ((y.info >> 4) == 2) { val[s] = 0; continue; }          // weak: 0
            if (!*nm) { val[s] = 0; continue; }
            kprintf("module: %s: unresolved symbol %s (modules use struct vmd_kapi, not the kernel's names)\n", want_name, nm);
            phys_release(mem, mem_len);
            return 4;
        } else if (y.shndx == SHN_ABS) val[s] = y.value;
        else if (y.shndx == SHN_COMMON) {
            uint32_t a = y.value > 1 ? y.value : 1;
            common_next = (common_next + a - 1) & ~(a - 1);
            val[s] = (uint32_t)mem + common_next;
            common_next += y.size;
        } else if (y.shndx < n) val[s] = (uint32_t)mem + at[y.shndx] + y.value;
        else val[s] = 0;
        if ((y.info >> 4) == 1 && !strcmp(nm, "vmd_module")) mod = (const vmd_module*)val[s];
        if ((y.info >> 4) == 1 && !strcmp(nm, "vmd_firmware")) fwfn = val[s];
    }

    // relocations
    for (int i = 0; i < n; i++) {
        if (sh[i].type != SHT_REL && sh[i].type != SHT_RELA) continue;
        int tgt = sh[i].info;
        if (tgt >= n || !(sh[tgt].flags & SHF_ALLOC)) continue;
        bool rela = sh[i].type == SHT_RELA;
        uint32_t cnt = sh[i].size / (rela ? sizeof(Rela) : sizeof(Rel));
        for (uint32_t k = 0; k < cnt; k++) {
            uint32_t off, info; int32_t add = 0;
            if (rela) { const Rela& r = ((const Rela*)(img + sh[i].offset))[k]; off = r.offset; info = r.info; add = r.addend; }
            else { const Rel& r = ((const Rel*)(img + sh[i].offset))[k]; off = r.offset; info = r.info; }
            uint32_t sym = info >> 8, type = info & 0xFF;
            if (off + 4 > sh[tgt].size || sym >= nsyms) { phys_release(mem, mem_len); return 4; }
            uint32_t* p = (uint32_t*)(mem + at[tgt] + off);
            if (!rela) add = (int32_t)*p;
            uint32_t S = val[sym];
            switch (type) {
            case R_386_NONE: break;
            case R_386_32: *p = S + add; break;
            case R_386_PC32: case R_386_PLT32: *p = S + add - (uint32_t)p; break;
            default:
                kprintf("module: %s: relocation type %u not supported\n", want_name, type);
                phys_release(mem, mem_len);
                return 4;
            }
        }
    }
    if (!mod || mod->magic != VMD_MAGIC) { kprintf("module: %s: no vmd_module in it\n", want_name); phys_release(mem, mem_len); return 2; }
    if (mod->abi != VMD_ABI) {
        kprintf("module: %s: built for module ABI %u, this vmdos has %u\n", want_name, mod->abi, VMD_ABI);
        phys_release(mem, mem_len);
        return 3;
    }
    for (int i = 0; i < nmods; i++)
        if (!strcmp(mods[i].name, mod->name)) { phys_release(mem, mem_len); return 5; }
    if (nmods == MAXMOD) { phys_release(mem, mem_len); return 1; }
    Module& m = mods[nmods];
    memset(&m, 0, sizeof m);
    for (int i = 0; i < 15 && mod->name[i]; i++) m.name[i] = mod->name[i];
    m.fw = (const char* const* (*)(const vmd_kapi*))fwfn;
    m.m = mod; m.mem = mem; m.mem_len = mem_len;
    pending = &m;
    kprintf("module: %s linked at %08x (%u KB)\n", m.name, (uint32_t)mem, mem_len >> 10);
    return 0;
}

// Start the linked module (BL=5, and the built-in ones). 0, or an error with
// *n = init's code; else *n = its cards.
int start_pending(int* n)
{
    if (!pending) return 6;
    Module& m = *pending;
    int e = m.m->init(&kapi);
    if (e) {
        kprintf("module: %s: init failed (%d)\n", m.name, e);
        if (!m.cards) phys_release(m.mem, m.mem_len);   // (with cards started its code stays: they point into it)
        else { m.started = true; nmods++; }
        pending = 0;
        *n = e;
        return 9;
    }
    m.started = true;
    nmods++;
    pending = 0;
    kprintf("module: %s started (%d card%s)\n", m.name, m.cards, m.cards == 1 ? "" : "s");
    *n = m.cards;
    return 0;
}

// text out to a DOS buffer
struct Out { char* p; unsigned room, n; };
void out(Out& o, const char* fmt, ...)
{
    if (o.n + 1 >= o.room) return;
    va_list ap; va_start(ap, fmt);
    int k = vsnprintf(o.p + o.n, o.room - o.n, fmt, ap);
    va_end(ap);
    if (k > 0) o.n += (unsigned)k < o.room - o.n ? (unsigned)k : o.room - o.n - 1;
}

// "name rest": the first card of the module by that name (case aside)
vmd_card* card_of(const char* name, const char** rest)
{
    int l = 0;
    while (name[l] && name[l] != ' ') l++;
    *rest = name + l + (name[l] == ' ');
    for (int i = 0; i < nmcards; i++) {
        const char* m = mcards[i].mod ? mcards[i].mod->name : "";
        int k = 0;
        while (k < l && m[k] && (m[k] | 0x20) == (name[k] | 0x20)) k++;
        if (k == l && !m[k]) return &mcards[i].vc;
    }
    return 0;
}

// "name rest": a started module by that name with its own commands
Module* ctl_module_of(const char* name, const char** rest)
{
    int l = 0;
    while (name[l] && name[l] != ' ') l++;
    *rest = name + l + (name[l] == ' ');
    for (int i = 0; i < nmods; i++) {
        const char* m = mods[i].name;
        int k = 0;
        while (k < l && m[k] && (m[k] | 0x20) == (name[k] | 0x20)) k++;
        if (k == l && !m[k] && mods[i].ctl) return &mods[i];
    }
    return 0;
}

} // namespace

// ---- wireless cards (INT 2Fh AX=5677h, VMWIFI.EXE) ----
// Any module card whose ops have .wifi. CL: the card's number (VMNIC's - 1).
//   BL=0  list: ES:DI <- 32 bytes a card (number, in use, state, link,
//         MAC[6], name[20], 2 spare), at most CX bytes; AX = how many
//   BL=1  start a scan                                   AX=0 / error
//   BL=2  its results: ES:DI <- struct vmd_wifi_net each, DX at most;
//         AX = how many, or 0FFFFh while it's still scanning (ask again)
//   BL=3  connect: DS:SI -> ssid (33 bytes) then passphrase (64), NUL-ended
//   BL=4  status: ES:DI <- struct vmd_wifi_status
//   BL=5  disconnect (radio off)
// Errors (AX): 1 no such wireless card, 2 the driver can't, 3 bad request.
static_assert(sizeof(vmd_wifi_net) == 48, "vmd_wifi_net: VMWIFI's struct wnet");
static_assert(sizeof(vmd_wifi_status) == 96, "vmd_wifi_status: VMWIFI's struct wstatus");
namespace {
ModCard* wifi_card(int number)
{
    for (int i = 0; i < nmcards; i++)
        if (mcards[i].vc.ops->wifi && net::card_number(*mcards[i].c) == number) return &mcards[i];
    return 0;
}
}

extern "C" void wifi_api(struct regs* r)
{
    int fn = BL(r);
    BX(r) = 0x564D;
    if (fn == 0) {
        uint8_t* o = (uint8_t*)gptr(LIN(r->v86_es, DI(r)));
        unsigned room = CX(r), n = 0;
        for (int i = 0; i < nmcards; i++) {
            ModCard& m = mcards[i];
            if (!m.vc.ops->wifi) continue;
            if ((n + 1) * 32 <= room) {
                uint8_t* p = o + n * 32;
                vmd_wifi_status st;
                memset(p, 0, 32);
                memset(&st, 0, sizeof st);
                if (m.vc.ops->wifi->status) m.vc.ops->wifi->status(&m.vc, &st);
                p[0] = (uint8_t)net::card_number(*m.c);
                p[1] = net::card_in_use(*m.c);
                p[2] = st.state;
                p[3] = net::card_has_link(*m.c);
                memcpy(p + 4, m.c->mac, 6);
                memcpy(p + 10, m.vc.name, 20);
                p[29] = 0;
            }
            n++;
        }
        AX(r) = (uint16_t)n;
        return;
    }
    ModCard* m = wifi_card(CL(r));
    if (!m) { AX(r) = 1; return; }
    const vmd_wifi_ops* w = m->vc.ops->wifi;
    int e = 2;
    switch (fn) {
    case 1:
        e = w->scan_start ? w->scan_start(&m->vc) : 2;
        break;
    case 2: {
        int max = DX(r);
        int k = w->scan_results ? w->scan_results(&m->vc, (vmd_wifi_net*)gptr(LIN(r->v86_es, DI(r))), max) : -2;
        if (k == -VMD_CTL_PENDING) { AX(r) = 0xFFFF; return; }
        AX(r) = (uint16_t)(k < 0 ? 0 : k);
        return; }
    case 3: {
        char ssid[33], key[64];
        const char* in = (const char*)gptr(LIN(r->v86_ds, SI(r)));
        memcpy(ssid, in, 33); ssid[32] = 0;
        memcpy(key, in + 33, 64); key[63] = 0;
        e = w->connect ? w->connect(&m->vc, ssid, key) : 2;
        memset(key, 0, sizeof key);
        break; }
    case 4: {
        vmd_wifi_status* s = (vmd_wifi_status*)gptr(LIN(r->v86_es, DI(r)));
        memset(s, 0, sizeof *s);
        e = w->status ? w->status(&m->vc, s) : 2;
        break; }
    case 5:
        e = w->disconnect ? w->disconnect(&m->vc) : 2;
        break;
    default:
        e = 3;
    }
    AX(r) = (uint16_t)(e < 0 ? 3 : e);
}

extern "C" void module_tick(void)
{
    for (int i = 0; i < nmcards; i++)
        if (mcards[i].vc.ops->tick && mcards[i].c->running) mcards[i].vc.ops->tick(&mcards[i].vc);
}

// Modules built into the kernel (make BUILTIN="ath9k hswhdmi"): whole .VMD
// files in the image ($(BUILD)/builtin.S), linked and started as VMMOD LOAD
// does, just before DOS. modules=off on the command line leaves them out.
struct Builtin { const char* name; const uint8_t* data; uint32_t len; };
extern "C" const Builtin builtin_modules[];              // ends with a 0 name
extern "C" void module_builtin(void)
{
    if (!builtin_modules[0].name) return;
    if (strstr(cmdline, "modules=off")) { kprintf("module: built-in modules left out (modules=off)\n"); return; }
    for (const Builtin* b = builtin_modules; b->name; b++) {
        img = (uint8_t*)b->data; img_len = img_got = b->len;     // (link only reads it)
        int e = link(b->name), n = 0;
        img = 0; img_len = img_got = 0;                 // the image's, not the heap's: not released
        if (!e) e = start_pending(&n);
        if (e) kprintf("module: built-in %s not loaded (error %d, %d)\n", b->name, e, n);
    }
}

extern "C" void module_api(struct regs* r)
{
    int fn = BL(r);
    BX(r) = 0x564D;
    switch (fn) {
    case 0: {
        uint32_t len = (uint32_t)DX(r) << 16 | CX(r);
        drop_img();
        if (len < sizeof(Ehdr) || len > (32u << 20)) { AX(r) = 2; return; }
        img_len = (len + 4095) & ~4095u;
        img = (uint8_t*)phys_try_alloc(img_len);
        if (!img) { img_len = 0; AX(r) = 1; return; }
        AX(r) = 0;
        return; }
    case 1: case 4: {
        uint8_t** dst = fn == 1 ? &img : (fw_in ? &fw_in->data : 0);
        uint32_t* got = fn == 1 ? &img_got : (fw_in ? &fw_in->got : 0);
        uint32_t lim = fn == 1 ? img_got + (img_len - img_got) : (fw_in ? fw_in->len : 0);
        if (!dst || !*dst || *got + CX(r) > lim) { AX(r) = 7; return; }
        memcpy(*dst + *got, gptr(LIN(r->v86_ds, SI(r))), CX(r));
        *got += CX(r);
        AX(r) = 0;
        return; }
    case 2: {
        if (!img) { AX(r) = 6; return; }
        if (pending) { phys_release(pending->mem, pending->mem_len); pending = 0; }
        int e = link("module");
        drop_img();
        AX(r) = (uint16_t)e;
        char* o = (char*)gptr(LIN(r->v86_es, DI(r)));
        unsigned k = 0;
        const char* const* f = e ? 0 : pending->fw ? pending->fw(&kapi) : pending->m->firmware;
        if (f)
            for (; *f; f++) {
                unsigned l = strlen(*f) + 1;
                if (k + l + 1 > 1024) break;
                memcpy(o + k, *f, l);
                k += l;
            }
        o[k] = 0;
        return; }
    case 3: {
        const char* nm = (const char*)gptr(LIN(r->v86_ds, SI(r)));
        uint32_t len = (uint32_t)DX(r) << 16 | CX(r);
        fw_in = 0;
        if (strlen(nm) >= sizeof fws[0].name || len > (16u << 20)) { AX(r) = 7; return; }
        Firmware* f = 0;
        for (int i = 0; i < nfws; i++) if (!strcmp(fws[i].name, nm)) f = &fws[i];
        if (f && f->data) { phys_release(f->data, (f->len + 4095) & ~4095u); f->data = 0; }
        if (!f) { if (nfws == MAXFW) { AX(r) = 1; return; } f = &fws[nfws++]; }
        memset(f, 0, sizeof *f);
        memcpy(f->name, nm, strlen(nm) + 1);
        f->len = len;
        f->data = (uint8_t*)phys_try_alloc(len ? (len + 4095) & ~4095u : 4096);
        if (!f->data) { nfws--; AX(r) = 1; return; }
        fw_in = f;
        AX(r) = 0;
        return; }
    case 5: {
        int n = 0, e = start_pending(&n);
        AX(r) = (uint16_t)e;
        if (e != 6) CX(r) = (uint16_t)n;
        return; }
    case 6: {
        Out o = { (char*)gptr(LIN(r->v86_es, DI(r))), CX(r), 0 };
        if (o.room) o.p[0] = 0;
        for (int i = 0; i < nmods; i++)
            out(o, "%-10s %4u KB  %d card%s  %s\r\n", mods[i].name, mods[i].mem_len >> 10, mods[i].cards,
                mods[i].cards == 1 ? " " : "s", mods[i].m->desc ? mods[i].m->desc : "");
        for (int i = 0; i < nfws; i++)
            out(o, "  firmware %s (%u bytes)\r\n", fws[i].name, fws[i].len);
        AX(r) = (uint16_t)nmods; CX(r) = (uint16_t)o.n;
        return; }
    case 7:
        if (pending) { phys_release(pending->mem, pending->mem_len); pending = 0; }
        drop_img();
        AX(r) = 0;
        return;
    case 8: case 9: {
        const char* in = (const char*)gptr(LIN(r->v86_ds, SI(r)));
        char* o = (char*)gptr(LIN(r->v86_es, DI(r)));
        unsigned room = CX(r);
        const char* rest;
        vmd_card* v = card_of(in, &rest);
        Module* cm = 0;
        if (!v || !v->ops->control) { v = 0; cm = ctl_module_of(in, &rest); }
        if (!v && !cm) { AX(r) = 8; if (room) o[0] = 0; return; }
        static char buf[2048];
        int op = fn == 8 ? VMD_CTL_STATUS : !strncmp(rest, "scan", 4) ? VMD_CTL_SCAN : VMD_CTL_SET;
        buf[0] = 0;
        if (op == VMD_CTL_SET) { unsigned l = strlen(rest); if (l >= sizeof buf) l = sizeof buf - 1; memcpy(buf, rest, l); buf[l] = 0; }
        int e = v ? v->ops->control(v, op, buf, sizeof buf) : cm->ctl(op, buf, sizeof buf);
        buf[sizeof buf - 1] = 0;
        unsigned l = strlen(buf);                       // (a setting says what it did)
        if (room) { if (l >= room) l = room - 1; memcpy(o, buf, l); o[l] = 0; }
        AX(r) = (uint16_t)(e == VMD_CTL_PENDING ? 10 : e ? 9 : 0); CX(r) = (uint16_t)l;
        return; }
    }
    AX(r) = 7;
}
