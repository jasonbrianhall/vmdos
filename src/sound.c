/* Sound: the guest's Sound Blaster Pro 2.0 + OPL3 (port 220h, IRQ 5, DMA 1),
   AdLib (388h), MPU-401 / General MIDI (330h) and a Gravis UltraSound
   (240h, IRQ 7, DMA 3; gus.c), emulated by SBPRO's core
   (src/sb), played through the real card by audio.cpp (HD Audio, AC'97 or
   a real Sound Blaster). Rendered from the timer interrupt, or by the
   helper CPU (smp.c); sound_lock keeps the guest's port accesses and the
   render apart. */
#include "kernel.h"
#include "vmd.h"
#include "sb/dsp.h"
#include "sb/sbout.h"
#include "sb/opl.h"
#include "sb/mpu.h"
#include "gus.h"
#include "es1371.h"

int audio_start(const char *cmdline);
int audio_wanted(int nominal);
void audio_put_stereo(const int16_t *lr, int n);

#define SB_BASE 0x220
#define MPU_BASE 0x330
#define GUS_BASE 0x240                      /* ULTRASND=240,3,3,7,7 */
#define TICKS_PER_RENDER 4                  /* 250 Hz */

static int sound_on, sb_ready;

void sound_init(void)
{
    extern u32 fpu_present;
    if (!fpu_present) { kprintf("sound: off (the FM synth's set-up needs an x87)\n"); return; }
    opl_init(48000);
    dsp_init(SB_BASE);
    mpu_init(MPU_BASE);
    sb_out_init(5, 1);
    if (strstr(cmdline, "sb16=1")) dsp_set_sb16(1);
    const char *g = strstr(cmdline, "gus=");
    if (!g || strncmp(g + 4, "off", 3)) {
        u16 gb = GUS_BASE;
        if (g && g[4] == '2' && g[5] >= '1' && g[5] <= '6' && g[6] == '0') gb = (u16)(0x200 + (g[5] - '0') * 0x10);
        gus_init(gb, 7, 3);
        kprintf("sound: Gravis UltraSound at %xh, IRQ 7, DMA 3\n", gb);
    }
    sb_ready = 1;
    if (strstr(cmdline, "audio=off")) { kprintf("sound: off\n"); return; }
    sound_on = audio_start(cmdline);
    if (!sound_on) kprintf("sound: no sound card found\n");
}

/* INT 2Fh AX=5642h (VMSB.COM): BX = 0 ask, 2 SB Pro, 16 SB16. Returns AX = 2 or 16. */
int sound_sb_api(int bx)
{
    if (!sb_ready) return 0;
    if (bx == 2 || bx == 16) {
        rlock_take(&sound_lock);
        dsp_set_sb16(bx == 16);
        rlock_drop(&sound_lock);
        kprintf("SB: now a Sound Blaster %s\n", bx == 16 ? "16 (DSP 4.05)" : "Pro (DSP 3.02)");
    }
    return dsp.sb16 ? 16 : 2;
}

/* sblog: the first 3000 accesses to the Sound Blaster (DSP, mixer, OPL),
   the DMA controller and the IRQ, a run of the same one counted, to see
   what a driver (Windows') does with the card and where it gives up. */
int vpic_masked(int irq);
static int sblog = -1, sblog_n;
static u16 sbl_port; static u8 sbl_val, sbl_wr; static u32 sbl_rep;
static void sbl_flush(void)
{
    if (sbl_rep > 1) kprintf("sblog:   ... the same %u times\n", sbl_rep);
    sbl_rep = 0;
}
static void sbl(u16 port, int write, u8 v)
{
    if (sblog < 0) sblog = strstr(cmdline, "sblog") != 0;
    if (!sblog || sblog_n >= 3000) return;
    if (sbl_rep && port == sbl_port && v == sbl_val && write == sbl_wr) { sbl_rep++; return; }
    sbl_flush();
    sbl_port = port; sbl_val = v; sbl_wr = (u8)write; sbl_rep = 1;
    sblog_n++;
    kprintf("sblog: %s %03x %02x%s\n", write ? "out" : "in ", port, v, sblog_n == 3000 ? " (the last)" : "");
}

static void check_irq(void)
{
    if (sb_take_irq()) {
        vpic_raise(sb_irq_line());
        if (sblog > 0 && sblog_n < 3000) {
            sbl_flush();
            sblog_n++;
            kprintf("sblog: IRQ %d raised (%s on the guest's PIC, its vectors at %02xh)\n", sb_irq_line(),
                    vpic_masked(sb_irq_line()) ? "masked" : "unmasked", vpic_base0());
        }
    }
    if (gus_take_irq()) vpic_raise(gus_irq_line());
    if (es_take_irq()) vpic_raise(es_irq_line());   /* the AudioPCI (es1371.c) */
}

static int sound_port_(u16 port, int write, u8 *v)
{
    if (dsp_owns(port)) {
        if (write) dsp_out(port, *v); else *v = dsp_in(port);
        if (debug_level >= 4) kprintf("SB %s %03x %02x\n", write ? "out" : "in ", port, *v);
        sbl(port, write, *v);
        check_irq();
        return 1;
    }
    if (mpu_owns(port)) {
        if (write) mpu_out(port, *v); else *v = mpu_in(port);
        return 1;
    }
    if (gus_owns(port)) {
        if (write) gus_out(port, *v); else *v = gus_in(port);
        if (debug_level >= 4) kprintf("GUS %s %03x %02x\n", write ? "out" : "in ", port, *v);
        check_irq();
        return 1;
    }
    if (dma_owns(port)) {
        if (write) { dma_out(port, *v); gus_dma_poll(); check_irq(); } else *v = dma_in(port);
        sbl(port, write, *v);
        return 1;
    }
    return 0;
}

int sound_port(u16 port, int write, u8 *v)
{
    if (!sb_ready) return 0;
    rlock_take(&sound_lock);
    int r = sound_port_(port, write, v);
    rlock_drop(&sound_lock);
    return r;
}

void cdaudio_mix(int16_t *buf, int n);       /* cd.c: CD audio, mixed in (buf 0: just advance) */

/* Ctrl+Shift+F2: play through the next output found at boot (speakers, HDMI,
   another card ...). The key only asks; the switch is made at the start of
   the next sound tick, between two renders. */
int audio_out_count(void);
int audio_out_current(void);
const char *audio_out_name(int i);
int audio_out_select(int i);
int audio_out_find(int sel);
int audio_out_pick(int i);
int audio_out_list(char (*names)[64], int max, int *cur);
static volatile int switch_req;

/* VMSB OUT: INT 2Fh AX=5642h BX=8 asks the same way, and BX=7 (which lists
   them too) says how it went: 0 done, 1 not yet, 2 it wouldn't start. */
static volatile int pick_req, pick_state;            /* pick_req: the output + 1 */
int sound_out_list(char (*names)[64], int max, int *cur, int *state)
{
    *state = pick_state;
    return audio_out_list(names, max, cur);
}
int sound_out_pick(int sel)
{
    int i = audio_out_find(sel);
    if (i < 0) return 0;
    pick_state = 1;
    pick_req = i + 1;
    return 1;
}
static void pick_output(int i)
{
    int ok = audio_out_pick(i);
    kprintf(ok ? "sound: output %d: %s (VMSB)\n" : "sound: output %d wouldn't start: %s (VMSB)\n", i + 1, audio_out_name(i));
    pick_state = ok ? 0 : 2;
}

void sound_next_output(void) { switch_req = 1; }

/* A graphics driver module lit an HDMI/DP port: look for its audio output
   at the next sound tick (audio.cpp: audio_rescan_now). */
int audio_rescan_now(void);
static volatile int rescan_req;
int audio_rescan(void) { rescan_req = 1; return sound_on ? audio_out_count() : 0; }

/* A graphics driver module moved vmdos to its card's monitor: the sound goes
   with it (vmd_kapi.audio_use), at the next sound tick, after a rescan. */
int audio_out_hdmi_of(int bus, int dev, int fn);
static volatile int use_req;                     /* 1: use_pci's, 2: back */
static struct vmd_pci use_pci;
void audio_use(const struct vmd_pci *hda)
{
    if (hda) use_pci = *hda;
    __asm__ volatile("" ::: "memory");
    use_req = hda ? 1 : 2;
}
static void use_output(int req)
{
    static int before = -1;
    char msg[64];
    int cur = audio_out_current(), i = req == 1 ? audio_out_hdmi_of(use_pci.bus, use_pci.dev, use_pci.fn) : before;
    if (req == 2) before = -1;
    if (i < 0) {
        if (req == 1) { kprintf("sound: no HDMI output on %02x:%02x.%x to switch to\n", use_pci.bus, use_pci.dev, use_pci.fn); video_osd("No HDMI sound on this card"); }
        return;
    }
    if (i == cur) return;
    if (!audio_out_select(i)) { video_osd("The HDMI sound output wouldn't start"); return; }
    if (req == 1) before = cur;
    snprintf(msg, sizeof msg, "%d/%d %s", i + 1, audio_out_count(), audio_out_name(i));
    video_osd(msg);
    kprintf("sound: output %d of %d: %s (with the screen)\n", i + 1, audio_out_count(), audio_out_name(i));
}

/* Ctrl+Shift+F3 / F4: volume down / up 10 %, F5: mute on and off (the
   samples are scaled on their way to the card; see audio.cpp). */
int audio_vol(void);
int audio_is_muted(void);
void audio_vol_set(int v);
void audio_mute_set(int m);
void sound_volume_key(int k)
{
    char msg[32];
    if (k == 0) audio_mute_set(!audio_is_muted());
    else { audio_vol_set((audio_vol() + 5) / 10 * 10 + k * 10); audio_mute_set(0); }
    if (audio_is_muted()) snprintf(msg, sizeof msg, "Sound muted");
    else snprintf(msg, sizeof msg, "Volume %d%%", audio_vol());
    video_osd(msg);
}

static void switch_output(void)
{
    char msg[64];
    int n = sound_on ? audio_out_count() : 0;
    if (n < 2) {
        snprintf(msg, sizeof msg, n ? "Only output: %s" : "No sound output", n ? audio_out_name(0) : "");
        video_osd(msg);
        return;
    }
    int cur = audio_out_current();
    for (int k = 1; k < n; k++) {                         /* the next one that starts */
        int i = (cur + k) % n;
        if (audio_out_pick(i)) {
            snprintf(msg, sizeof msg, "%d/%d %s", i + 1, n, audio_out_name(i));
            video_osd(msg);
            kprintf("sound: output %d of %d: %s\n", i + 1, n, audio_out_name(i));
            return;
        }
    }
    video_osd("No other output would start");
}

/* Every TICKS_PER_RENDER ticks: render the time that has passed. By the
   tick count, not by calls, so ticks counted in arrears (tick_poll, after a
   long stretch with interrupts off) are made up here too. On the helper
   CPU, a render the guest's port access holds up is made up the same way,
   and the IRQ goes to the virtual PIC from the boot CPU (sound_irq_poll). */
void sound_tick(void)
{
    static u32 last;
    if (switch_req) { switch_req = 0; switch_output(); }
    if (pick_req) { int p = pick_req; pick_req = 0; pick_output(p - 1); }
    if (rescan_req) {
        rescan_req = 0;
        if (sb_ready && !strstr(cmdline, "audio=off")) {
            int on = audio_rescan_now();
            if (on && !sound_on) kprintf("sound: on (an output appeared)\n");
            sound_on |= on;
        }
    }
    if (use_req) { int q = use_req; use_req = 0; if (sound_on) use_output(q); }
    u32 el = ticks - last;
    if (el < TICKS_PER_RENDER) return;
    if (!rlock_try(&sound_lock)) return;
    last = ticks;
    if (el > 40) el = 40;                          /* a long stall: no point making it all up */
    int nominal = (int)(48000 / TICK_HZ * el);
    if (!sb_ready) { cdaudio_mix(0, nominal); rlock_drop(&sound_lock); return; }
    static int16_t buf[2 * 2048];
    int n = sound_on ? audio_wanted(nominal) : nominal;
    if (n > 2048) n = 2048;
    if (n > 0) {
        sb_render_span((last - el) * PIT_PER_TICK, last * PIT_PER_TICK);   /* direct DAC timing */
        sb_render(buf, n);
        es_render(buf, n);
        cdaudio_mix(buf, n);
    }
    if (!smp_on_ap()) check_irq();
    rlock_drop(&sound_lock);
    if (n > 0 && sound_on) audio_put_stereo(buf, n);
}

void sound_irq_poll(void)
{
    if (!sb_ready || !rlock_try(&sound_lock)) return;
    check_irq();
    rlock_drop(&sound_lock);
}
