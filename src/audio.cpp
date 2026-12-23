// Audio output for the bare-metal build: Intel HD Audio, Intel AC'97 and the
// Sound Blaster (Pro 2.0 and later). HD Audio and AC'97 play from the same
// looping DMA ring (16-bit stereo, 48 kHz); the Sound Blaster from its own
// (8-bit mono, 22 kHz, ISA DMA). Each frame the main loop hands us the
// game's mono samples and we write them a little ahead of the hardware's
// play position. No interrupts are used.
// (Driver shared with baremetaldoom, Felix BASIC and Super Mario Bros.; here
// it plays the DOS guest's emulated Sound Blaster, in stereo.)
#include "hw.hpp"
#include "pci.hpp"
#include "audio.hpp"
#include "vmd.h"

static const int kRate = 48000;

static AudioDriver driver = AUDIO_NONE;

// Shared ring: RING_BUFS chunks of CHUNK_FRAMES stereo frames.
#define RING_BUFS    32
#define CHUNK_FRAMES 512
#define RING_FRAMES  (RING_BUFS * CHUNK_FRAMES)
static int16_t ring[RING_FRAMES * 2] __attribute__((aligned(4096)));
static uint32_t write_pos;        // next frame we will write
static uint32_t target_ahead;     // desired latency in frames

static void io_delay(int n) { kdelay_us((uint32_t)n); }   // microseconds

// Some HD Audio controllers (older Intel ones among them) can read memory
// without snooping the CPU's caches: sound still sitting in the cache never
// reaches them, and they play whatever RAM held, heard as static. hda_open
// asks for snooping; as well, what is written for the card is pushed out to
// RAM (CLFLUSH, Pentium 4 / Pentium M and later; without it, nothing).
static int has_clflush = -1;
static uint32_t clflush_line = 64;
static bool clflush_ok() {
    if (has_clflush < 0 && !has_cpuid()) has_clflush = 0;   // a 386 or early 486
    if (has_clflush < 0) {
        uint32_t a = 1, b, c, d;
        __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
        has_clflush = (d >> 19) & 1;
        uint32_t line = ((b >> 8) & 0xFF) * 8;
        if (line >= 16) clflush_line = line;
    }
    return has_clflush;
}
static void flush_lines(const volatile void* p, uint32_t bytes) {
    if (!bytes || !clflush_ok()) return;
    uintptr_t a = (uintptr_t)p & ~(uintptr_t)(clflush_line - 1), end = (uintptr_t)p + bytes;
    for (; a < end; a += clflush_line) __asm__ volatile("clflush %0" :: "m"(*(volatile char*)a));
    __sync_synchronize();                             // flushed before the card is told to look
}

// ================================================================ AC'97
struct __attribute__((packed)) AcBDL { uint32_t addr; uint16_t samples; uint16_t flags; };
static AcBDL ac_bdl[RING_BUFS] __attribute__((aligned(8)));
static uint16_t ac_nam, ac_nabm;

static bool ac97_init() {
    // Class 04/01 is also what Intel's HD Audio controllers (Skylake on, with
    // the DSP enabled) report: an AC'97 has I/O BARs, they have memory BARs.
    PciDevice d;
    bool found = false;
    for (int i = 0; i < 8 && !found; i++) {
        if (!pci_find_class(0x04, 0x01, -1, &d, i)) return false;
        found = (pci_read(d, 0x10) & 1) && (pci_read(d, 0x14) & 1);
    }
    if (!found) return false;
    ac_nam  = pci_read(d, 0x10) & 0xFFFC;
    ac_nabm = pci_read(d, 0x14) & 0xFFFC;
    if (!ac_nam || !ac_nabm) return false;
    pci_write(d, 0x04, pci_read(d, 0x04) | 0x05);     // I/O + bus master

    outl(ac_nabm + 0x2C, 0x00000002);                 // cold reset release
    io_delay(20000);
    outw(ac_nam + 0x00, 0);                           // codec reset
    io_delay(20000);
    outw(ac_nam + 0x02, 0x0000);                      // master volume: max, unmuted
    outw(ac_nam + 0x18, 0x0808);                      // PCM out volume
    if (inw(ac_nam + 0x28) & 1) {                     // variable rate: ask for 48 kHz
        outw(ac_nam + 0x2A, inw(ac_nam + 0x2A) | 1);
        outw(ac_nam + 0x2C, 48000);
    }

    for (int i = 0; i < RING_BUFS; i++) {
        ac_bdl[i].addr = (uint32_t)(uintptr_t)&ring[i * CHUNK_FRAMES * 2];
        ac_bdl[i].samples = CHUNK_FRAMES * 2;         // counted in 16-bit samples
        ac_bdl[i].flags = 0;
    }
    outb(ac_nabm + 0x1B, 0x02);                       // reset PCM-out engine
    io_delay(1000);
    outl(ac_nabm + 0x10, (uint32_t)(uintptr_t)ac_bdl);
    outb(ac_nabm + 0x15, RING_BUFS - 1);              // last valid index
    outb(ac_nabm + 0x1B, 0x01);                       // run
    return true;
}

static uint32_t ac97_play_pos() {
    uint8_t civ = inb(ac_nabm + 0x14) & 31;
    outb(ac_nabm + 0x15, (civ + RING_BUFS - 1) & 31); // keep LVI behind us so it loops forever
    outw(ac_nabm + 0x16, 0x1C);                       // clear status bits
    uint32_t left = inw(ac_nabm + 0x18) / 2;          // frames left in current buffer
    if (left > CHUNK_FRAMES) left = CHUNK_FRAMES;
    return civ * CHUNK_FRAMES + (CHUNK_FRAMES - left);
}

static void ac97_stop() {
    if (ac_nabm) outb(ac_nabm + 0x1B, 0x00);         // PCM-out engine stopped
}

// ================================================================ HD Audio
// Controller: CORB/RIRB for codec verbs, one output stream whose BDL covers
// the ring. Codec: walk the audio function group, find every connected
// output pin (line out, speaker, headphone), follow its connections to a
// DAC, unmute everything on the way and point every DAC at our stream.
static volatile uint8_t* hda;
static uint32_t corb[256] __attribute__((aligned(1024)));
static uint64_t rirb[256] __attribute__((aligned(2048)));
struct __attribute__((packed)) HdaBDL { uint64_t addr; uint32_t len; uint32_t ioc; };
static HdaBDL hda_bdl[RING_BUFS] __attribute__((aligned(128)));
static uint16_t rirb_rp;
static uint32_t sd;               // output stream descriptor offset
static int hda_iss;               // input streams (the first one, at 0x80, records)

static inline uint8_t  r8 (uint32_t o) { return *(volatile uint8_t*)(hda + o); }
static inline uint16_t r16(uint32_t o) { return *(volatile uint16_t*)(hda + o); }
static inline uint32_t r32(uint32_t o) { return *(volatile uint32_t*)(hda + o); }
static inline void w8 (uint32_t o, uint8_t v)  { *(volatile uint8_t*)(hda + o) = v; }
static inline void w16(uint32_t o, uint16_t v) { *(volatile uint16_t*)(hda + o) = v; }
static inline void w32(uint32_t o, uint32_t v) { *(volatile uint32_t*)(hda + o) = v; }

static bool wait_bits32(uint32_t off, uint32_t mask, uint32_t want, int us) {
    while (us-- > 0) { if ((r32(off) & mask) == want) return true; io_delay(1); }
    return false;
}

// Codec commands go through the CORB/RIRB rings, or (Lunar Lake and later,
// as Linux's AZX_DCAPS_PIO_COMMANDS, and anything whose rings don't answer:
// Linux's fallback to "single_cmd") the Immediate Command registers.
static bool hda_pio;              // Immediate Command interface in use
static uint16_t hda_dead;         // codecs that answer neither way: no more verbs to them

static void corb_start() {
    w8(0x4C, 0); w8(0x5C, 0);                         // stop DMA engines
    for (int i = 0; i < 1000 && ((r8(0x4C) & 2) || (r8(0x5C) & 2)); i++) io_delay(1);
    w32(0x40, (uint32_t)(uintptr_t)corb); w32(0x44, 0);
    w8(0x4E, 0x02);                                   // 256 entries (ULI needs it said)
    w16(0x48, 0);
    w16(0x4A, 0x8000);                                // reset read pointer
    for (int i = 0; i < 1000 && !(r16(0x4A) & 0x8000); i++) io_delay(1);   // (NVIDIA: clears itself)
    w16(0x4A, 0);
    for (int i = 0; i < 1000 && (r16(0x4A) & 0x8000); i++) io_delay(1);
    w32(0x50, (uint32_t)(uintptr_t)rirb); w32(0x54, 0);
    w8(0x5E, 0x02);
    w16(0x58, 0x8000);                                // reset write pointer
    w16(0x5A, 1);                                     // response interrupt count, as Linux
    w8(0x5D, 0x05);
    rirb_rp = 0;
    if (hda_pio) return;                              // rings stay idle
    w8(0x4C, 0x02);                                   // CORB run
    w8(0x5C, 0x02);                                   // RIRB run
}

static bool pio_cmd(uint32_t v, uint32_t* resp) {
    int i;
    for (i = 0; i < 1000 && (r16(0x68) & 1); i++) io_delay(1);     // ICB: busy
    if (r16(0x68) & 1) return false;
    w16(0x68, r16(0x68) | 2);                         // clear IRV
    w32(0x60, v);
    w16(0x68, r16(0x68) | 1);                         // send
    for (i = 0; i < 2000; i++) {
        if (r16(0x68) & 2) { if (resp) *resp = r32(0x64); return true; }
        io_delay(1);
    }
    return false;
}

static bool corb_cmd(uint32_t v, uint32_t* resp) {
    int cad = (int)(v >> 28);
    uint16_t wp = r16(0x48);
    if (wp == 0xFFFF) return false;                   // controller gone (D3)
    // Skip anything still in the RIRB (a late answer to an earlier verb),
    // so this verb doesn't take it for its own and every later one shift.
    rirb_rp = r16(0x58) & 0xFF;
    wp = (wp + 1) & 0xFF;
    corb[wp] = v;
    flush_lines(&corb[wp], 4);
    w16(0x48, wp);
    for (int i = 0; i < 300000; i++) {                // ~300 ms (Linux waits up to 1 s)
        uint16_t rwp = r16(0x58) & 0xFF;
        while (rirb_rp != rwp) {
            rirb_rp = (rirb_rp + 1) & 0xFF;
            // The controller may not snoop: read the entry from RAM, not the cache.
            flush_lines(&rirb[rirb_rp], 8);
            volatile uint32_t* e = (volatile uint32_t*)&rirb[rirb_rp];
            uint32_t res = e[0], ex = e[1];
            if (ex & 0x10) continue;                  // unsolicited response
            if ((int)(ex & 0xF) != cad) continue;     // another codec's
            if (resp) *resp = res;
            w8(0x5D, 0x05);                           // clear RIRB status
            return true;
        }
        io_delay(1);
    }
    return false;
}

// Send one verb and wait for its response. Returns false on timeout.
static bool hda_cmd(uint32_t v, uint32_t* resp) {
    int cad = (int)(v >> 28);
    if (hda_dead & (1 << cad)) return false;
    if (hda_pio) {
        if (pio_cmd(v, resp)) return true;
        printf("HDA: codec %d doesn't answer (verb %08x)\n", cad, v);
        hda_dead |= 1 << cad;
        return false;
    }
    if (corb_cmd(v, resp)) return true;
    // No answer through the rings: try the Immediate Command registers,
    // which need the rings stopped.
    w8(0x4C, 0); w8(0x5C, 0);
    for (int i = 0; i < 1000 && ((r8(0x4C) & 2) || (r8(0x5C) & 2)); i++) io_delay(1);
    if (pio_cmd(v, resp)) {
        printf("HDA: CORB/RIRB timed out (verb %08x); using immediate commands\n", v);
        hda_pio = true;
        return true;
    }
    printf("HDA: codec %d doesn't answer (verb %08x)\n", cad, v);
    hda_dead |= 1 << cad;
    corb_start();                                     // the rings again, for the others
    return false;
}
static uint32_t verb(int cad, int nid, uint32_t v, uint32_t payload) {   // 12-bit verb, 8-bit payload
    uint32_t r = 0;
    hda_cmd((uint32_t)cad << 28 | (uint32_t)nid << 20 | v << 8 | payload, &r);
    return r;
}
static uint32_t verb4(int cad, int nid, uint32_t v, uint32_t payload) {  // 4-bit verb, 16-bit payload
    uint32_t r = 0;
    hda_cmd((uint32_t)cad << 28 | (uint32_t)nid << 20 | v << 16 | payload, &r);
    return r;
}
static uint32_t param(int cad, int nid, int p) { return verb(cad, nid, 0xF00, p); }

struct Widget { bool valid; uint8_t type; uint8_t nconn; uint8_t conn[32]; uint32_t caps; };
static Widget widgets[128];
static uint8_t afg_of[16];                            // each codec's audio function group

// Amp capabilities: a widget without "amp param override" (caps bit 3) has
// its function group's (as Linux's query_amp_caps). Reading the widget's own
// gives 0 there, and a "0 dB" gain of 0 is the amp's minimum: near silence.
static uint32_t amp_caps(int cad, int nid, uint32_t wcaps, bool out) {
    int from = (wcaps & (1 << 3)) ? nid : afg_of[cad & 15];
    return param(cad, from, out ? 0x12 : 0x0D);
}
static void unmute_out(int cad, int nid) {
    uint32_t caps = amp_caps(cad, nid, widgets[nid].caps, true);
    uint32_t gain = caps & 0x7F;                      // offset = 0 dB
    verb4(cad, nid, 0x3, 0xB000 | gain);              // output, L+R
}
static void unmute_in(int cad, int nid, int index) {
    uint32_t caps = amp_caps(cad, nid, widgets[nid].caps, false);
    uint32_t gain = caps & 0x7F;
    verb4(cad, nid, 0x3, 0x7000 | (index << 8) | gain);
}
static void mute_in(int cad, int nid, int index) {
    verb4(cad, nid, 0x3, 0x7080 | (index << 8));      // input, L+R, mute
}

// Power a node to D0 and wait until it is there (Linux: hda_sync_power_state).
static void power_d0(int cad, int nid) {
    verb(cad, nid, 0x705, 0);
    for (int i = 0; i < 500; i++) {                   // up to ~500 ms
        uint32_t s = verb(cad, nid, 0xF05, 0);
        if (s == 0 || (s & 0x100) || ((s >> 4) & 0xF) == 0) break;   // D0, error, or no answer
        io_delay(1000);
    }
}

// Connection list, short or long form, with ranges expanded (as Linux's
// snd_hdac_get_connections); the select index counts the expanded entries.
static void read_conns(int cad, int n, Widget& w) {
    w.nconn = 0;
    if (!(w.caps & (1 << 8))) return;
    uint32_t cl = param(cad, n, 0x0E);
    int len = cl & 0x7F;
    bool lng = cl & 0x80;
    int shift = lng ? 16 : 8, per = lng ? 2 : 4;
    uint32_t mask = (1u << (shift - 1)) - 1;
    uint32_t e = 0, prev = 0;
    int nulls = 0;
    for (int i = 0; i < len; i++) {
        if (i % per == 0) e = verb(cad, n, 0xF02, i);
        bool range = (e >> (shift - 1)) & 1;
        uint32_t val = e & mask;
        e >>= shift;
        if (val == 0 && nulls++) return;              // bogus list
        if (range && prev && prev < val) {
            for (uint32_t k = prev + 1; k <= val && w.nconn < 32; k++) w.conn[w.nconn++] = (uint8_t)(k < 128 ? k : 0);
        } else if (!range && w.nconn < 32) w.conn[w.nconn++] = (uint8_t)(val < 128 ? val : 0);
        prev = val;
    }
}

// Depth-first search from a pin to a DAC; on success configures the path.
// Analog paths skip digital (S/PDIF) converters.
static bool route_digital;
static int route_to_dac(int cad, int nid, int depth) {
    if (depth > 6 || nid <= 0 || nid >= 128) return -1;
    Widget& w = widgets[nid];
    if (!w.valid) return -1;
    if (w.type == 0) {                                // audio output (DAC)
        if (!route_digital && (w.caps & (1 << 9))) return -1;
        return nid;
    }
    if (w.type == 1 || (w.type == 4 && depth > 0)) return -1;   // an ADC or another pin: dead end
    for (int i = 0; i < w.nconn; i++) {
        int dac = route_to_dac(cad, w.conn[i], depth + 1);
        if (dac < 0) continue;
        if (w.type != 2 && w.nconn > 1)
            verb(cad, nid, 0x701, i);                 // connection select (mixers sum instead)
        if (w.caps & (1 << 1)) {
            unmute_in(cad, nid, i);
            // A mixer's other inputs (the loopback mixer: mic, line in, beep)
            // muted, as Linux's generic parser leaves them.
            if (w.type == 2)
                for (int k = 0; k < w.nconn; k++) {
                    int c = w.conn[k];
                    if (k != i && c > 0 && c < 128 && widgets[c].type != 0) mute_in(cad, nid, k);
                }
        }
        if (w.caps & (1 << 2)) unmute_out(cad, nid);
        verb(cad, nid, 0x705, 0);                     // power D0
        return dac;
    }
    return -1;
}


// ---- HDMI / DisplayPort output (the graphics card's or chipset's codec)
// A pin with a device list (DP 1.2 capable codecs; Intel's from Haswell on,
// where entry n is display pipe n) reports presence and the ELD of the
// entry selected; Linux: snd_hda_set_dev_select.
static int pin_devices(int cad, int pin) {
    if (!(param(cad, pin, 0x09) & (1 << 9))) return 1;        // not digital
    return (int)(param(cad, pin, 0x15) & 0x3F) + 1;           // AC_PAR_DEVLIST_LEN, 0-based
}
static void pin_dev_select(int cad, int pin, int dev) {
    if (pin_devices(cad, pin) > 1) verb(cad, pin, 0x735, (uint32_t)dev);
}
// A digital pin carries sound only when a monitor is attached (presence
// detect), its converter is switched to digital, and the monitor is told
// what's coming in an audio InfoFrame. As Linux's generic HDMI codec code.
static bool hdmi_present(int cad, int pin, uint32_t pcaps) {
    if (!(pcaps & (1 << 2))) return true;                     // can't tell: assume so
    if (pcaps & (1 << 1)) { verb(cad, pin, 0x709, 0); io_delay(2000); }   // pin sense trigger
    return verb(cad, pin, 0xF09, 0) & (1u << 31);
}
// The monitor's ELD (from its EDID): connection type and name, for the boot
// messages. Returns 1 for DisplayPort, 0 for HDMI, -1 if it can't be read.
static int hdmi_eld(int cad, int pin, char* name, int cap) {
    name[0] = 0;
    int size = (int)(verb(cad, pin, 0xF2E, 0x08) & 0xFF);     // ELD buffer size
    if (size < 20) return -1;
    uint8_t eld[96];
    if (size > (int)sizeof eld) size = sizeof eld;
    for (int i = 0; i < size; i++) {
        uint32_t r = verb(cad, pin, 0xF2F, i);
        if (!(r & (1u << 31))) return -1;                     // not valid (yet)
        eld[i] = r & 0xFF;
    }
    int mnl = eld[4] & 0x1F;                                  // monitor name length
    int n = 0;
    for (int i = 0; i < mnl && 20 + i < size && n < cap - 1; i++)
        if (eld[20 + i] >= 32 && eld[20 + i] < 127) name[n++] = (char)eld[20 + i];
    name[n] = 0;
    return (eld[5] >> 2) & 3;                                 // conn_type: 0 HDMI, 1 DP
}
// Audio InfoFrame (2-channel PCM, "refer to stream header") through the
// pin's data island packet buffer 0.
static void hdmi_infoframe(int cad, int pin, bool dp) {
    uint8_t f[9];
    int n;
    if (dp) {
        const uint8_t d[8] = {0x84, 0x1B, 0x11 << 2, 0x01, 0, 0, 0, 0};   // type, len, ver, CC = 2ch
        memcpy(f, d, 8); n = 8;
    } else {
        const uint8_t h[9] = {0x84, 0x01, 0x0A, 0, 0x01, 0, 0, 0, 0};     // type, ver, len, sum, CC = 2ch
        memcpy(f, h, 9); n = 9;
        uint8_t sum = 0;
        for (int i = 0; i < n; i++) sum += f[i];
        f[3] = (uint8_t)(0x100 - sum);                        // all bytes sum to 0
    }
    verb(cad, pin, 0x730, 0);                                 // DIP index: packet 0, byte 0
    verb(cad, pin, 0x732, 0x00);                              // stop sending it
    // Cleared first, then written: the byte index wraps at the packet
    // buffer's own size (Intel's are smaller than 32), so zeros written
    // after the frame would land on it (Linux: hdmi_clear_dip_buffers,
    // "byte index wrapped back").
    verb(cad, pin, 0x730, 0);
    int size = 0;
    for (int i = 0; i < 64; i++) {
        verb(cad, pin, 0x731, 0);
        size++;
        if ((verb(cad, pin, 0xF30, 0) & 0x1F) == 0) break;    // wrapped to byte 0
    }
    verb(cad, pin, 0x730, 0);
    for (int i = 0; i < n; i++) verb(cad, pin, 0x731, f[i]);
    verb(cad, pin, 0x730, 0);
    verb(cad, pin, 0x732, 0xC0);                              // send it, best effort
    uint8_t back[9];
    for (int i = 0; i < n; i++) back[i] = (uint8_t)verb(cad, pin, 0xF31, 0);   // read it back
    verb(cad, pin, 0x730, 0);
    printf("HDA:   audio InfoFrame: buffer %d bytes (DIP size %u), reads back %02x %02x %02x %02x %02x\n", size,
           verb(cad, pin, 0xF2E, 0) & 0xFF, back[0], back[1], back[2], back[3], back[4]);
}
// ---- Microphone: a pin that takes input, and an ADC that reaches it.
static int16_t cap_ring[RING_FRAMES * 2] __attribute__((aligned(4096)));
static HdaBDL cap_bdl[RING_BUFS] __attribute__((aligned(128)));
static bool cap_on;               // input stream running
static int cap_cad = -1, cap_adc, cap_pin;
static uint32_t cap_pin_caps;     // its widget caps
static uint32_t cap_read;
static PciDevice cap_dev;         // the controller it's on (VMMIC)

// Every input this controller has (mic jacks, internal mics, line in), each
// with an ADC that reaches it and the path between them, found while the
// codecs are scanned. One records at a time; VMMIC switches, and left on
// auto the one with something plugged in is taken (checked again every
// half second). The paths are kept (widgets[] only holds the last codec).
struct PathStep { uint8_t nid, idx, type, nconn; uint32_t caps; };
struct HdaIn {
    uint8_t cad, pin, adc, nsteps;
    PathStep steps[8];
    uint32_t pcaps, wcaps, cfg;   // pin caps, widget caps, configuration default
    bool relax;                   // marked "not connected" (a headset jack's mic?)
};
#define MAX_INS 8
#define MIC_LIST (MAX_INS + 1)          // VMMIC's list: the inputs and a USB mic
static HdaIn ins[MAX_INS];
static int nins;
static int cap_in = -1;           // ins[] index recording
static int hda_choice = -1;       // VMMIC's: an ins[] index, -1 auto
static const uint8_t cap_tag = 2; // the input stream's tag
static const uint16_t cap_fmt = 0x0011;

// Depth-first from an ADC to pin `target`: the path, without touching it.
static bool find_path(int nid, int target, int depth, HdaIn& in) {
    if (nid == target) return true;
    if (depth > 6 || nid <= 0 || nid >= 128) return false;
    Widget& w = widgets[nid];
    if (!w.valid || w.type == 0 || w.type == 4) return false;   // a DAC or another pin: dead end
    for (int i = 0; i < w.nconn; i++) {
        if (!find_path(w.conn[i], target, depth + 1, in)) continue;
        if (in.nsteps < 8) in.steps[in.nsteps++] = PathStep{(uint8_t)nid, (uint8_t)i, w.type, w.nconn, w.caps};
        return true;
    }
    return false;
}

static bool pin_plugged(const HdaIn& in) {             // presence detect says something's in it
    return (in.pcaps & (1 << 2)) && (verb(in.cad, in.pin, 0xF09, 0) & (1u << 31));
}
// Which to take on auto: something plugged in first (a mic jack before line
// in), then a jack that can't tell, the internal mic, and last the empty
// jacks.
static int in_score(const HdaIn& in) {
    int dev = (in.cfg >> 20) & 0xF;
    bool sense = in.pcaps & (1 << 2);
    int kind = in.relax ? 1 : dev == 0xA && (in.cfg >> 30) == 2 ? 2 : dev == 0xA ? 3 : 1;   // 3 jack, 2 internal, 1 line in
    if (sense && kind != 2) return pin_plugged(in) ? 20 + kind : kind;
    return 5 + kind;
}
static int in_best() {
    int best = -1, bs = -1;
    for (int i = 0; i < nins; i++) {
        int s = in_score(ins[i]);
        if (s > bs) { bs = s; best = i; }
    }
    return best;
}
// "mic jack, rear pink", "line in, front blue", "internal mic"
static void in_name(const HdaIn& in, char* o, int cap) {
    static const char* const colors[16] = {"", "black", "gray", "blue", "green", "red", "orange", "yellow",
                                           "purple", "pink", "", "", "", "", "white", ""};
    static const char* const places[8] = {"", "rear", "front", "left", "right", "top", "bottom", ""};
    int dev = (in.cfg >> 20) & 0xF, loc = (in.cfg >> 24) & 0x3F, color = (in.cfg >> 12) & 0xF;
    if (in.relax) { snprintf(o, cap, "headset mic? (pin %d)", in.pin); return; }
    if (dev == 0xA && (in.cfg >> 30) == 2) { snprintf(o, cap, "internal mic"); return; }
    const char* what = dev == 0x8 ? "line in" : dev == 0xA ? "mic jack" : "input";
    const char* place = (loc >> 4) == 0 ? places[loc & 7] : "";
    snprintf(o, cap, "%s%s%s%s%s", what, place[0] || colors[color][0] ? ", " : "", place,
             place[0] && colors[color][0] ? " " : "", colors[color]);
}

static void amp_in(int cad, int nid, uint32_t wcaps, int index, bool mute) {
    uint32_t gain = amp_caps(cad, nid, wcaps, false) & 0x7F;
    verb4(cad, nid, 0x3, 0x7000 | (mute ? 0x80 : 0) | (index << 8) | (mute ? 0 : gain));
}
// Record from ins[i]: the path from its ADC set, the other inputs' mixer
// entries on the way muted, the pin enabled with its mic bias and boost,
// and the ADC on the input stream (the old one off it).
static void in_apply(int i) {
    HdaIn& in = ins[i];
    for (int j = 0; j < nins; j++) {                   // a capture mixer sums: the others' entries muted
        if (j == i) continue;
        for (int a = 0; a < ins[j].nsteps; a++) {
            const PathStep& o = ins[j].steps[a];
            if (o.type != 2 || !(o.caps & (1 << 1)) || ins[j].cad != in.cad) continue;
            bool mine = false;
            for (int b = 0; b < in.nsteps; b++) if (in.steps[b].nid == o.nid && in.steps[b].idx == o.idx) mine = true;
            if (!mine) amp_in(in.cad, o.nid, o.caps, o.idx, true);
        }
    }
    for (int b = 0; b < in.nsteps; b++) {
        const PathStep& s = in.steps[b];
        if (s.type != 2 && s.nconn > 1) verb(in.cad, s.nid, 0x701, s.idx);   // connection select
        if (s.caps & (1 << 1)) {
            amp_in(in.cad, s.nid, s.caps, s.idx, false);
            if (s.idx && s.type != 2) amp_in(in.cad, s.nid, s.caps, 0, false);   // a selector's one amp
        }
        if (s.caps & (1 << 2)) {
            uint32_t gain = amp_caps(in.cad, s.nid, s.caps, true) & 0x7F;
            verb4(in.cad, s.nid, 0x3, 0xB000 | gain);
        }
        verb(in.cad, s.nid, 0x705, 0);
    }
    int vref = (in.pcaps >> 8) & 0xFF;                 // 80% (bit 2), else 50% (bit 0)
    verb(in.cad, in.pin, 0x707, 0x20 | ((vref & 0x04) ? 0x04 : (vref & 0x01) ? 0x01 : 0));
    verb(in.cad, in.pin, 0x705, 0);
    if (in.wcaps & (1 << 1)) {                         // mic boost, about +20 dB
        uint32_t c = amp_caps(in.cad, in.pin, in.wcaps, false);
        int off = c & 0x7F, steps = (c >> 8) & 0x7F, q = ((c >> 16) & 0x7F) + 1;
        int g = off + 80 / q;
        if (g > steps) g = steps;
        verb4(in.cad, in.pin, 0x3, 0x7000 | g);
    }
    if (cap_in >= 0 && (ins[cap_in].cad != in.cad || ins[cap_in].adc != in.adc))
        verb(ins[cap_in].cad, ins[cap_in].adc, 0x706, 0);   // the old ADC off the stream
    verb4(in.cad, in.adc, 0x2, cap_fmt);
    verb(in.cad, in.adc, 0x706, cap_tag << 4);
    verb(in.cad, in.adc, 0x705, 0);
    cap_in = i;
    cap_cad = in.cad; cap_adc = in.adc; cap_pin = in.pin; cap_pin_caps = in.wcaps;
    cap_read = 0xFFFFFFFF;
}

// Pin n, if it takes input: an entry in ins[] for each... the first ADC
// that reaches it. relax: the codec configures it as "not connected"
// (laptop headset jacks often are: Linux fixes that per model); taken if
// it has a mic bias (VREF) and isn't an output, and is plugged in or the
// codec has no other input.
static void consider_mic(int cad, int n, uint32_t pcaps, int start, int count, bool relax = false) {
    if (!(pcaps & (1 << 5))) return;                  // not input capable
    if (pcaps & ((1 << 7) | (1u << 24))) return;      // HDMI / DisplayPort
    uint32_t cfg = verb(cad, n, 0xF1C, 0);
    int conn = cfg >> 30, dev = (cfg >> 20) & 0xF;
    if (relax) {
        if (conn != 1 || !((pcaps >> 8) & 0xFF)) return;   // configured (seen already), or no mic bias
    } else if (conn == 1) return;                     // nothing connected
    else if (dev != 0xA && dev != 0x8) return;        // not a mic or line in
    if (nins >= MAX_INS) return;
    HdaIn& in = ins[nins];
    in = HdaIn{};
    in.cad = (uint8_t)cad; in.pin = (uint8_t)n; in.pcaps = pcaps; in.wcaps = widgets[n].caps; in.cfg = cfg; in.relax = relax;
    if (relax) {
        bool others = false;
        for (int j = 0; j < nins; j++) if (ins[j].cad == cad && !ins[j].relax) others = true;
        if (others && !pin_plugged(in)) return;
    }
    for (int a = start; a < start + count && a < 128; a++) {
        if (widgets[a].type != 1) continue;           // audio input (ADC)
        in.nsteps = 0;
        if (!find_path(a, n, 0, in)) continue;
        in.adc = (uint8_t)a;
        nins++;
        return;
    }
}

// What hda_setup_codec does with each audio function group it finds.
enum HdaMode { HDA_ANALOG, HDA_DIGITAL, HDA_LIST };
static HdaMode hda_mode;
static int want_cad, want_pin, want_dev;        // HDA_DIGITAL: the pin (and its device entry) to play through
// HDA_LIST results: whether there's an analog output, and every HDMI/DP pin.
// sure: 2 the monitor's ELD is valid, 1 the pin senses a monitor, 0 neither.
struct HdaPin { uint8_t cad, nid, dev, sure; bool dp, present; char name[32]; };
static HdaPin list_pins[16];
static int list_npins;
static bool list_analog;

static bool is_digital_out(uint32_t pcaps) { return (pcaps & (1 << 4)) && (pcaps & ((1 << 7) | (1u << 24))); }
// relax 0: a connected line out / speaker / headphone (by the BIOS's pin
// configuration). 1: the same, even if marked "not connected". 2: any
// analog output pin. The later ones only if a codec has none of the first:
// some boards leave the configuration blank.
static bool is_analog_out(int cad, int n, uint32_t pcaps, int relax = 0) {
    if (!(pcaps & (1 << 4)) || (pcaps & ((1 << 7) | (1u << 24)))) return false;
    if (relax >= 2) return true;
    uint32_t cfg = verb(cad, n, 0xF1C, 0);
    int conn = cfg >> 30, dev = (cfg >> 20) & 0xF;
    return (relax || conn != 1) && (dev == 0x0 || dev == 0x1 || dev == 0x2);   // line out, speaker, HP
}

// Digital pin n: route it from a converter, switch the converter to digital
// and tell the monitor (if any) what's coming. Played through whether or not
// a monitor answers: some only show up once there's a signal.
// The codec's other HDMI/DP pins (and our pin's other device entries):
// unmuted, as Linux's hdmi_init_pin does for every pin, and none left
// selecting our converter (Linux: intel_not_share_assigned_cvt). On Intel's
// codecs the pins share one connection list, so after a reset every pin
// selects the first converter; a muted pin on the converter we play through
// silences it ("muting one pin may make other pins have no sound output").
static void quirk_codec(int cad, int nid);
static void hdmi_free_converter(int cad, int pin, int cvt) {
    for (int k = 1; k < 128; k++) {
        Widget& o = widgets[k];
        if (!o.valid || o.type != 4 || !(o.caps & (1 << 9))) continue;   // digital pins
        if (k != pin && (o.caps & (1 << 2))) unmute_out(cad, k);
        if (o.nconn < 2) continue;
        int ndev = pin_devices(cad, k);
        for (int dv = 0; dv < ndev && dv < 4; dv++) {
            if (k == pin && dv == want_dev) continue;
            pin_dev_select(cad, k, dv);
            uint32_t sel = verb(cad, k, 0xF01, 0) & 0xFF;
            if (sel >= o.nconn || o.conn[sel] != cvt) continue;
            for (int c = 0; c < o.nconn; c++)
                if (o.conn[c] != cvt) {
                    verb(cad, k, 0x701, (uint32_t)c);
                    printf("HDA:   pin %d entry %d: off converter %d (to %d), it plays through pin %d\n", k, dv, cvt,
                           o.conn[c], pin);
                    break;
                }
        }
        if (k != pin && ndev > 1) pin_dev_select(cad, k, 0);
    }
}

static bool hdmi_config_pin(int cad, int n, uint8_t stream_tag, uint16_t fmt) {
    Widget& w = widgets[n];
    uint32_t pcaps = param(cad, n, 0x0C);
    char name[32];
    pin_dev_select(cad, n, want_dev);
    int type = hdmi_eld(cad, n, name, sizeof name);
    bool dp = type == 1 || (type < 0 && !(pcaps & (1 << 7)));
    verb(cad, n, 0x705, 0);                               // pin to D0
    quirk_codec(cad, n);                                  // a digital pin powered on
    route_digital = true;
    int cvt = route_to_dac(cad, n, 0);
    if (cvt < 0) { printf("HDA: codec %d pin %d: no converter reaches it\n", cad, n); return false; }
    verb4(cad, cvt, 0x2, fmt);                            // converter format
    verb(cad, cvt, 0x72D, 1);                             // 2 channels
    verb(cad, cvt, 0x706, stream_tag << 4);               // stream tag, channel 0
    // digital converter on, with Linux's default IEC958 channel status
    // (convert_from_spdif_status): consumer, L, copy allowed, PCM coder
    verb(cad, cvt, 0x70E, 0x02);                          // category code: PCM coder
    verb(cad, cvt, 0x70D, 0x91);                          // DIGEN | COPY | L
    verb(cad, cvt, 0x705, 0);
    unmute_out(cad, cvt);
    // AMD's codecs have verbs of their own for the slots and the InfoFrame
    // (a driver module's quirk sends them); Linux sends them none of these.
    bool amd = (param(cad, 0, 0x00) >> 16) == 0x1002;
    if (!amd) {
        verb(cad, n, 0x734, 0x00);                        // channel 0 -> slot 0
        verb(cad, n, 0x734, 0x11);                        // channel 1 -> slot 1
    }
    if (w.caps & (1 << 2)) unmute_out(cad, n);
    hdmi_free_converter(cad, n, cvt);
    pin_dev_select(cad, n, want_dev);
    verb(cad, n, 0x707, 0x40);                            // pin out enable
    if (!amd) hdmi_infoframe(cad, n, dp);
    printf("HDA: codec %d pin %d -> converter %d (%s%s%s%s)\n", cad, n, cvt, dp ? "DisplayPort" : "HDMI",
           name[0] ? ", \"" : "", name, name[0] ? "\"" : "");
    // What the codec holds now (for a silent HDMI/DP output)
    uint32_t sense = verb(cad, n, 0xF09, 0);
    printf("HDA:   pin %d: entry %u of %d, sense %08x (%s%s), ctl %02x, conn sel %u, power %02x\n", n,
           pin_devices(cad, n) > 1 ? verb(cad, n, 0xF35, 0) & 0x3F : 0, pin_devices(cad, n), sense,
           sense & (1u << 31) ? "present" : "not present", sense & (1u << 30) ? ", ELD valid" : "",
           verb(cad, n, 0xF07, 0) & 0xFF, verb(cad, n, 0xF01, 0) & 0xFF, verb(cad, n, 0xF05, 0) & 0xFF);
    printf("HDA:   converter %d: format %04x, stream %02x, digital %04x, channels %u, power %02x\n", cvt,
           verb4(cad, cvt, 0xA, 0) & 0xFFFF, verb(cad, cvt, 0xF06, 0) & 0xFF, verb(cad, cvt, 0xF0D, 0) & 0xFFFF,
           (verb(cad, cvt, 0xF2D, 0) & 0xF) + 1, verb(cad, cvt, 0xF05, 0) & 0xFF);
    return true;
}

static const char* boot_cmdline;                      // sb= when the Sound Blaster restarts, hda_gpio=

// Chip quirks beyond the HD Audio spec come from driver modules
// (vmd_kapi.hda_quirk: HSWHDMI's for Haswell's HDMI audio), not from here.
static const vmd_hda_quirk* quirks[8];
static int quirk_cad;
static uint32_t quirk_verb(int nid, uint32_t v, uint32_t payload) { return verb(quirk_cad, nid, v, payload & 0xFF); }
extern "C" int audio_hda_quirk(const vmd_hda_quirk* q) {
    for (auto& e : quirks) if (!e || e == q) { e = q; return 0; }
    return 1;
}
static void quirk_codec(int cad, int nid) {
    uint32_t id = param(cad, 0, 0x00);
    quirk_cad = cad;
    for (auto e : quirks) if (e && e->codec) e->codec(id, nid, quirk_verb);
}

// Laptop amplifiers on the codec's GPIO pins. IDT / SigmaTel codecs (Dell
// Latitudes, HPs) switch the speaker and headphone amp with GPIO0, and
// stay silent with it low, whatever the pins and EAPD say: Linux sets it
// high for them ("GPIO0 = EAPD"). hda_gpio=N (hex: the GPIOs to drive
// high) does it on any codec, hda_gpio=0 on none.
static void hda_gpio(int cad, int fg) {
    uint32_t id = param(cad, 0, 0x00), n = param(cad, fg, 0x11) & 0xFF;
    int want = -1;
    for (const char* p = boot_cmdline; p && *p; p++) {
        if (strncmp(p, "hda_gpio=", 9) != 0 || (p != boot_cmdline && p[-1] != ' ')) continue;
        want = 0;
        for (const char* q = p + 9; *q && *q != ' '; q++) {
            char c = (char)(*q | 32);
            int x = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (x < 0) break;
            want = want * 16 + x;
        }
        break;
    }
    uint16_t vendor = (uint16_t)(id >> 16);
    if (want < 0) want = vendor == 0x111D || vendor == 0x8384 ? 1 : 0;   // IDT, SigmaTel
    uint32_t bits = n ? (uint32_t)want & ((1u << (n > 8 ? 8 : n)) - 1) : 0;
    printf("HDA: codec %d: %04x:%04x, %u GPIO%s%s", cad, vendor, id & 0xFFFF, n, n == 1 ? "" : "s", bits ? "" : "\n");
    if (!bits) return;
    verb(cad, fg, 0x716, (verb(cad, fg, 0xF16, 0) & 0xFF) | bits);     // enable
    verb(cad, fg, 0x717, (verb(cad, fg, 0xF17, 0) & 0xFF) | bits);     // output
    verb(cad, fg, 0x715, (verb(cad, fg, 0xF15, 0) & 0xFF) | bits);     // high
    printf(", %02x driven high (amplifier on)\n", bits);
}

// Auto-mute, as Linux's (snd_hda_gen "Auto-Mute Mode"): every analog
// output plays at once, and many laptops (Lenovos) don't silence their
// speakers themselves when headphones go in; others (Dells) do it in the
// codec. So: while a headphone jack says something is plugged in (presence
// detect), the speaker pins' outputs are off; back on when it comes out.
// Looked at every 500 ms from the sound path, as the mic jacks are
// (mic_src). automute=off: never.
struct AmPin { uint8_t cad, nid, ctl, trig; };
static AmPin am_spk[8], am_hp[8];
static int am_nspk, am_nhp;
static int am_state = -1;                             // -1 not yet looked, 0 out, 1 in
static uint32_t am_checked;
static bool am_off;
extern "C" volatile uint32_t ticks;                   // milliseconds (cpu.c)
static void am_add(AmPin* list, int& n, int cad, int nid, int ctl, uint32_t pcaps) {
    if (n >= 8) return;
    list[n].cad = (uint8_t)cad; list[n].nid = (uint8_t)nid; list[n].ctl = (uint8_t)ctl;
    list[n].trig = (pcaps >> 1) & 1;                  // presence detect wants a trigger first
    n++;
}
static void am_poll() {
    if (am_off || driver != AUDIO_HDA || hda_mode != HDA_ANALOG || !am_nspk || !am_nhp) return;
    if (am_state >= 0 && ticks - am_checked < 500) return;
    am_checked = ticks;
    int in = 0;
    for (int i = 0; i < am_nhp; i++) {
        if (am_hp[i].trig) verb(am_hp[i].cad, am_hp[i].nid, 0x709, 0);
        if (verb(am_hp[i].cad, am_hp[i].nid, 0xF09, 0) & (1u << 31)) in = 1;
    }
    if (in == am_state) return;
    am_state = in;
    for (int i = 0; i < am_nspk; i++) verb(am_spk[i].cad, am_spk[i].nid, 0x707, in ? 0 : am_spk[i].ctl);
    printf("HDA: headphones %s: speakers %s\n", in ? "plugged in" : "out", in ? "off" : "on");
}

static bool hda_setup_codec(int cad, uint8_t stream_tag, uint16_t fmt) {
    uint32_t sub = param(cad, 0, 0x04);
    int fg_start = (sub >> 16) & 0xFF, fg_count = sub & 0xFF;
    bool any = false;
    for (int fg = fg_start; fg < fg_start + fg_count && fg < 128; fg++) {
        if ((param(cad, fg, 0x05) & 0xFF) != 0x01) continue;  // audio function group only
        afg_of[cad & 15] = (uint8_t)fg;
        quirk_codec(cad, 0);
        power_d0(cad, fg);                                     // power up the group, and wait for it
        if (hda_mode == HDA_ANALOG) hda_gpio(cad, fg);
        uint32_t ws = param(cad, fg, 0x04);
        int start = (ws >> 16) & 0xFF, count = ws & 0xFF;
        route_digital = hda_mode == HDA_DIGITAL;

        // Read every widget's type and connection list (nothing left over
        // from another codec: a stale entry would pass for a DAC).
        memset(widgets, 0, sizeof widgets);
        for (int n = start; n < start + count && n < 128; n++) {
            Widget& w = widgets[n];
            w.caps = param(cad, n, 0x09);
            w.type = (w.caps >> 20) & 0xF;
            w.valid = true;
            read_conns(cad, n, w);
        }

        // IDT / SigmaTel (Linux: patch_sigmatel): ports the firmware left
        // powered down (power map, a bit each: 1 = down) and the amps,
        // which on the 92HD8x/9x follow the widgets' power states only
        // when told to; the volume knob to "direct", leaving the amps alone.
        uint32_t cid = param(cad, 0, 0x00);
        if (hda_mode == HDA_ANALOG && (cid >> 16) == 0x111D) {
            verb(cad, fg, 0x7EC, 0);                               // every port powered
            if ((cid & 0xFF00) == 0x7600) verb(cad, fg, 0x788, 1 << 2);   // power state controls amps
        }
        if (hda_mode == HDA_ANALOG && ((cid >> 16) == 0x111D || (cid >> 16) == 0x8384))
            for (int n = start; n < start + count && n < 128; n++)
                if (widgets[n].type == 6) verb(cad, n, 0x70F, 0xFF);   // volume knob: direct, full

        if (hda_mode == HDA_DIGITAL) {                        // one HDMI / DisplayPort pin
            if (cad == want_cad && want_pin >= start && want_pin < start + count && widgets[want_pin].type == 4)
                return hdmi_config_pin(cad, want_pin, stream_tag, fmt);
            continue;
        }

        // Every pin's capabilities; HDMI pins listed, microphones weighed,
        // and EAPD (the external amplifier) on wherever there is one: on
        // Conexant and some Realtek codecs it sits on a pin other than the
        // one played through (Linux: cx_auto_turn_eapd, alc_auto_setup_eapd).
        static uint32_t pin_caps[128];
        for (int n = start; n < start + count && n < 128; n++) {
            if (widgets[n].type != 4) continue;                      // pin complex
            uint32_t pcaps = pin_caps[n] = param(cad, n, 0x0C);
            if (hda_mode == HDA_LIST) {                              // just note what's there
                if (!is_analog_out(cad, n, pcaps) && is_digital_out(pcaps) && (verb(cad, n, 0xF1C, 0) >> 30) != 1 &&
                    list_npins < (int)(sizeof list_pins / sizeof list_pins[0])) {
                    HdaPin& p = list_pins[list_npins++];
                    p.cad = (uint8_t)cad; p.nid = (uint8_t)n; p.dev = 0;
                    int ndev = pin_devices(cad, n), type = -1;
                    p.present = false; p.name[0] = 0;
                    // The entry to play through: the one with a valid ELD (the
                    // pipe whose audio the graphics side turned on); presence
                    // alone is the port's hot-plug line, the same on every entry.
                    int best = -1;
                    for (int dv = 0; dv < ndev && dv < 4; dv++) {
                        pin_dev_select(cad, n, dv);
                        char nm[32];
                        bool pr = hdmi_present(cad, n, pcaps);
                        int t = hdmi_eld(cad, n, nm, sizeof nm);
                        int score = t >= 0 || nm[0] ? 2 : pr ? 1 : 0;
                        if (ndev > 1) printf("HDA: codec %d pin %d entry %d: %s%s%s\n", cad, n, dv,
                                             t >= 0 ? "ELD valid" : pr ? "monitor present, no ELD" : "nothing",
                                             nm[0] ? ", " : "", nm);
                        if (score > best) {
                            best = score;
                            p.dev = (uint8_t)dv; p.present = pr; type = t;
                            memcpy(p.name, nm, sizeof p.name);
                        }
                    }
                    if (ndev > 1) pin_dev_select(cad, n, p.dev);
                    p.sure = (uint8_t)(best == 2 ? 2 : best == 1 && (pcaps & (1 << 2)) ? 1 : 0);
                    p.dp = type == 1 || (type < 0 && !(pcaps & (1 << 7)));
                }
                continue;
            }
            if (debug_level >= 1 && hda_mode == HDA_ANALOG)            // for finding a missing mic or output
                printf("HDA:   pin %d config %08x caps %08x sense %x\n", n, verb(cad, n, 0xF1C, 0), pcaps,
                       (pcaps & (1 << 2)) ? verb(cad, n, 0xF09, 0) >> 31 : 0);
            if ((pcaps & (1 << 16)) && !is_digital_out(pcaps))
                verb(cad, n, 0x70C, (verb(cad, n, 0xF0C, 0) & 0xFF) | 0x02);   // EAPD on
            if (!is_analog_out(cad, n, pcaps)) consider_mic(cad, n, pcaps, start, count);
        }
        if (hda_mode == HDA_ANALOG)                                 // unconfigured ones (headset jacks)
            for (int n = start; n < start + count && n < 128; n++)
                if (widgets[n].type == 4 && !is_analog_out(cad, n, pin_caps[n]))
                    consider_mic(cad, n, pin_caps[n], start, count, true);

        // Route every analog output pin; if the BIOS's pin configuration
        // gives none, take what the pins themselves say they can do.
        bool here = false;
        for (int relax = 0; relax < 3 && !here; relax++) {
            for (int n = start; n < start + count && n < 128; n++) {
                if (widgets[n].type != 4) continue;
                uint32_t pcaps = pin_caps[n];
                if (!is_analog_out(cad, n, pcaps, relax)) continue;
                if (hda_mode == HDA_LIST) { here = true; break; }
                uint32_t cfg = verb(cad, n, 0xF1C, 0);
                int dev = (cfg >> 20) & 0xF;
                int dac = route_to_dac(cad, n, 0);
                if (dac < 0) continue;
                // Headphone amp only where the pin has one (pin caps bit 3).
                int ctl = dev == 0x2 && (pcaps & (1 << 3)) ? 0xC0 : 0x40;
                verb(cad, n, 0x707, ctl);                                // out enable
                if (hda_mode == HDA_ANALOG && !relax) {                  // for auto-mute
                    int conn = cfg >> 30;
                    if (dev == 0x1) am_add(am_spk, am_nspk, cad, n, ctl, pcaps);
                    else if (dev == 0x2 && conn != 2 && (pcaps & (1 << 2)) && !((cfg >> 8) & 1))   // a jack that can tell
                        am_add(am_hp, am_nhp, cad, n, ctl, pcaps);
                }
                if (pcaps & (1 << 16)) verb(cad, n, 0x70C, (verb(cad, n, 0xF0C, 0) & 0xFF) | 0x02);   // EAPD on
                verb4(cad, dac, 0x2, fmt);                               // converter format
                verb(cad, dac, 0x706, stream_tag << 4);                  // stream tag, channel 0
                unmute_out(cad, dac);
                power_d0(cad, dac);
                printf("HDA: codec %d pin %d -> DAC %d (%s%s)\n", cad, n, dac,
                       dev == 0 ? "line out" : dev == 1 ? "speaker" : dev == 2 ? "headphone" : "output",
                       relax ? ", by pin caps" : "");
                if (debug_level >= 1)
                    printf("HDA:   pin power %x ctl %02x EAPD %x amp %04x, DAC power %x amp %04x, conn sel %x, power map %x\n",
                           verb(cad, n, 0xF05, 0), verb(cad, n, 0xF07, 0) & 0xFF, verb(cad, n, 0xF0C, 0) & 0xFF,
                           verb4(cad, n, 0xB, 0xA000) & 0xFFFF, verb(cad, dac, 0xF05, 0), verb4(cad, dac, 0xB, 0xA000) & 0xFFFF,
                           verb(cad, n, 0xF01, 0) & 0xFF, verb(cad, fg, 0xFEC, 0));
                here = true;
            }
        }
        if (here && hda_mode == HDA_LIST) list_analog = true;
        any |= here;
    }
    return any;
}

// Intel controllers Linux drives as AZX_DRIVER_SKL (Skylake and later):
// clock gating off while the link resets, and the link clock off 6 MHz.
static const uint16_t kIntelSkl[] = {
    0x02c8, 0x06c8, 0x3198, 0x34c8, 0x38c8, 0x3dc8, 0x43c8, 0x490d, 0x4b55, 0x4b58, 0x4d28, 0x4dc8,
    0x4f90, 0x4f91, 0x4f92, 0x51c8, 0x51c9, 0x51ca, 0x51cb, 0x51cc, 0x51cd, 0x51ce, 0x51cf, 0x54c8,
    0x5a98, 0x6e50, 0x7728, 0x7a50, 0x7ad0, 0x7e28, 0x7f50, 0x9d70, 0x9d71, 0x9dc8, 0xa0c8, 0xa170,
    0xa171, 0xa2f0, 0xa348, 0xa3f0, 0xa828, 0xd328, 0xe2f7, 0xe328, 0xe428, 0xf0c8, 0xf1c8,
};
// ... of which these take codec commands only through the Immediate Command
// registers (AZX_DCAPS_PIO_COMMANDS): Lunar Lake, Panther Lake, Wildcat Lake, Nova Lake.
static const uint16_t kIntelPio[] = { 0xa828, 0xe428, 0xe328, 0x4d28, 0xd328, 0x6e50 };
static bool id_in(uint16_t id, const uint16_t* list, int n) {
    for (int i = 0; i < n; i++) if (list[i] == id) return true;
    return false;
}

// Find a PCI capability; 0 if absent.
static int pci_cap(const PciDevice& d, int id) {
    if (!(pci_read(d, 0x04) & (1u << 20))) return 0;      // status: a capability list
    int cap = pci_read(d, 0x34) & 0xFC;
    for (int n = 0; cap >= 0x40 && n < 48; n++) {
        uint32_t h = pci_read(d, cap);
        if ((int)(h & 0xFF) == id) return cap;
        cap = (h >> 8) & 0xFC;
    }
    return 0;
}
static void pci_byte_update(const PciDevice& d, int off, uint8_t mask, uint8_t val) {
    uint32_t v = pci_read(d, off & ~3);
    int sh = (off & 3) * 8;
    v = (v & ~((uint32_t)mask << sh)) | ((uint32_t)(val & mask) << sh);
    pci_write(d, off & ~3, v);
}

// Intel Skylake+: select a link clock other than 6 MHz through the
// multi-link capability (Linux: intel_init_lctl).
static void intel_init_lctl() {
    uint32_t off = r16(0x14);                         // LLCH: first capability
    uint32_t ml = 0;
    for (int n = 0; off && off < 0x3F00 && n < 10; n++) {
        uint32_t h = r32(off);
        if (h == 0xFFFFFFFF) break;
        if (((h >> 16) & 0xFFF) == 0x2) { ml = off; break; }
        off = h & 0xFFFF;
    }
    if (!ml) return;
    uint32_t lcap = ml + 0x40, lctl = ml + 0x44;
    uint32_t v = r32(lctl);
    if (v & 0xF) return;                              // SCF not 6 MHz: leave it
    if (((v >> 16) & 1) != ((v >> 23) & 1)) return;   // SPA and CPA disagree: hands off
    auto set_power = [&](uint32_t st) {
        uint32_t x = (r32(lctl) & ~(1u << 16)) | (st << 16);
        w32(lctl, x);
        for (int i = 0; i < 50; i++) { if (((r32(lctl) >> 23) & 1) == st) return true; io_delay(10); }
        return false;
    };
    bool down = set_power(0);
    io_delay(100);
    if (down) {
        static const int pref[] = {2, 3, 1, 4, 5};    // 24, 48, 12, 96, 192 MHz
        uint32_t c = r32(lcap), scf = 0;
        for (int b : pref) if (c & (1u << b)) { scf = (uint32_t)b; break; }
        w32(lctl, (r32(lctl) & ~0xFu) | scf);
    }
    set_power(1);
    io_delay(100);
}

// Reset controller d and start its command rings. Returns its codecs (a bit
// each), 0 if it won't come up.
static uint16_t hda_open(const PciDevice& d) {
    uint32_t id = pci_read(d, 0x00);
    uint16_t vendor = id & 0xFFFF, device = id >> 16;
    hda_pio = false;
    hda_dead = 0;

    // Into D0 if the firmware left it asleep (its registers read as all
    // ones in D3); some lose their BARs on the way, so put those back.
    if (int pm = pci_cap(d, 0x01)) {
        uint32_t csr = pci_read(d, pm + 4);
        if (csr & 3) {
            uint32_t b0 = pci_read(d, 0x10), b1 = pci_read(d, 0x14), cmd = pci_read(d, 0x04) & 0xFFFF;
            pci_write(d, pm + 4, (csr & ~3u) | (1u << 15));   // D0 (and clear PME status)
            io_delay(10000);
            if (pci_read(d, 0x10) != b0) { pci_write(d, 0x10, b0); pci_write(d, 0x14, b1); }
            pci_write(d, 0x04, (pci_read(d, 0x04) & 0xFFFF0000u) | cmd);
            printf("HDA: %02x:%02x.%x: woken from D%u\n", d.bus, d.dev, d.fn, csr & 3);
        }
    }

    uint32_t bar = pci_read(d, 0x10);
    if (bar & 1) { printf("HDA: %02x:%02x.%x: BAR 0 is I/O, not HD Audio\n", d.bus, d.dev, d.fn); return 0; }
    uint64_t base = bar & 0xFFFFFFF0;
    if ((bar & 0x6) == 0x4) base |= (uint64_t)pci_read(d, 0x14) << 32;
    if (base == 0) { printf("HDA: %02x:%02x.%x: BAR not set\n", d.bus, d.dev, d.fn); return 0; }
    hda = (volatile uint8_t*)map_mmio64(base, 0x4000);
    if (!hda) { printf("HDA: %02x:%02x.%x: can't map its registers\n", d.bus, d.dev, d.fn); return 0; }
    pci_write(d, 0x04, pci_read(d, 0x04) | 0x06);    // memory + bus master
    if (r32(0x08) == 0xFFFFFFFF) { printf("HDA: %02x:%02x.%x: registers don't answer\n", d.bus, d.dev, d.fn); return 0; }
    // Something else in class 04/01 or 04/80 (an Intel DSP in I2S mode):
    // HD Audio is version 1.0.
    if (r8(0x03) != 1 || r8(0x02) != 0) {
        printf("HDA: %02x:%02x.%x: not an HD Audio controller (version %d.%d)\n", d.bus, d.dev, d.fn, r8(0x03), r8(0x02));
        return 0;
    }

    // Snooping, as Linux's azx_init_pci, or the controller can read stale
    // commands and sound from memory (static, or silence).
    bool ati_snoop = vendor == 0x1022 ||
                     (vendor == 0x1002 && (device == 0x437b || device == 0x4383));   // ATI SB450/SB600, AMD
    if (ati_snoop) pci_byte_update(d, 0x42, 0x07, 0x02);
    if (vendor == 0x10DE) {                           // NVIDIA: coherent transactions
        pci_byte_update(d, 0x4E, 0x0F, 0x0F);
        pci_byte_update(d, 0x4D, 0x01, 0x01);
        pci_byte_update(d, 0x4C, 0x01, 0x01);
    }
    // Traffic class 0 (TCSEL, 44h bits 0-2; Linux on all but AMD/ATI/VIA-likes)
    if (vendor == 0x8086 || vendor == 0x10DE) pci_byte_update(d, 0x44, 0x07, 0);
    // PCI Express: no "no snoop" requests (Device Control bit 11), so the
    // controller's reads see what is in the CPU's caches. (Intel's SCH and
    // PCH controllers, for which Linux clears bit 11 at 78h, are this.)
    if (int ex = pci_cap(d, 0x10)) {
        uint32_t dc = pci_read(d, ex + 8);            // device control (low 16 bits)
        if (dc & (1u << 11)) pci_write(d, ex + 8, dc & ~(1u << 11) & 0xFFFFu);
    }
    bool skl = vendor == 0x8086 && id_in(device, kIntelSkl, sizeof kIntelSkl / sizeof kIntelSkl[0]);
    if (vendor == 0x8086 && id_in(device, kIntelPio, sizeof kIntelPio / sizeof kIntelPio[0])) hda_pio = true;

    // Stop whatever the firmware left running (its boot chime, its rings).
    uint16_t gcap = r16(0x00);
    int iss = (gcap >> 8) & 0xF, oss = (gcap >> 12) & 0xF, bss = (gcap >> 3) & 0x1F;
    for (int s = 0; s < iss + oss + bss && s < 30; s++) w8(0x80 + s * 0x20, 0);
    w32(0x20, 0);                                     // no interrupts
    w8(0x4C, 0); w8(0x5C, 0);
    for (int i = 0; i < 1000 && ((r8(0x4C) & 2) || (r8(0x5C) & 2)); i++) io_delay(1);

    for (auto e : quirks) if (e && e->controller) e->controller(vendor, device, (volatile void*)hda);

    // Controller reset (Linux: snd_hdac_bus_reset_link), clock gating off
    // around it on Skylake+ (CGCTL.MISCBDCGE).
    if (skl) pci_write(d, 0x48, pci_read(d, 0x48) & ~(1u << 6));
    if (r32(0x08) & 1) w16(0x0E, 0x7FFF);             // clear STATESTS (sticky)
    w32(0x08, r32(0x08) & ~1u);
    if (!wait_bits32(0x08, 1, 0, 100000)) { printf("HDA: %02x:%02x.%x: won't enter reset\n", d.bus, d.dev, d.fn); return 0; }
    io_delay(1000);                                   // >= 100 us for the codecs' PLLs
    w32(0x08, r32(0x08) | 1);
    if (!wait_bits32(0x08, 1, 1, 100000)) { printf("HDA: %02x:%02x.%x: won't leave reset\n", d.bus, d.dev, d.fn); return 0; }
    io_delay(2000);                                   // codecs report in within 521 us
    uint16_t codecs = r16(0x0E) & 0x7FFF;
    w16(0x0E, 0x7FFF);

    // CORB / RIRB, 256 entries each.
    corb_start();
    if (skl) pci_write(d, 0x48, pci_read(d, 0x48) | (1u << 6));
    if (skl) intel_init_lctl();
    if (vendor == 0x8086 && device == 0x5a98)        // Apollo Lake: shorter DMA latency, less noise
        w32(0x1040, r32(0x1040) & (0x3u << 20));
    if (!codecs) { printf("HDA: %02x:%02x.%x: no codecs\n", d.bus, d.dev, d.fn); return 0; }

    // A codec bit with nothing behind it (BIOSes get these wrong): drop it now
    // rather than time out on every verb.
    for (int cad = 0; cad < 15; cad++) {
        if (!(codecs & (1 << cad))) continue;
        uint32_t r = 0;
        if (!hda_cmd((uint32_t)cad << 28 | 0xF0000, &r) || r == 0 || r == 0xFFFFFFFF) codecs &= ~(1 << cad);
    }
    if (!codecs) { printf("HDA: %02x:%02x.%x: no codec answers\n", d.bus, d.dev, d.fn); return 0; }
    if (hda_pio) printf("HDA: %02x:%02x.%x: immediate command mode\n", d.bus, d.dev, d.fn);

    // First output stream: descriptors follow the input streams.
    if (!oss) { printf("HDA: %02x:%02x.%x: no output streams\n", d.bus, d.dev, d.fn); return 0; }
    sd = 0x80 + iss * 0x20;
    hda_iss = iss;
    return codecs;
}

// The ith HD Audio controller: class 04/03, or an Intel one with its DSP
// enabled (Skylake on), which reports 04/01 or 04/80 and is driven the same
// way when the DSP is left alone (Linux: snd-hda-intel with dsp_driver=1).
static bool hda_find(int i, PciDevice* out) {
    int n = 0;
    PciDevice d;
    for (int k = 0; k < 16 && pci_find_class(0x04, 0x03, -1, &d, k); k++)
        if (n++ == i) { *out = d; return true; }
    static const uint8_t subs[] = {0x01, 0x80};
    for (uint8_t sub : subs)
        for (int k = 0; k < 16 && pci_find_class(0x04, sub, -1, &d, k); k++) {
            if ((pci_read(d, 0x00) & 0xFFFF) != 0x8086 || (pci_read(d, 0x10) & 1)) continue;
            if (n++ == i) { *out = d; return true; }
        }
    return false;
}

// What controller d can play through: list_analog, list_pins.
static void hda_list(const PciDevice& d) {
    list_analog = false;
    list_npins = 0;
    uint16_t codecs = hda_open(d);
    if (!codecs) return;
    hda_mode = HDA_LIST;
    for (int cad = 0; cad < 15; cad++)
        if (codecs & (1 << cad)) hda_setup_codec(cad, 1, 0x0011);
    w8(0x4C, 0); w8(0x5C, 0);                         // CORB / RIRB stopped
}

// Graphics driver modules that want to know a stream plays (vmd_kapi.audio_started).
static void (*started_fn[4])(const vmd_pci* hda);
extern "C" int audio_started(void (*fn)(const vmd_pci* hda)) {
    for (auto& f : started_fn) if (!f || f == fn) { f = fn; return 0; }
    return 1;
}

// ... and once real sound goes to it (vmd_kapi.audio_sounding).
static void (*sounding_fn[4])(const vmd_pci* hda);
static int loud_left;             // frames of it still to come before they're told; 0: told
static vmd_pci loud_at;
extern "C" int audio_sounding(void (*fn)(const vmd_pci* hda)) {
    for (auto& f : sounding_fn) if (!f || f == fn) { f = fn; return 0; }
    return 1;
}
static void loud_check(const int16_t* d, int k) {
    int top = 0;
    for (int i = 0; i < k * 2; i++) { int v = d[i] < 0 ? -d[i] : d[i]; if (v > top) top = v; }
    if (top < 256) return;
    loud_left -= k;
    if (loud_left > 0) return;
    loud_left = 0;
    printf("HDA: sound goes to the HDMI/DP output (peak %d of 32767)\n", top);
    for (auto f : sounding_fn) if (f) f(&loud_at);
}

// Start playing through controller d: its analog outputs, or (digital) the
// HDMI/DP pin want_cad/want_pin.
static bool hda_try(const PciDevice& d, bool digital) {
    uint16_t codecs = hda_open(d);
    if (!codecs) return false;
    const uint8_t tag = 1;
    const uint16_t fmt = 0x0011;                      // 48 kHz, 16-bit, 2 channels
    hda_mode = digital ? HDA_DIGITAL : HDA_ANALOG;
    loud_left = 0;
    cap_cad = -1; cap_on = false; cap_in = -1; nins = 0;
    cap_dev = d;
    am_nspk = am_nhp = 0; am_state = -1;
    bool routed = false;
    for (int cad = 0; cad < 15 && !(digital && routed); cad++)
        if (codecs & (1 << cad)) routed |= hda_setup_codec(cad, tag, fmt);
    if (!routed) {
        w8(0x4C, 0); w8(0x5C, 0);
        printf("HDA: %02x:%02x.%x: nothing to play through\n", d.bus, d.dev, d.fn);
        return false;
    }

    // Stream reset, then program the BDL over the shared ring.
    w8(sd + 0, r8(sd + 0) | 1);
    for (int i = 0; i < 1000 && !(r8(sd + 0) & 1); i++) io_delay(1);
    w8(sd + 0, r8(sd + 0) & ~1);
    for (int i = 0; i < 1000 && (r8(sd + 0) & 1); i++) io_delay(1);

    for (int i = 0; i < RING_BUFS; i++) {
        hda_bdl[i].addr = (uint64_t)(uintptr_t)&ring[i * CHUNK_FRAMES * 2];
        hda_bdl[i].len = CHUNK_FRAMES * 4;
        hda_bdl[i].ioc = 0;
    }
    flush_lines(hda_bdl, sizeof hda_bdl);
    flush_lines(ring, sizeof ring);
    w32(sd + 0x18, (uint32_t)(uintptr_t)hda_bdl);
    w32(sd + 0x1C, 0);
    w32(sd + 0x08, sizeof(ring));                     // cyclic buffer length
    w16(sd + 0x0C, RING_BUFS - 1);                    // last valid index
    w16(sd + 0x12, fmt);
    w8(sd + 0x02, tag << 4);                          // stream number (CTL bits 23:20)
    w8(sd + 0x00, 0x02);                              // run
    if (digital) {                                    // does the stream move? (a silent HDMI/DP output)
        uint32_t p0 = r32(sd + 0x04);
        io_delay(20000);
        uint32_t p1 = r32(sd + 0x04);
        printf("HDA: HDMI/DP stream %u: position %u -> %u in 20 ms (%s), status %02x, GCAP %04x\n", tag, p0, p1,
               p1 != p0 ? "running" : "not moving", r8(sd + 0x03), r16(0x00));
        vmd_pci at = {(uint8_t)d.bus, (uint8_t)d.dev, (uint8_t)d.fn};
        for (auto f : started_fn) if (f) f(&at);
        loud_at = at;
        loud_left = (int)kRate / 2;
    }
    if (!digital) {
        if (!nins) printf("HDA: no microphone input\n");
        else if (!hda_iss) printf("HDA: no input streams: no microphone\n");
        else {
            const uint32_t isd = 0x80;
            for (int i = 0; i < nins; i++) {
                char nm[48];
                in_name(ins[i], nm, sizeof nm);
                printf("HDA: input %d: codec %d pin %d -> ADC %d (%s%s)\n", i + 1, ins[i].cad, ins[i].pin, ins[i].adc, nm,
                       pin_plugged(ins[i]) ? ", plugged in" : "");
            }
            int pick = hda_choice >= 0 && hda_choice < nins ? hda_choice : in_best();
            in_apply(pick);
            w8(isd, r8(isd) | 1);
            for (int i = 0; i < 1000 && !(r8(isd) & 1); i++) io_delay(1);
            w8(isd, r8(isd) & ~1);
            for (int i = 0; i < 1000 && (r8(isd) & 1); i++) io_delay(1);
            for (int i = 0; i < RING_BUFS; i++) {
                cap_bdl[i].addr = (uint64_t)(uintptr_t)&cap_ring[i * CHUNK_FRAMES * 2];
                cap_bdl[i].len = CHUNK_FRAMES * 4;
                cap_bdl[i].ioc = 0;
            }
            w32(isd + 0x18, (uint32_t)(uintptr_t)cap_bdl);
            w32(isd + 0x1C, 0);
            w32(isd + 0x08, sizeof(cap_ring));
            w16(isd + 0x0C, RING_BUFS - 1);
            w16(isd + 0x12, cap_fmt);
            w8(isd + 0x02, cap_tag << 4);
            w8(isd + 0x00, 0x02);
            cap_on = true;
            cap_read = 0xFFFFFFFF;
            char nm[48];
            in_name(ins[cap_in], nm, sizeof nm);
            printf("HDA: recording from input %d (%s)\n", cap_in + 1, nm);
        }
    }
    return true;
}

// ---- Which microphone: HD Audio's (while playing through its analog
// output) or a USB one (usb.cpp: its 48 kHz mono ring, whatever plays).
// VMMIC picks; by default (auto) a USB mic when one is plugged in.
extern "C" {
int usb_mic_present(void);
uint32_t usb_mic_gen(void);
const char* usb_mic_name(void);
uint32_t usb_mic_pos(void);
const int16_t* usb_mic_ring(uint32_t* frames);
}
enum MicSrc { MIC_NONE, MIC_HDA, MIC_USB };
static int mic_choice = -1;                            // -1 auto, else a MicSrc (mic=hda|usb|off)
static int mic_cur = -1;                               // the one in use (cap_read is its)
static uint32_t mic_usb_gen;
static int usb_gain = 256;                             // USB mic: VMSB BOOST, 1/256ths
static uint32_t in_checked;                            // when the jacks were last looked at
static bool hda_mic_ok() { return cap_on && driver == AUDIO_HDA && cap_in >= 0; }
static bool usb_mic_ok() {
    uint32_t n = 0;
    return usb_mic_present() && usb_mic_ring(&n) && n == RING_FRAMES;
}
static int mic_pick() {
    if (mic_choice == MIC_NONE) return MIC_NONE;
    bool h = hda_mic_ok(), u = usb_mic_ok();
    if (mic_choice == MIC_HDA && h) return MIC_HDA;
    if (mic_choice == MIC_USB && u) return MIC_USB;
    return u ? MIC_USB : h ? MIC_HDA : MIC_NONE;      // the one asked for isn't there: what is
}
// The microphone to read now; a different one than last time starts over.
// HD Audio on auto: every half second, the input with something plugged in.
static int mic_src() {
    int s = mic_pick();
    uint32_t g = usb_mic_gen();
    if (s != mic_cur || (s == MIC_USB && g != mic_usb_gen)) {
        if (mic_cur >= 0 || s != MIC_NONE)
            printf("Audio: microphone: %s\n", s == MIC_USB ? usb_mic_name() : s == MIC_HDA ? "HD Audio" : "none");
        mic_cur = s; mic_usb_gen = g;
        cap_read = 0xFFFFFFFF;
    }
    if (s == MIC_HDA && hda_choice < 0 && nins > 1 && ticks - in_checked >= 500) {
        in_checked = ticks;
        int b = in_best();
        if (b >= 0 && b != cap_in) {
            char nm[48];
            in_name(ins[b], nm, sizeof nm);
            printf("HDA: recording from input %d (%s)\n", b + 1, nm);
            in_apply(b);
        }
    }
    return s;
}

static uint32_t cap_pos() {
    if (mic_cur == MIC_USB) return usb_mic_pos() % RING_FRAMES;
    return (r32(0x80 + 0x04) / 4) % RING_FRAMES;
}
// The controller's link position runs ahead of what has reached memory (the
// input FIFO is written out in bursts): stay this far behind it. (USB's
// ring is written as the transfer events come in, every 8 ms: the same.)
static const uint32_t CAP_SAFE = 1024;                 // ~21 ms
static uint32_t cap_peak, cap_clips, cap_resyncs;       // for VMSB MIC
static int16_t cap_frame(uint32_t f) {
    int v;
    bool clip;
    if (mic_cur == MIC_USB) {
        uint32_t n;
        v = usb_mic_ring(&n)[f % n] * usb_gain / 256;
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        clip = v > 32000 || v < -32000;
    } else {
        volatile int16_t* p = &cap_ring[f * 2];
        if (clflush_ok() && ((f & 15) == 0 || f == cap_read))   // in case the controller doesn't snoop
            __asm__ volatile("clflush %0" :: "m"(*(volatile char*)p));
        int l = p[0], r = p[1];
        v = (l + r) / 2;
        int a = l < 0 ? -l : l, b = r < 0 ? -r : r;
        clip = a > 32000 || b > 32000;
    }
    if (clip) cap_clips++;
    uint32_t m = (uint32_t)(v < 0 ? -v : v);
    if (m > cap_peak) cap_peak = m;
    return (int16_t)v;
}
static uint32_t cap_ready(uint32_t pos) {               // frames safely in memory past cap_read
    uint32_t lag = (pos + RING_FRAMES - cap_read) % RING_FRAMES;
    if (lag > CAP_SAFE + RING_FRAMES / 4 || lag < CAP_SAFE / 2) {    // drifted: start again
        cap_read = (pos + RING_FRAMES - CAP_SAFE) % RING_FRAMES;
        cap_resyncs++;
        return 0;
    }
    return lag > CAP_SAFE ? lag - CAP_SAFE : 0;
}

// Microphone samples (48 kHz mono) recorded since the last call, up to n.
extern "C" int audio_capture_read(int16_t* mono, int n) {
    if (mic_src() == MIC_NONE) return 0;
    uint32_t pos = cap_pos();
    if (cap_read == 0xFFFFFFFF) cap_read = (pos + RING_FRAMES - CAP_SAFE - n) % RING_FRAMES;
    uint32_t avail = cap_ready(pos);
    if ((int)avail > n) avail = n;
    for (uint32_t i = 0; i < avail; i++) { mono[i] = cap_frame(cap_read); cap_read = (cap_read + 1) % RING_FRAMES; }
    return (int)avail;
}
// DSP 20h (direct ADC), polled by a program at its own rate: the sample at
// the current time, from the PIT, so polls between bursts still advance.
extern "C" uint32_t pit_clock(void);
// DSP 20h (direct ADC). Programs poll it at whatever rate they manage
// (Parrot: 2.7-6.4 kHz, uneven), so each poll gets the input at the current
// wall-clock time, never one sample per poll: averaged over the last
// 1/4500 s (a low-pass for those rates), as DOSBox-X does. `rate` unused.
extern "C" uint32_t pit_clock(void);
extern "C" int audio_capture_latest(int rate) {
    (void)rate;
    if (mic_src() == MIC_NONE) return 0;
    static uint32_t last_t, frac;
    uint32_t pos = cap_pos(), t = pit_clock();
    uint32_t lag = (pos + RING_FRAMES - cap_read) % RING_FRAMES;
    if (cap_read == 0xFFFFFFFF || lag > 3 * CAP_SAFE) {          // first poll, or long idle
        cap_read = (pos + RING_FRAMES - CAP_SAFE) % RING_FRAMES;
        last_t = t; frac = 0;
        lag = CAP_SAFE;
    }
    uint32_t dt = t - last_t;
    last_t = t;
    if (dt > 1193182 / 10) dt = 1193182 / 10;
    uint32_t f = dt * 4800 + frac;                      // PIT ticks -> 48 kHz frames
    uint32_t adv = f / 119318;
    frac = f % 119318;
    if (adv + CAP_SAFE / 2 > lag) adv = lag > CAP_SAFE / 2 ? lag - CAP_SAFE / 2 : 0;   // not past what's in memory
    cap_read = (cap_read + adv) % RING_FRAMES;
    int32_t acc = 0;
    const int N = 11;                                   // 48000 / 4500
    for (int i = 1; i <= N; i++) acc += cap_frame((cap_read + RING_FRAMES - i) % RING_FRAMES);
    return acc / N;
}
// VMSB MIC: what the microphone is, and its peak level since the last call.
extern "C" int audio_capture_stats(uint32_t* peak, uint32_t* clips, uint32_t* resyncs) {
    if (mic_src() != MIC_NONE) {                        // take in what's arrived (when no program is recording)
        int16_t tmp[256];
        for (int i = 0; i < 64 && audio_capture_read(tmp, 256) > 0; i++) {}
    }
    *peak = cap_peak; *clips = cap_clips; *resyncs = cap_resyncs;
    cap_peak = 0; cap_clips = 0;
    if (mic_cur == MIC_USB) return 4;
    if (mic_cur != MIC_HDA) return 0;
    const HdaIn& in = ins[cap_in];
    int dev = (in.cfg >> 20) & 0xF;
    return in.relax ? 1 : dev == 0x8 ? 3 : in.cfg >> 30 == 2 ? 2 : 1;   // 1 jack, 2 internal, 3 line in, 4 USB
}
// VMSB BOOST n: the mic pin's boost, in dB (rounded to the codec's steps);
// a USB mic's is applied to its samples (0-40 dB).
extern "C" int audio_capture_boost(int db) {
    int s = mic_src();
    if (s == MIC_USB) {
        if (db < 0) db = 0;
        if (db > 40) db = 40;
        int g = 256;
        for (int i = 0; i < db; i++) g = g * 73533 / 65536;   // +1 dB
        usb_gain = g;
        return db;
    }
    if (s != MIC_HDA || !(cap_pin_caps & (1 << 1))) return -1;
    uint32_t c = amp_caps(cap_cad, cap_pin, cap_pin_caps, false);
    int off = c & 0x7F, steps = (c >> 8) & 0x7F, q = ((c >> 16) & 0x7F) + 1;
    int g = off + db * 4 / q;
    if (g > steps) g = steps;
    if (g < 0) g = 0;
    verb4(cap_cad, cap_pin, 0x3, 0x7000 | g);
    return (g - off) * q / 4;
}

// VMMIC: the microphones there are, numbered from 1: each HD Audio input
// (while it plays through HD Audio analog), then a USB one. names[i] for
// number i + 1; *n how many; *choice -1 auto, 0 off, else a number.
// Returns the number recording (0: none).
extern "C" int audio_mic_list(char names[MIC_LIST][64], int* n, int* choice) {
    int s = mic_src();
    int h = hda_mic_ok() ? nins : 0, k = 0;
    for (int i = 0; i < h && k < MIC_LIST; i++, k++) {
        char nm[48];
        in_name(ins[i], nm, sizeof nm);
        snprintf(names[k], 64, "HD Audio %s%s", nm, pin_plugged(ins[i]) ? " (plugged in)" : "");
    }
    if (usb_mic_ok() && k < MIC_LIST) snprintf(names[k++], 64, "%s", usb_mic_name());
    *n = k;
    *choice = mic_choice == MIC_NONE ? 0 : mic_choice < 0 ? -1 :
              mic_choice == MIC_USB ? h + 1 : hda_choice >= 0 ? hda_choice + 1 : -1;
    return s == MIC_USB ? h + 1 : s == MIC_HDA ? cap_in + 1 : 0;
}
// VMMIC n / OFF / AUTO: -1 auto, 0 off, else a number as listed. False:
// there's no such one.
extern "C" int audio_mic_choose(int c) {
    int h = hda_mic_ok() ? nins : 0;
    if (c < 0) { mic_choice = -1; hda_choice = -1; in_checked = ticks - 1000; }
    else if (c == 0) mic_choice = MIC_NONE;
    else if (c <= h) {
        mic_choice = MIC_HDA; hda_choice = c - 1;
        if (cap_in != c - 1) {
            char nm[48];
            in_name(ins[c - 1], nm, sizeof nm);
            printf("HDA: recording from input %d (%s), by VMMIC\n", c, nm);
            in_apply(c - 1);
        }
    } else if (c == h + 1 && usb_mic_ok()) mic_choice = MIC_USB;
    else return 0;
    mic_src();
    return 1;
}

static void hda_stop() {
    if (!hda) return;
    w8(sd + 0, 0);                                    // stream stopped
    for (int i = 0; i < 1000 && (r8(sd + 0) & 2); i++) io_delay(1);
    if (cap_on) { w8(0x80, 0); cap_on = false; }      // and the microphone's
    w8(0x4C, 0); w8(0x5C, 0);                         // CORB / RIRB stopped
}

// hda=BB:DD.F (hex, as lspci prints it). Returns false if absent or malformed.
static bool hda_address(const char* cmdline, int* bus, int* dev, int* fn) {
    for (const char* p = cmdline; p && *p; p++) {
        if (strncmp(p, "hda=", 4) != 0 || (p != cmdline && p[-1] != ' ')) continue;
        int v[3] = {0, 0, 0}, k = 0;
        for (const char* q = p + 4; *q && *q != ' ' && k < 3; q++) {
            char c = *q;
            if (c == ':' || c == '.') { k++; continue; }
            int x = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
            if (x < 0) return false;
            v[k] = v[k] * 16 + x;
        }
        if (k != 2) return false;
        *bus = v[0]; *dev = v[1]; *fn = v[2];
        return true;
    }
    return false;
}

static uint32_t hda_play_pos() {
    return (r32(sd + 0x04) / 4) % RING_FRAMES;       // link position in buffer
}


// ================================================================ Sound Blaster
// The Sound Blaster Pro 2.0's DSP (version 3.xx; the SB16 and its clones
// speak it too): 8-bit unsigned mono from an auto-initializing ISA DMA
// ring on an 8-bit channel, the rate set by a time constant. The DSP's
// interrupt is left masked at the PIC; the play position comes from the
// DMA controller's count, as with the other cards.
static uint16_t sb_base = 0x220;
static int sb_dma = 1;
static uint32_t sb_rate;                     // what the time constant gives
#define SB_RING 16384                        // bytes (frames): 0.74 s at 22 kHz
static uint8_t* sb_ring;                     // in one 64 KB DMA page below 16 MB (cpu.c reserves it)
static uint32_t sb_write;                    // next frame we will write
static uint32_t sb_ahead;                    // desired latency in frames
static uint32_t sb_phase;                    // 48 kHz -> sb_rate resampling
static int32_t  sb_acc, sb_accn;

static bool sb_wait_write() {
    for (int i = 0; i < 20000; i++) if (!(inb(sb_base + 0xC) & 0x80)) return true;
    return false;
}
static bool sb_wait_read() {
    for (int i = 0; i < 20000; i++) if (inb(sb_base + 0xE) & 0x80) return true;
    return false;
}
static void sb_out(uint8_t v) { if (sb_wait_write()) outb(sb_base + 0xC, v); }
static int sb_in() { return sb_wait_read() ? inb(sb_base + 0xA) : -1; }

static bool sb_reset() {
    outb(sb_base + 0x6, 1);
    io_delay(10);
    outb(sb_base + 0x6, 0);
    for (int i = 0; i < 100; i++) {
        if ((inb(sb_base + 0xE) & 0x80) && inb(sb_base + 0xA) == 0xAA) return true;
        io_delay(10);
    }
    return false;
}

// 8237 registers for 8-bit channels 0-3: address, count, page.
static const uint8_t kDmaAddr[4] = {0x00, 0x02, 0x04, 0x06};
static const uint8_t kDmaCount[4] = {0x01, 0x03, 0x05, 0x07};
static const uint8_t kDmaPage[4] = {0x87, 0x83, 0x81, 0x82};

static void sb_stop() {
    sb_reset();                                       // ends auto-init output, speaker off
    outb(0x0A, 0x04 | sb_dma);                        // mask its DMA channel
}

static bool sb_init(const char* cmdline) {
    // sb=220,1  (port, 8-bit DMA channel)
    for (const char* p = cmdline; p && *p; p++)
        if (!strncmp(p, "sb=", 3)) {
            unsigned v = 0; const char* q = p + 3;
            for (; (*q >= '0' && *q <= '9') || ((*q | 32) >= 'a' && (*q | 32) <= 'f'); q++)
                v = v * 16 + (*q <= '9' ? *q - '0' : (*q | 32) - 'a' + 10);
            if (v >= 0x200 && v <= 0x280) sb_base = (uint16_t)v;
            if (*q == ',' && q[1] >= '0' && q[1] <= '3') sb_dma = q[1] - '0';
        }
    if (!sb_reset()) return false;
    sb_out(0xE1);                                     // DSP version
    int major = sb_in(), minor = sb_in();
    if (major < 2) return false;                      // the SB 1.x has no auto-init DMA
    uint32_t phys;
    sb_ring = (uint8_t*)isa_dma_buffer(&phys);        // ISA DMA reaches the first 16 MB only
    if (!sb_ring) return false;

    // Mixer (SB Pro and later): mono output, filter on, voice and master full.
    if (major >= 3) {
        outb(sb_base + 4, 0x0E); outb(sb_base + 5, 0x00);
        outb(sb_base + 4, 0x04); outb(sb_base + 5, 0xFF);
        outb(sb_base + 4, 0x22); outb(sb_base + 5, 0xFF);
    }
    memset(sb_ring, 0x80, SB_RING);            // silence is 128

    // DMA: single mode, auto-init, memory to device, over the whole ring.
    int ch = sb_dma;
    outb(0x0A, 0x04 | ch);                            // mask the channel
    outb(0x0C, 0);                                    // clear the byte flip-flop
    outb(0x0B, 0x58 | ch);
    outb(kDmaAddr[ch], phys & 0xFF);
    outb(kDmaAddr[ch], (phys >> 8) & 0xFF);
    outb(kDmaPage[ch], (phys >> 16) & 0xFF);
    outb(kDmaCount[ch], (SB_RING - 1) & 0xFF);
    outb(kDmaCount[ch], ((SB_RING - 1) >> 8) & 0xFF);
    outb(0x0A, ch);                                   // unmask

    // DSP: speaker on, 22 kHz (time constant 256 - 1000000/rate), a block
    // the length of the ring, 8-bit auto-init output.
    int tc = 211;
    sb_rate = 1000000 / (256 - tc);                   // 22222 Hz
    sb_out(0xD1);
    sb_out(0x40); sb_out((uint8_t)tc);
    sb_out(0x48); sb_out((SB_RING - 1) & 0xFF); sb_out(((SB_RING - 1) >> 8) & 0xFF);
    sb_out(0x1C);
    printf("Audio: Sound Blaster DSP %d.%02d at %Xh, DMA %d\n", major, minor < 0 ? 0 : minor, sb_base, ch);
    return true;
}

// Frames the DMA controller has played into the ring.
static uint32_t sb_play_pos() {
    int ch = sb_dma;
    inb(sb_base + 0xE);                               // acknowledge the DSP's block interrupt
    uint32_t c1, c2;
    do {
        outb(0x0C, 0);
        c1 = inb(kDmaCount[ch]); c1 |= inb(kDmaCount[ch]) << 8;
        outb(0x0C, 0);
        c2 = inb(kDmaCount[ch]); c2 |= inb(kDmaCount[ch]) << 8;
    } while (c1 - c2 > 4 && c2 - c1 > 4);             // read twice: the count was changing
    uint32_t left = (c2 + 1) & 0xFFFF;                // bytes left in this pass
    if (left > SB_RING) left = SB_RING;
    return (SB_RING - left) % SB_RING;
}

// As audio_frames_wanted, in the Sound Blaster's frames; `nominal` and the
// answer are 48 kHz frames.
static int sb_frames_wanted(int nominal, uint32_t* underruns) {
    uint32_t play = sb_play_pos();
    uint32_t ahead = (sb_write + SB_RING - play) % SB_RING;
    int nom = (int)((uint32_t)nominal * sb_rate / 48000);
    if (ahead < sb_ahead / 8 || ahead > sb_ahead * 2) {
        if (ahead < sb_ahead / 8 || ahead >= SB_RING / 2) (*underruns)++;
        sb_write = (play + sb_ahead + SB_RING - nom % SB_RING) % SB_RING;
        for (uint32_t f = play; f != sb_write; f = (f + 1) % SB_RING) sb_ring[f] = 128;   // silence, not a lap-old echo
        return nominal;
    }
    int err = (int)(ahead + nom) - (int)sb_ahead;
    int m = nom - err / 8, lim = nom / 32 + 1;
    m = m < nom - lim ? nom - lim : m > nom + lim ? nom + lim : m;
    return (int)((uint32_t)m * 48000 / sb_rate);
}

// 48 kHz signed 16-bit in, sb_rate 8-bit unsigned out: each output sample
// is the average of the input samples that fall in it.
static void sb_submit(const int16_t* samples, int n) {
    for (int i = 0; i < n; i++) {
        sb_acc += samples[i]; sb_accn++;
        sb_phase += sb_rate;
        if (sb_phase >= 48000) {
            sb_phase -= 48000;
            int v = sb_acc / sb_accn;
            sb_acc = 0; sb_accn = 0;
            sb_ring[sb_write] = (uint8_t)((v >> 8) + 128);
            sb_write = (sb_write + 1) % SB_RING;
        }
    }
}

// ================================================================ USB audio
// usb.cpp's isochronous stream (USB Audio Class 1/2, xHCI): it plays straight
// from the shared ring, and moves its play position on as packets complete.
extern "C" {
int usb_audio_present(void);
uint32_t usb_audio_gen(void);
const char* usb_audio_name(void);
int usb_audio_start(const int16_t* ring, uint32_t frames);
void usb_audio_stop(void);
uint32_t usb_audio_pos(void);
void usb_audio_pump(void);
}

// ================================================================ common
static bool arg_is(const char* cmdline, const char* want) {
    if (!cmdline) return false;
    for (const char* p = cmdline; *p; p++)
        if (strncmp(p, "audio=", 6) == 0 && strncmp(p + 6, want, strlen(want)) == 0) return true;
    return false;
}

// ---------------------------------------------------------------- outputs
// Every way of making sound this machine has, found once at boot: each HD
// Audio controller's analog jacks and its HDMI/DisplayPort output (when a
// monitor is on it), AC'97, a Sound Blaster, and the PC speaker. One plays
// at a time; audio_select() switches.
enum OutKind : uint8_t { OUT_SPEAKER, OUT_HDA_ANALOG, OUT_HDA_DIGITAL, OUT_AC97, OUT_SB, OUT_USB };
struct AudioOut { OutKind kind; PciDevice d; uint8_t cad, pin, dev, sure; bool monitor, dp; char name[64]; };
#define MAX_OUTS 24
static AudioOut outs[MAX_OUTS];
static int nouts, cur_out = -1;
static int latency_ms;
static bool prefer_hdmi;         // no audio= picks something else: a monitor's sound comes first
static bool chosen;              // the output was picked by hand (VMSB OUT, Ctrl+Shift+F2, plugging in USB): leave it

static const char* hda_vendor(const PciDevice& d) {
    switch (pci_read(d, 0x00) & 0xFFFF) {
    case 0x10DE: return "NVIDIA";
    case 0x1002: case 0x1022: return "AMD";
    case 0x8086: return "Intel";
    default: return "HD Audio";
    }
}

static AudioOut* add_out(OutKind k, const PciDevice* d, const char* name) {
    if (nouts >= MAX_OUTS) return nullptr;
    AudioOut& o = outs[nouts++];
    o.kind = k;
    if (d) o.d = *d;
    snprintf(o.name, sizeof o.name, "%s", name);
    return &o;
}

extern "C" void speaker_real(int on);            // vdev.c: the guest's speaker to the real one

static void stop_current() {
    speaker_real(0);
    switch (driver) {
    case AUDIO_HDA:  hda_stop(); break;
    case AUDIO_AC97: ac97_stop(); break;
    case AUDIO_SB:   sb_stop(); break;
    case AUDIO_USB:  usb_audio_stop(); break;
    default: break;
    }
    driver = AUDIO_NONE;
}

// Start output i; the ring starts out silent and the write position a
// latency ahead of the card.
static bool start_out(int i) {
    stop_current();
    memset(ring, 0, sizeof(ring));
    const AudioOut& o = outs[i];
    bool ok = false;
    switch (o.kind) {
    case OUT_HDA_ANALOG:  ok = hda_try(o.d, false); if (ok) driver = AUDIO_HDA; break;
    case OUT_HDA_DIGITAL:
        want_cad = o.cad; want_pin = o.pin; want_dev = o.dev;
        ok = hda_try(o.d, true); if (ok) driver = AUDIO_HDA; break;
    case OUT_AC97:        ok = ac97_init();         if (ok) driver = AUDIO_AC97; break;
    case OUT_SB:          ok = sb_init(boot_cmdline); if (ok) driver = AUDIO_SB; break;
    case OUT_USB:         ok = usb_audio_start(ring, RING_FRAMES); if (ok) driver = AUDIO_USB; break;
    case OUT_SPEAKER:     ok = true; speaker_real(1); break;
    }
    if (!ok) return false;
    cur_out = i;
    if (driver == AUDIO_SB) {
        sb_ahead = sb_rate * latency_ms / 1000;
        sb_write = (sb_play_pos() + sb_ahead) % SB_RING;
    } else if (driver != AUDIO_NONE) {
        target_ahead = (uint32_t)(kRate * latency_ms / 1000);
        write_pos = (audio_play_pos() + target_ahead) % RING_FRAMES;
    }
    printf("Audio: %s\n", o.name);
    return true;
}

// How good a guess an HDMI/DP output is: 4-5 the monitor's ELD is valid,
// 2-3 a monitor is sensed, 0-1 the codec can't tell; HDMI before DisplayPort.
static int hdmi_rank(const AudioOut& o) { return o.kind != OUT_HDA_DIGITAL ? -1 : o.sure * 2 + !o.dp; }
static int best_hdmi(int least) {
    int best = -1, r = least - 1;
    for (int i = 0; i < nouts; i++) if (hdmi_rank(outs[i]) > r) { r = hdmi_rank(outs[i]); best = i; }
    return best;
}
// The best output that starts, leaving out USB (and HDMI, if hdmi is false).
static bool start_best(bool hdmi) {
    if (hdmi)
        for (int r = 5; r >= 2; r--)
            for (int i = 0; i < nouts; i++) if (hdmi_rank(outs[i]) == r && start_out(i)) return true;
    static const OutKind order[] = {OUT_HDA_ANALOG, OUT_HDA_DIGITAL, OUT_AC97, OUT_SB, OUT_SPEAKER};
    for (OutKind kind : order)
        for (int i = 0; i < nouts; i++)
            if (outs[i].kind == kind && (hdmi || kind != OUT_HDA_DIGITAL) && start_out(i)) return true;
    return false;
}

// USB audio comes and goes: one output for it, added the first time a
// device shows up (and named after the latest one). Plugging one in
// switches to it; unplugging it goes back to what played before.
static int usb_out = -1, before_usb = -1;
static bool before_chosen;
static uint32_t usb_gen_seen;
static void usb_sync() {
    uint32_t g = usb_audio_gen();
    if (g == usb_gen_seen) return;
    usb_gen_seen = g;
    bool here = usb_audio_present();
    if (here && usb_out < 0) {
        AudioOut* o = add_out(OUT_USB, nullptr, usb_audio_name());
        if (o) usb_out = (int)(o - outs);
    }
    if (usb_out < 0) return;
    if (here) {
        snprintf(outs[usb_out].name, sizeof outs[usb_out].name, "%s", usb_audio_name());
        if (cur_out != usb_out) {
            int was = cur_out;
            if (start_out(usb_out)) { before_usb = was; before_chosen = chosen; chosen = true; }
        }
    } else if (cur_out == usb_out) {
        int back = before_usb;
        before_usb = -1;
        chosen = back >= 0 && before_chosen;
        if (back < 0 || back == usb_out || !start_out(back)) { chosen = false; start_best(prefer_hdmi); }   // else the best of the rest
        printf("Audio: the USB audio device was unplugged\n");
    }
}

int audio_output_count() { usb_sync(); return nouts; }
int audio_output_current() { return cur_out; }
const char* audio_output_name(int i) { return i >= 0 && i < nouts ? outs[i].name : ""; }
// Switch to output i (the note player must be held meanwhile: it calls in
// from the timer interrupt). On failure the previous one is restarted.
bool audio_select(int i) {
    if (i < 0 || i >= nouts) return false;
    int was = cur_out;
    if (start_out(i)) return true;
    printf("Audio: couldn't start %s\n", outs[i].name);
    if (was >= 0) start_out(was);
    return false;
}

// VMSB OUT: output `sel` (from 0), or 100h + a kind: 0 PC speaker, 1 HD Audio
// speakers/headphones, 2 HDMI/DP, 3 AC'97, 4 Sound Blaster, 5 USB. -1: none.
extern "C" int audio_out_find(int sel) {
    if (sel < 0x100) return sel >= 0 && sel < nouts ? sel : -1;
    if (sel == 0x100 + OUT_HDA_DIGITAL) return best_hdmi(0);
    if (sel == 0x100 + OUT_USB) return usb_out >= 0 && usb_audio_present() ? usb_out : -1;
    for (int i = 0; i < nouts; i++) if (outs[i].kind == sel - 0x100) return i;
    return -1;
}
// An output picked by hand: later rescans leave it alone.
extern "C" int audio_out_pick(int i) {
    if (i != cur_out && !audio_select(i)) return 0;
    chosen = true;
    return 1;
}
// VMSB OUT's list, from the guest's INT 2Fh: only looks (audio_output_count
// may switch to a USB device, which is the sound tick's business).
extern "C" int audio_out_list(char (*names)[64], int max, int* cur) {
    int n = nouts < max ? nouts : max;
    for (int i = 0; i < n; i++) memcpy(names[i], outs[i].name, 64);
    *cur = cur_out;
    return n;
}

AudioDriver audio_init(const char* cmdline) {
    boot_cmdline = cmdline;
    bool want_off = arg_is(cmdline, "off") || arg_is(cmdline, "speaker");
    bool want_hdmi = arg_is(cmdline, "hdmi");
    bool want_hda = arg_is(cmdline, "hda") || want_hdmi || arg_is(cmdline, "analog");
    bool want_ac  = arg_is(cmdline, "ac97");
    bool want_sb  = arg_is(cmdline, "sb");
    int hb = -1, hd = 0, hf = 0;
    if (hda_address(cmdline, &hb, &hd, &hf)) want_hda = true;
    bool any = !want_hda && !want_ac && !want_sb;
    prefer_hdmi = !want_off && (any || want_hdmi);

    // Sound is topped up at 240 Hz (kernel.cpp), so a short cushion is enough:
    // 20 ms. A 386 can spend longer than that on one frame, so it gets 50 ms.
#ifdef __x86_64__
    latency_ms = 20;
#else
    latency_ms = 50;
#endif
    // Boot option latency=N (milliseconds, 5..200) overrides it: lower if
    // sound feels late, higher if it crackles (gaps are logged: "sound: N gaps").
    for (const char* p = cmdline; p && *p; p++)
        if (!strncmp(p, "latency=", 8)) {
            int v = 0;
            for (const char* q = p + 8; *q >= '0' && *q <= '9'; q++) v = v * 10 + (*q - '0');
            if (v >= 5 && v <= 200) latency_ms = v;
        }

    // automute=off: speakers stay on with headphones plugged in (see am_poll).
    am_off = strstr(cmdline, "automute=off") != nullptr;

    // volume=N (0..100 %): the volume to start at, as VMVOLUME N or
    // Ctrl+Shift+F3/F4 would set it.
    for (const char* p = cmdline; p && *p; p++)
        if (!strncmp(p, "volume=", 7) && (p == cmdline || p[-1] == ' ')) {
            int v = 0;
            for (const char* q = p + 7; *q >= '0' && *q <= '9'; q++) v = v * 10 + (*q - '0');
            audio_set_volume(v);
        }

    // mic=usb|hda|off: the microphone to record from (VMMIC changes it).
    for (const char* p = cmdline; p && *p; p++)
        if (!strncmp(p, "mic=", 4))
            mic_choice = !strncmp(p + 4, "usb", 3) ? MIC_USB : !strncmp(p + 4, "hda", 3) ? MIC_HDA :
                         !strncmp(p + 4, "off", 3) ? MIC_NONE : -1;

    // Find every output. HD Audio: each controller's analog jacks, and every
    // HDMI/DisplayPort pin with a monitor the codec knows about.
    PciDevice d;
    for (int i = 0; i < 8 && hda_find(i, &d); i++) {
        char name[64];
        hda_list(d);
        if (list_analog) {
            snprintf(name, sizeof name, "%s speakers/headphones (%02x:%02x.%x)", hda_vendor(d), d.bus, d.dev, d.fn);
            add_out(OUT_HDA_ANALOG, &d, name);
        }
        for (int p = 0; p < list_npins; p++) {
            const HdaPin& hp = list_pins[p];
            printf("HDA: %02x:%02x.%x codec %d pin %d: %s%s%s\n", d.bus, d.dev, d.fn, hp.cad, hp.nid,
                   hp.present ? "monitor present" : "no monitor seen", hp.name[0] ? ", " : "", hp.name);
            // Only connectors with a monitor the codec knows about: without a
            // graphics driver to tell it, it usually doesn't (and nothing
            // would reach the monitor anyway).
            if (!hp.present && !hp.name[0]) continue;
            if (hp.name[0]) snprintf(name, sizeof name, "%s %s %d \"%s\" (%02x:%02x.%x)", hda_vendor(d),
                                     hp.dp ? "DP" : "HDMI", p + 1, hp.name, d.bus, d.dev, d.fn);
            else snprintf(name, sizeof name, "%s %s %d%s (%02x:%02x.%x)", hda_vendor(d), hp.dp ? "DP" : "HDMI",
                          p + 1, hp.present ? "" : ", no monitor seen", d.bus, d.dev, d.fn);
            AudioOut* o = add_out(OUT_HDA_DIGITAL, &d, name);
            if (o) { o->cad = hp.cad; o->pin = hp.nid; o->dev = hp.dev; o->sure = hp.sure; o->dp = hp.dp; o->monitor = true; }
        }
    }
    if (ac97_init()) { ac97_stop(); add_out(OUT_AC97, nullptr, "AC'97"); }
    bool want_usb = arg_is(cmdline, "usb");
    usb_gen_seen = usb_audio_gen();
    if (usb_audio_present()) {
        AudioOut* o = add_out(OUT_USB, nullptr, usb_audio_name());
        if (o) usb_out = (int)(o - outs);
    }
    if (want_usb && usb_out >= 0) any = false;          // audio=usb and none plugged in: the usual order
    if (sb_init(cmdline)) { sb_stop(); add_out(OUT_SB, nullptr, "Sound Blaster"); }
    add_out(OUT_SPEAKER, nullptr, "PC speaker");

    // The one to start with: what the boot options ask for, else a monitor
    // (HDMI, then DisplayPort), else USB, else the built-in speakers or
    // headphones, else AC'97, else a Sound Blaster, else the PC speaker.
    static const OutKind analog_first[] = {OUT_HDA_ANALOG, OUT_HDA_DIGITAL, OUT_AC97, OUT_SB};
    static const OutKind hdmi_first[]   = {OUT_HDA_DIGITAL, OUT_HDA_ANALOG, OUT_AC97, OUT_SB};
    const OutKind* order = want_hdmi ? hdmi_first : analog_first;
    if (prefer_hdmi && !(want_usb && usb_out >= 0))
        for (int r = 5; r >= 2 && cur_out < 0; r--)
            for (int i = 0; i < nouts && cur_out < 0; i++) {
                const AudioOut& o = outs[i];
                if (hdmi_rank(o) != r || (hb >= 0 && (o.d.bus != hb || o.d.dev != hd || o.d.fn != hf))) continue;
                start_out(i);
            }
    if (!want_off && cur_out < 0 && usb_out >= 0 && (any || want_usb)) start_out(usb_out);
    if (!want_off)
        for (int k = 0; k < 4 && cur_out < 0; k++) {
            OutKind kind = order[k];
            bool hda_kind = kind == OUT_HDA_ANALOG || kind == OUT_HDA_DIGITAL;
            if (!any && !(hda_kind && want_hda) && !(kind == OUT_AC97 && want_ac) && !(kind == OUT_SB && want_sb)) continue;
            for (int pass = 0; pass < 2 && cur_out < 0; pass++)    // digital: monitors that answered first
            for (int i = 0; i < nouts && cur_out < 0; i++) {
                const AudioOut& o = outs[i];
                if (o.kind != kind) continue;
                if (kind == OUT_HDA_DIGITAL && pass == 0 && !o.monitor) continue;
                if (kind != OUT_HDA_DIGITAL && pass == 1) continue;
                if (hda_kind && hb >= 0 && (o.d.bus != hb || o.d.dev != hd || o.d.fn != hf)) continue;
                start_out(i);
            }
        }
    if (cur_out < 0) start_out(nouts - 1);            // the PC speaker
    printf("Audio: %d output%s\n", nouts, nouts == 1 ? "" : "s");
    return driver;
}

// A graphics driver lit a port and turned its audio on (vmd_kapi.audio_rescan):
// look at every HD Audio controller again, add the HDMI/DP outputs (and a
// controller's speakers) that weren't there at boot, and switch to the
// monitor, unless the output was picked by hand or by audio=: then keep
// playing what played. When the monitor's sound was turned off, back to the
// speakers. From
// sound_tick (sound.c), between two renders, as Ctrl+Shift+F2's switch is.
// Returns whether something plays through a card now.
extern "C" int audio_rescan_now(void) {
    int was = cur_out;
    bool had_eld = was >= 0 && hdmi_rank(outs[was]) >= 4;
    stop_current();                                   // hda_list resets the controllers
    for (int k = 0; k < nouts; k++) outs[k].sure = 0;  // as they are now, below
    int first_new = -1;
    PciDevice d;
    for (int i = 0; i < 8 && hda_find(i, &d); i++) {
        hda_list(d);
        auto same = [&](const AudioOut& o) { return o.d.bus == d.bus && o.d.dev == d.dev && o.d.fn == d.fn; };
        if (list_analog) {
            bool have = false;
            for (int k = 0; k < nouts; k++) if (outs[k].kind == OUT_HDA_ANALOG && same(outs[k])) have = true;
            if (!have) {
                char name[64];
                snprintf(name, sizeof name, "%s speakers/headphones (%02x:%02x.%x)", hda_vendor(d), d.bus, d.dev, d.fn);
                add_out(OUT_HDA_ANALOG, &d, name);
            }
        }
        for (int p = 0; p < list_npins; p++) {
            const HdaPin& hp = list_pins[p];
            printf("HDA: %02x:%02x.%x codec %d pin %d dev %d: %s%s%s\n", d.bus, d.dev, d.fn, hp.cad, hp.nid, hp.dev,
                   hp.present ? "monitor present" : "no monitor seen", hp.name[0] ? ", " : "", hp.name);
            if (!hp.present && !hp.name[0]) continue;
            char name[64];
            if (hp.name[0]) snprintf(name, sizeof name, "%s %s %d \"%s\" (%02x:%02x.%x)", hda_vendor(d),
                                     hp.dp ? "DP" : "HDMI", p + 1, hp.name, d.bus, d.dev, d.fn);
            else snprintf(name, sizeof name, "%s %s %d (%02x:%02x.%x)", hda_vendor(d), hp.dp ? "DP" : "HDMI",
                          p + 1, d.bus, d.dev, d.fn);
            int k = 0;
            for (; k < nouts; k++)
                if (outs[k].kind == OUT_HDA_DIGITAL && same(outs[k]) && outs[k].cad == hp.cad && outs[k].pin == hp.nid) break;
            if (k < nouts) {                          // known: its device entry and name may have changed
                outs[k].dev = hp.dev; outs[k].sure = hp.sure; outs[k].dp = hp.dp; outs[k].monitor = true;
                snprintf(outs[k].name, sizeof outs[k].name, "%s", name);
                continue;
            }
            AudioOut* o = add_out(OUT_HDA_DIGITAL, &d, name);
            if (!o) break;
            o->cad = hp.cad; o->pin = hp.nid; o->dev = hp.dev; o->sure = hp.sure; o->dp = hp.dp; o->monitor = true;
            if (first_new < 0) first_new = (int)(o - outs);
            printf("Audio: new output: %s\n", name);
        }
    }
    int pick = was;
    bool gone = false;
    if (prefer_hdmi && !chosen) {
        int h = best_hdmi(4);                         // the graphics driver gave it an ELD
        if (h < 0) h = first_new;                     // AMD's codecs have none
        if (h >= 0) pick = h;
        else gone = had_eld;                          // its sound was turned off
    } else if (first_new >= 0 && (was < 0 || (!chosen && outs[was].kind == OUT_SPEAKER))) pick = first_new;
    if (gone && start_best(false)) {}
    else if (pick < 0 || !start_out(pick)) {
        if (pick != was && was >= 0 && start_out(was)) {}
        else for (int k = 0; k < nouts && cur_out < 0; k++) if (outs[k].kind != OUT_SPEAKER) start_out(k);
        if (cur_out < 0) for (int k = 0; k < nouts; k++) if (outs[k].kind == OUT_SPEAKER) { start_out(k); break; }
    }
    printf("Audio: %d output%s after the rescan, playing through %s\n", nouts, nouts == 1 ? "" : "s",
           cur_out >= 0 ? outs[cur_out].name : "nothing");
    return driver != AUDIO_NONE;
}

uint32_t audio_play_pos() {
    switch (driver) {
    case AUDIO_HDA:  return hda_play_pos();
    case AUDIO_AC97: return ac97_play_pos();
    case AUDIO_SB:   return sb_play_pos();
    case AUDIO_USB:  return usb_audio_pos();
    default:         return 0;
    }
}

// How many frames to write now, for `nominal` frames' worth of game time,
// so the write position stays a steady target_ahead in front of the card.
// The game runs on the PIT's 60 Hz and the card plays on its own crystal;
// left alone, the gap drifts (and with it the delay you hear). So each batch
// is stretched or squeezed by up to ~3% to pull the gap back, and only a
// real stall forces a jump.
static uint32_t underruns;
uint32_t audio_underruns() { return underruns; }
extern "C" uint32_t usb_audio_underruns(void);
extern "C" void usb_audio_stats(uint32_t* s);

// Gaps you can hear, in the log: at most a line every 5 s while they
// happen (the card ran dry, or USB audio's packets did), so "choppy" can
// be told apart from a bad mix or bad hardware without hearing it.
static void log_gaps() {
    static uint32_t seen, t0, ring0, u0[7];
    static bool counting;
    uint32_t n = underruns + usb_audio_underruns();
    if (n == seen) return;
    if (!counting) { counting = true; t0 = ticks; ring0 = underruns; usb_audio_stats(u0); return; }
    if (ticks - t0 < 5000) return;
    uint32_t dt = ticks - t0;
    printf("sound: %u gap%s in %u s (%s, latency=%d ms)\n", n - seen, n - seen == 1 ? "" : "s", dt / 1000,
           cur_out >= 0 ? outs[cur_out].name : "no output", latency_ms);
    if (driver == AUDIO_USB) {
        uint32_t u[7];
        usb_audio_stats(u);
        // What the gaps were: the play position too close or too far (resync),
        // the pump finding its queue empty, the controller's own reports, and
        // how much it played against the time that passed.
        printf("sound:   resyncs %u, USB queue empty %u, ring underruns %u, missed %u, errors %u (last cc %u), "
               "played %u ms in %u ms\n", underruns - ring0, u[1] - u0[1], u[2] - u0[2], u[3] - u0[3], u[4] - u0[4], u[5],
               (u[0] - u0[0]) * u[6] / 1000, dt);
    }
    seen = n;
    counting = false;
}

int audio_frames_wanted(int nominal) {
    usb_sync();
    if (driver == AUDIO_USB) usb_audio_pump();
    log_gaps();
    if (driver == AUDIO_NONE || nominal <= 0) return nominal;
    am_poll();
    if (driver == AUDIO_SB) return sb_frames_wanted(nominal, &underruns);
    uint32_t play = audio_play_pos();
    uint32_t ahead = (write_pos + RING_FRAMES - play) % RING_FRAMES;
    if (ahead < target_ahead / 8 || ahead > target_ahead * 2) {
        if (ahead < target_ahead / 8 || ahead >= RING_FRAMES / 2) underruns++;   // ran dry: a gap you can hear
        write_pos = (play + target_ahead + RING_FRAMES - nominal % RING_FRAMES) % RING_FRAMES;   // restart the gap
        for (uint32_t f = play; f != write_pos; f = (f + 1) % RING_FRAMES)   // silence, not a lap-old echo
            ring[f * 2] = ring[f * 2 + 1] = 0;
        if (driver == AUDIO_HDA)
            for (uint32_t f = play, k; f != write_pos; f = (f + k) % RING_FRAMES) {
                k = (write_pos > f ? write_pos : RING_FRAMES) - f;
                flush_lines(&ring[f * 2], k * 4);
            }
        return nominal;
    }
    int err = (int)(ahead + nominal) - (int)target_ahead;      // + : more delay than wanted
    int m = nominal - err / 8, lim = nominal / 32 + 1;
    return m < nominal - lim ? nominal - lim : m > nominal + lim ? nominal + lim : m;
}

// Volume, 0..100 % (and mute), applied to the samples on their way to the
// card, so it works the same on every output; the PC speaker can only mute.
static int volume = 100;
static bool muted;
int audio_volume() { return muted ? 0 : volume; }
int audio_volume_setting() { return volume; }
bool audio_muted() { return muted; }
void audio_set_volume(int v) { volume = v < 0 ? 0 : v > 100 ? 100 : v; }
void audio_set_muted(bool m) { muted = m; }

void audio_submit(const int16_t* samples, int n) {
    if (driver == AUDIO_NONE) return;
    int v = audio_volume();
    // Perceived loudness is roughly logarithmic: square the setting so the
    // steps sound even (50 % is about a quarter of the amplitude).
    int gain = v * v;                                  // 0 .. 10000
    if (driver == AUDIO_SB) {
        static int16_t tmp[2048];
        if (n > 2048) n = 2048;
        for (int i = 0; i < n; i++) tmp[i] = (int16_t)(samples[i] * gain / 10000);
        sb_submit(tmp, n);
        return;
    }
    for (int i = 0; i < n; i++) {
        int16_t x = (int16_t)(samples[i] * gain / 10000);
        ring[write_pos * 2] = x;
        ring[write_pos * 2 + 1] = x;
        write_pos = (write_pos + 1) % RING_FRAMES;
    }
}

// Interleaved stereo (left, right) frames.
void audio_submit_stereo(const int16_t* lr, int n) {
    if (driver == AUDIO_NONE) return;
    int v = audio_volume();
    int gain = v * v;
    if (driver == AUDIO_SB) {
        static int16_t tmp[2048];
        if (n > 2048) n = 2048;
        for (int i = 0; i < n; i++) tmp[i] = (int16_t)((lr[2 * i] + lr[2 * i + 1]) / 2 * gain / 10000);
        sb_submit(tmp, n);
        return;
    }
    while (n > 0) {                                    // up to the ring's end, then from its start
        int k = (int)(RING_FRAMES - write_pos);
        if (k > n) k = n;
        int16_t* d = &ring[write_pos * 2];
        if (gain == 10000) memcpy(d, lr, (size_t)k * 4);
        else for (int i = 0; i < k * 2; i++) d[i] = (int16_t)(lr[i] * gain / 10000);
        if (driver == AUDIO_HDA) {
            flush_lines(d, (uint32_t)k * 4);
            if (loud_left > 0) loud_check(d, k);
        }
        lr += k * 2; n -= k;
        write_pos = (write_pos + k) % RING_FRAMES;
    }
    if (driver == AUDIO_USB) usb_audio_pump();
}

// C entry points for the kernel.
// True when there's sound to drive: a card now, or one that may be plugged
// in later (USB audio, with a USB controller up).
extern "C" int usb_controllers(void);
extern "C" int audio_start(const char* cmdline) { return audio_init(cmdline) != AUDIO_NONE || usb_controllers() > 0; }
extern "C" int audio_out_count(void) { return audio_output_count(); }
extern "C" int audio_out_current(void) { return audio_output_current(); }
extern "C" const char* audio_out_name(int i) { return audio_output_name(i); }
extern "C" int audio_out_select(int i) { return audio_select(i); }
// The HDMI/DisplayPort output with a monitor on this controller, -1: none.
extern "C" int audio_out_hdmi_of(int bus, int dev, int fn) {
    for (int i = 0; i < nouts; i++)
        if (outs[i].kind == OUT_HDA_DIGITAL && outs[i].monitor && outs[i].d.bus == bus && outs[i].d.dev == dev && outs[i].d.fn == fn) return i;
    return -1;
}
extern "C" int audio_wanted(int nominal) { return audio_frames_wanted(nominal); }
extern "C" void audio_put_stereo(const int16_t* lr, int n) { audio_submit_stereo(lr, n); }
extern "C" int audio_vol(void) { return audio_volume_setting(); }
extern "C" int audio_is_muted(void) { return audio_muted(); }
extern "C" void audio_vol_set(int v) { audio_set_volume(v); }
extern "C" void audio_mute_set(int m) { audio_set_muted(m != 0); }

// The "vmdos stopped" screen: everything stops, nothing refills the ring,
// and the card would play the last lap of it over and over. Silence instead.
extern "C" void audio_silence(void) {
    if (driver == AUDIO_NONE) return;
    if (driver == AUDIO_SB) { if (sb_ring) memset(sb_ring, 0x80, SB_RING); return; }
    memset(ring, 0, sizeof ring);
    if (driver == AUDIO_HDA) flush_lines(ring, sizeof ring);
}

uint32_t audio_delay_ms() {
    if (driver == AUDIO_NONE) return 0;
    if (driver == AUDIO_SB) return (sb_write + SB_RING - sb_play_pos()) % SB_RING * 1000 / sb_rate;
    return (write_pos + RING_FRAMES - audio_play_pos()) % RING_FRAMES * 1000 / kRate;
}

const char* audio_name() {
    return driver == AUDIO_HDA ? "HD Audio" : driver == AUDIO_AC97 ? "AC97" : driver == AUDIO_USB ? "USB audio" :
           driver == AUDIO_SB ? "Sound Blaster" : "none";
}
