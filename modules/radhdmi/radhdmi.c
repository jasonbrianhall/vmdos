/* RADHDMI.VMD: HDMI on AMD Radeon graphics: the picture and its sound.

   As NVHDMI does for NVIDIA cards: the firmware (UEFI GOP) lights the
   monitor and vmdos draws in its framebuffer; this module does what
   Linux's amdgpu (display/dc) does for sound after a mode set, on the mode
   the firmware set, for every HDMI monitor lit:

     link       which DIGs (digital encoders) are on with TMDS, the timing
                generator (OTG) each shows; its pixel clock from the frame
                rate, measured: the picture itself is not touched
     DDC        the monitors' EDIDs, on the DDC pins: the sound formats
     HDMI       the link in HDMI mode if it was in DVI's, General Control
                packet, clock regeneration (ACR), InfoFrames
     audio      the audio endpoint (a codec pin) told what the monitor is
                and that it's there, the audio clock, samples on; then
                vmdos's HD Audio code looks again (vmd_kapi.audio_rescan)
                and the monitor is one more output (Ctrl+Shift+F2)

   It doesn't light a port the firmware left dark.

     DCN 1.0, 2.0, 2.1      Ryzen 2000G..5000G and their laptops, RX 5000
     DCN 3.0, 3.1.x         RX 6000, Ryzen 6000/7000, Steam Deck
     DCN 3.1.4, 3.2         Ryzen 7040/8040, RX 7000
   and the display engine before it, whose encoders and audio are the same
   ones at other addresses, and whose scaler is another (not yet tried on a
   real card):
     DCE 8                  HD 7790, R7 260, R9 290/390; A-series of 2014, Athlon 5350
     DCE 10, 11             R9 285/380, Fury; A-series of 2015-17
     DCE 11.2               RX 400/500
     DCE 12                 RX Vega, Radeon VII
   Older ones (DCE 6: HD 7000, R9 270/280) have their registers elsewhere.

   VMMOD LOAD radhdmi       load it: sound on every HDMI monitor lit
   VMMOD radhdmi            what it found and did
   VMMOD radhdmi on [port=N] [force] [auto]
                            again: with the EDID from DDC port N (1..);
                            force: stereo sound without an EDID; auto
                            forgets both
   VMMOD radhdmi on norestart
                            without turning the port off and on: a port the
                            firmware lit in DVI mode is restarted in HDMI
                            mode (black for a moment), which sound needs
   VMMOD radhdmi off        sound off, the link as the firmware left it
   VMMOD radhdmi screen     vmdos onto this card's monitor, when it booted on
                            another card's; screen off: back
   VMMOD radhdmi regs       the registers it uses, as they read now
   VMMOD radhdmi planes     the same for the picture's path and its scaler
   VMMOD radhdmi colortest  wrong colors on purpose, on and off: a monitor that
                            shows them gets the packets, sound's among them
   VMMOD radhdmi report     both into the kernel log (DMESG > file)

   scale=gpu (Ctrl+Shift+F8's "GPU scaling") uses the card's scaler while
   vmdos is on this card.

   It can be loaded together with NVHDMI and HSWHDMI: each keeps to its own
   maker's cards. Registers and sequences: Linux v6 amdgpu, display/dc
   (dce/dce_audio.c, dio/dcn10, dcn20, dcn30 stream encoders, dcn30_afmt.c,
   dcn30_vpg.c, dcn31_vpg.c, gpio/hw_ddc.c) and include/asic_reg/dcn. Every
   step goes to the kernel log (DMESG). */
#include "../vmdlib.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

/* ------------------------------------------------------------ registers */
/* Dword offsets, as in Linux's dcn_*_offset.h; the display block's two
   segments sit at the same place in every chip here (*_ip_offset.h). */
#define SEG1(o)                 (0x00C0u + (o))
#define SEG2(o)                 (0x34C0u + (o))

#define OTG(i, o)               otg_reg((u32)(i), o)    /* (DCE's CRTC the same way) */
#define OTG_H_TOTAL             0x1B2A
#define OTG_H_BLANK             0x1B2B              /* start 14:0, end 30:16 */
#define OTG_V_TOTAL             0x1B2F
#define OTG_V_BLANK             0x1B36
#define OTG_CONTROL             0x1B41              /* bit 0: on */
#define OTG_FRAME_COUNT         0x1B4C

#define DCCG_AUDIO_DTO_SOURCE   SEG1(0xAB)          /* 2:0 the OTG, 6:4 which DTO */
#define DCCG_AUDIO_DTO0_PHASE   SEG1(0xAC)
#define DCCG_AUDIO_DTO0_MODULE  SEG1(0xAD)

#define AZ_INDEX(e)             (D ? D->az + D->azstep * (u32)(e) : SEG2(0x386u + 6u * (u32)(e)))   /* audio endpoint e: a codec pin */
#define AZ_DATA(e)              (AZ_INDEX(e) + 1)
#define AZ_SIZE_RATES           (D ? D->azrates : SEG2(0x40B))
#define AZ_POWER_STATES         (AZ_SIZE_RATES + 2)
#define  AZI_SPEAKERS           0x25
#define   SPK_HDMI              (1u << 16)
#define   SPK_DP                (1u << 17)
#define  AZI_DESCRIPTOR0        0x28                /* 14 of them, by sound format */
#define  AZI_HBR                0x38
#define  AZI_SINK_INFO0         0x3A                /* 0: ids, 1: name length, 2, 3: port, 4..8: name */
#define  AZI_HOT_PLUG           0x54
#define   HP_CLOCK_ON           (1u << 0)           /* its clock gating off */
#define   HP_AUDIO_ENABLED      (1u << 31)          /* the monitor is there */
#define  AZI_CONFIG_DEFAULT     0x56                /* 31:30 = 1: not connected */

#define DDC(p, r)               ((D ? D->ddc : SEG2(0x28D0u)) + 4u * (u32)(p) + (r))   /* clock bit 0, data bit 8 */
#define  DDC_MASK               0                   /* 1: the pin is ours */
#define   DDC_PULLDOWN          (1u << 4 | 1u << 12)
#define   DDC_AUX_MODE          (1u << 16)          /* the pad is DisplayPort's AUX */
#define  DDC_A                  1
#define  DDC_EN                 2                   /* 1: pull it low */
#define  DDC_Y                  3                   /* what the line is */
#define  DDC_SCL                (1u << 0)
#define  DDC_SDA                (1u << 8)
#define DIO_MEM_STATUS          SEG2(0x1EDD)        /* the encoders' memories: their state */
#define DIO_MEM_CTRL            SEG2(0x1EDE)        /* 0: all on (HDMI's, which the sound packets go through) */
#define DIO_MEM_STATUS1         SEG2(0x1EF0)        /* DCN 1, 2: 10, 8 .. 0: the audio formatters' */
#define PHY_AUX_CNTL            SEG2(0x28FF)        /* AUXn_PAD_RXSEL: 2 bits each from bit 10 */
#define DDC_PORTS               6

#define MODE_DVI                2                   /* DIG_BE_CNTL 18:16 */
#define MODE_HDMI               3

/* What a DIG has, for DIG 0; 100h apart. */
struct layout {
    u16 fe, be, hdmi, vbi, info0, info1, gen0, gen1, gc, db, apkt, acrp, acr, afmt;
    u16 src, pkt, pkt2, cs0, cs1, cs2, ainfo;       /* AFMT: the audio formatter */
    u16 amem;                                       /* its memory's power, 0: none */
    u16 vpg;                                        /* DCN 3: the packet generator; 0: packets in the AFMT */
    u16 ctl;                                        /* TMDS_CTL_BITS, the back end's: bit 0 CTL0 */
};
static const struct layout dcn1 = {
    0x2068, 0x20AF, 0x2071, 0x2075, 0x2076, 0x2077, 0x2078, 0x2095, 0x207B, 0x2088, 0x2073, 0x2074, 0x2096, 0x20E6,
    0x20AD, 0x20AA, 0x207C, 0x20A0, 0x20A1, 0x20A7, 0x20AC, 0, 0, 0x20DA };
static const struct layout dcn30 = {
    0x208B, 0x20B0, 0x2093, 0x2097, 0x2098, 0x2099, 0x209A, 0x209E, 0x209D, 0x20A6, 0x2095, 0x2096, 0x20A7, 0x20AF,
    0x2085, 0x2082, 0x2075, 0x2078, 0x2079, 0x207F, 0x2083, 0x2087, 0x2068, 0x20DE };
static const struct layout dcn32 = {
    0x208B, 0x20B1, 0x2094, 0x2098, 0x2099, 0x209A, 0x209B, 0x209F, 0x209E, 0x20A7, 0x2096, 0x2097, 0x20A8, 0x20B0,
    0x2085, 0x2082, 0x2075, 0x2078, 0x2079, 0x207F, 0x2083, 0x2087, 0x2068, 0x20DF };
/* DCE 8 has them in another order (from its DIG 0's start); 10 on, dcn1's */
static const struct layout dce8 = {
    0x00, 0x50, 0x0C, 0x10, 0x11, 0x12, 0x13, 0x30, 0x16, 0, 0x0E, 0x0F, 0x37, 0,
    0x4F, 0x4B, 0x17, 0x41, 0x42, 0x48, 0x4D, 0, 0, 0x83 };
#define AFMT_AVI_INFO0          (L == &dce8 ? 0x21 : 0x2086)    /* DCE: the AVI InfoFrame's own registers, 4 of them */
#define  AVI_SEND               3u                  /* INFOFRAME_CONTROL0: send it, in every frame */

/* DCE: where the blocks are (dce_*_d.h; DCE 12's in segment 2). A pipe's
   registers (surface, scaler, CRTC) are pipe[i] further on. */
struct dce {
    u8 major, minor, v12, noclock;                  /* noclock: no AFMT_CNTL, the formatter's clock always on */
    u32 dig; u16 digs[7], pipe[6];
    u16 az, azstep, azrates, azgate; u32 ddc, fbloc;    /* the audio endpoints, the DDC pins, where video memory is */
};
#define DIGS10  { 0, 0x100, 0x200, 0x300, 0x400, 0x500, 0xA00 }
#define PIPES10 { 0, 0x200, 0x400, 0x2600, 0x2800, 0x2A00 }
static const struct dce d8   = { 8, 0, 0, 1, 0x1C00, { 0, 0x300, 0x2600, 0x2900, 0x2C00, 0x2F00, 0x3200 }, { 0, 0x300, 0x2600, 0x2900, 0x2C00, 0x2F00 },
                                 0x1780, 6, 0x17D8, 0x17B9, 0x194C, 0x809 };
static const struct dce d10  = { 10, 0, 0, 1, 0x4A00 - 0x2068, DIGS10, PIPES10, 0x17A8, 4, 0x182D, 0x17E4, 0x4868, 0x809 };
static const struct dce d11  = { 11, 0, 0, 0, 0x4A00 - 0x2068, DIGS10, PIPES10, 0x17A8, 4, 0x182D, 0x17E4, 0x4868, 0x809 };
static const struct dce d112 = { 11, 2, 0, 0, 0x4A00 - 0x2068, DIGS10, PIPES10, 0x17A8, 4, 0x182D, 0x17E4, 0x4868, 0x809 };
static const struct dce d12  = { 12, 0, 1, 0, SEG2(0x187E) - 0x2068, { 0, 0x100, 0x200, 0x300, 0x400, 0x500, 0x600 }, { 0, 0x200, 0x400, 0x600, 0x800, 0xA00 },
                                 SEG2(0x480), 6, SEG2(0x505), SEG2(0x4BC), SEG2(0x20E6), SEG2(0x126) };

/* DCN 1 and 2: generic packets in the AFMT */
#define AFMT_VBI                0x20AB              /* 31:28 the packet's index */
#define AFMT_VBI1               0x20E7
#define AFMT_GENERIC_HDR        0x208C              /* and 8 dwords of content */
/* DCN 3: in the VPG */
#define VPG_INDEX               0
#define VPG_DATA                1
#define VPG_IMMEDIATE           3
#define VPG_STATUS              4
#define VPG_MEM                 5

struct chip { const char *name; u8 major, minor, digs, ddcs; const struct layout *l; u16 ids[24]; const struct dce *d; };   /* how many DIGs, DDC ports; DCE is as DCN 1 where d isn't asked */
/* Linux: amdgpu_drv.c's table; from Ryzen 7000 and RX 7000 on, by what each id is */
static const struct chip chips[] = {
    { "Raven/Picasso",       1, 0, 6, 6, &dcn1, { 0x15DD, 0x15D8 } },
    { "Navi 10/14",          2, 0, 6, 6, &dcn1, { 0x7310, 0x7312, 0x7318, 0x7319, 0x731A, 0x731B, 0x731E, 0x731F, 0x7340, 0x7341, 0x7347, 0x734F, 0x7360, 0x7362 } },
    { "Renoir/Cezanne",      2, 1, 5, 5, &dcn1, { 0x1636, 0x1638, 0x164C, 0x15E7 } },
    { "Navi 21",             3, 0, 6, 6, &dcn30, { 0x73A0, 0x73A1, 0x73A2, 0x73A3, 0x73A5, 0x73A8, 0x73A9, 0x73AB, 0x73AC, 0x73AD, 0x73AE, 0x73AF, 0x73BF } },
    { "Navi 22",             3, 0, 6, 6, &dcn30, { 0x73C0, 0x73C1, 0x73C3, 0x73DA, 0x73DB, 0x73DC, 0x73DD, 0x73DE, 0x73DF } },
    { "Navi 23",             3, 0, 5, 5, &dcn30, { 0x73E0, 0x73E1, 0x73E2, 0x73E3, 0x73E8, 0x73E9, 0x73EA, 0x73EB, 0x73EC, 0x73ED, 0x73EF, 0x73FF } },
    { "Navi 24",             3, 0, 2, 2, &dcn30, { 0x7420, 0x7421, 0x7422, 0x7423, 0x7424, 0x743F } },
    { "Van Gogh",            3, 0, 4, 4, &dcn30, { 0x163F } },
    { "Rembrandt",           3, 1, 5, 5, &dcn30, { 0x164D, 0x1681 } },
    { "Raphael/Mendocino",   3, 1, 5, 5, &dcn30, { 0x164E, 0x13C0, 0x1506 } },
    { "Phoenix",             3, 1, 5, 5, &dcn32, { 0x15BF, 0x15C8, 0x1900, 0x1901 } },
    { "Navi 31/32/33",       3, 2, 5, 5, &dcn32, { 0x744C, 0x7448, 0x745E, 0x7470, 0x747E, 0x7480, 0x7483, 0x7489, 0x7499 } },
    { "Bonaire",             1, 0, 6, 6, &dce8, { 0x6640, 0x6641, 0x6646, 0x6647, 0x6649, 0x6650, 0x6651, 0x6658, 0x665C, 0x665D, 0x665F }, &d8 },
    { "Hawaii",              1, 0, 6, 6, &dce8, { 0x67A0, 0x67A1, 0x67A2, 0x67A8, 0x67A9, 0x67AA, 0x67B0, 0x67B1, 0x67B8, 0x67B9, 0x67BA, 0x67BE }, &d8 },
    { "Kaveri",              1, 0, 7, 6, &dce8, { 0x1304, 0x1305, 0x1306, 0x1307, 0x1309, 0x130A, 0x130B, 0x130C, 0x130D, 0x130E, 0x130F, 0x1310,
                                                  0x1311, 0x1312, 0x1313, 0x1315, 0x1316, 0x1317, 0x1318, 0x131B, 0x131C, 0x131D }, &d8 },
    { "Kabini",              1, 0, 6, 6, &dce8, { 0x9830, 0x9831, 0x9832, 0x9833, 0x9834, 0x9835, 0x9836, 0x9837, 0x9838, 0x9839, 0x983A, 0x983B,
                                                  0x983C, 0x983D, 0x983E, 0x983F }, &d8 },
    { "Mullins",             1, 0, 6, 6, &dce8, { 0x9850, 0x9851, 0x9852, 0x9853, 0x9854, 0x9855, 0x9856, 0x9857, 0x9858, 0x9859, 0x985A, 0x985B,
                                                  0x985C, 0x985D, 0x985E, 0x985F }, &d8 },
    { "Tonga",               1, 0, 7, 6, &dcn1, { 0x6920, 0x6921, 0x6928, 0x6929, 0x692B, 0x692F, 0x6930, 0x6938, 0x6939 }, &d10 },
    { "Fiji",                1, 0, 7, 6, &dcn1, { 0x7300, 0x730F }, &d10 },
    { "Carrizo",             1, 0, 7, 6, &dcn1, { 0x9870, 0x9874, 0x9875, 0x9876, 0x9877 }, &d11 },
    { "Stoney",              1, 0, 7, 6, &dcn1, { 0x98E4 }, &d11 },
    { "Polaris 10/20/30",    1, 0, 6, 6, &dcn1, { 0x67C0, 0x67C1, 0x67C2, 0x67C4, 0x67C7, 0x67C8, 0x67C9, 0x67CA, 0x67CC, 0x67CF, 0x67D0, 0x67DF, 0x6FDF }, &d112 },
    { "Polaris 11/21",       1, 0, 5, 5, &dcn1, { 0x67E0, 0x67E1, 0x67E3, 0x67E7, 0x67E8, 0x67E9, 0x67EB, 0x67EF, 0x67FF }, &d112 },
    { "Polaris 12",          1, 0, 5, 5, &dcn1, { 0x6980, 0x6981, 0x6985, 0x6986, 0x6987, 0x6995, 0x6997, 0x699F }, &d112 },
    { "Vega M",              1, 0, 6, 6, &dcn1, { 0x694C, 0x694E, 0x694F }, &d112 },
    { "Vega 10",             1, 0, 6, 6, &dcn1, { 0x6860, 0x6861, 0x6862, 0x6863, 0x6864, 0x6867, 0x6868, 0x6869, 0x686A, 0x686B, 0x686C, 0x686D, 0x686E, 0x686F, 0x687F }, &d12 },
    { "Vega 12",             1, 0, 6, 6, &dcn1, { 0x69A0, 0x69A1, 0x69A2, 0x69A3, 0x69AF }, &d12 },
    { "Vega 20",             1, 0, 6, 6, &dcn1, { 0x66A0, 0x66A1, 0x66A2, 0x66A3, 0x66A4, 0x66A7, 0x66AF }, &d12 },
};

/* --------------------------------------------------------------- state */
static volatile u8 *mmio;
static struct vmd_pci gpu;
static u16 gpu_dev;
static const struct chip *C;
static const struct layout *L;
static const struct dce *D;                         /* 0: DCN */

struct mode { u32 clock; u16 hdisp, htot, vdisp, vtot; u8 vic; };   /* clock: kHz */
struct sink {
    int found, hdmi, audio, qs;
    char name[14];
    u8 ids[4], speakers, sad[3];                    /* manufacturer, product; the PCM format's descriptor */
    struct mode dtd[12];                            /* its detailed timings, the preferred one first */
    int ndtd;
};
struct link {                                       /* a DIG lit with TMDS */
    int be, fe, otg, hpd, dvi;                      /* back end (the connector's), front end, timing, hot plug pin */
    struct mode m;
    int hz_seen;                                    /* measured, 0: couldn't */
    int port;                                       /* its DDC port, -1: not found */
    struct sink s;
    int ep, on;                                     /* audio endpoint; sound on, by us */
    int our_avi;
    u32 fw_be, fw_hdmi, fw_gen0, fw_gen1, fw_vbi, fw_db, fw_apkt, fw_acrp, fw_info0, fw_ctl;    /* as the firmware left them */
};
static struct link links[6];
static int nlinks;
static struct sink sinks[DDC_PORTS];                /* what answers on each DDC port */

static int want_port = -1, want_force, want_restart = 1;

/* the log, for VMMOD radhdmi (and the kernel log) */
static char logbuf[1800];
static unsigned loglen;

static void say(const char *fmt, ...)
{
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if ((!strncmp(line, "OTG ", 4) || !strncmp(line, "GPU scaling: ", 13)) && strstr(logbuf, line)) return;   /* said already: at every mode change */
    printf("radhdmi: %s\n", line);
    unsigned l = strlen(line);
    while (loglen + l + 2 > sizeof logbuf) {        /* drop the oldest lines */
        char *nl = strchr(logbuf, '\n');
        if (!nl) { loglen = 0; break; }
        unsigned cut = (unsigned)(nl + 1 - logbuf);
        memmove(logbuf, logbuf + cut, loglen - cut);
        loglen -= cut;
    }
    memcpy(logbuf + loglen, line, l);
    loglen += l;
    logbuf[loglen++] = '\n';
    logbuf[loglen] = 0;
}

#ifdef RADHDMI_TEST                    /* tests/radhdmi: a fake card (byte offsets) */
u32 test_rd(u32 r);
void test_wr(u32 r, u32 v);
static inline u32 rd(u32 r) { return test_rd(r * 4); }
static inline void wr(u32 r, u32 v) { test_wr(r * 4, v); }
#else
static inline u32 rd(u32 r) { return ((volatile u32 *)mmio)[r]; }
static inline void wr(u32 r, u32 v) { ((volatile u32 *)mmio)[r] = v; }
#endif
static inline void mask(u32 r, u32 m, u32 v) { wr(r, (rd(r) & ~m) | v); }
#define DIG(i, r)               DIGX(i, L->r)
#define DIGX(i, o)              (D ? D->dig + D->digs[i] + (o) : SEG2(o) + 0x100u * (u32)(i))

/* DCE: register o (as DCE 8 to 11 number it) of pipe i */
static u32 dreg(u32 i, u32 o)
{
    if (D->v12)                                     /* the same registers, a few gaps closed or opened */
        o = SEG2(0) + o - (o >= 0x1B80 || (o >= 0x1B5C && o <= 0x1B5F) ? 0x14AD : o == 0x1B53 ? 0x14A8 : o == 0x1B73 ? 0x14A7 : 0x14A6);
    return o + D->pipe[i];
}
static u32 otg_reg(u32 i, u32 o)
{
    if (!D) return SEG2(o) + 0x80u * i;
    if (i > 5) i = 5;
    return dreg(i, o == OTG_H_TOTAL ? 0x1B80 : o == OTG_H_BLANK ? 0x1B81 : o == OTG_V_TOTAL ? 0x1B87 : o == OTG_V_BLANK ? 0x1B8D :
                   o == OTG_CONTROL ? 0x1B9C : 0x1BA6);     /* the last: the frame counter */
}
static const char *engine(void)                     /* "DCN 2.1", "DCE 11.2" */
{
    static char b[12];
    snprintf(b, sizeof b, D ? "DCE %u.%u" : "DCN %u.%u", D ? D->major : C->major, D ? D->minor : C->minor);
    return b;
}

static u32 az_rd(int e, u32 i) { wr(AZ_INDEX(e), i); return rd(AZ_DATA(e)); }
static void az_wr(int e, u32 i, u32 v) { wr(AZ_INDEX(e), i); wr(AZ_DATA(e), v); }

#define KAPI_HAS(field) (K->size >= offsetof(struct vmd_kapi, field) + sizeof(void *))

/* a refusal: the log, and the note on the screen */
static void no(const char *why)
{
    say("GPU scaling: %s", why);
    if (KAPI_HAS(scaler_why)) K->scaler_why(why);
}
/* text with line ends (regs, planes) to the kernel log */
static void log_text(char *t)
{
    while (*t) {
        char *e = t;
        while (*e && *e != '\r' && *e != '\n') e++;
        char c = *e;
        *e = 0;
        if (*t) printf("radhdmi: " "%s\n", t);
        if (!c) return;
        t = e + 1;
    }
}

/* ----------------------------------------------------------- DDC (I2C) */
/* Linux: hw_ddc.c's I2C mode and the pins as hw_gpio.c's "fast output": A
   grounded, EN = 1 pulls the line low, 0 lets it go; Y reads it */
static int ddc;

static void line(u32 pin, int v) { mask(DDC(ddc, DDC_EN), pin, v ? 0 : pin); }
static int scl_up(void)
{
    line(DDC_SCL, 1);
    for (int i = 0; i < 2200; i++) {                /* the monitor may hold it: at most 2.2 ms */
        udelay(1);
        if (rd(DDC(ddc, DDC_Y)) & DDC_SCL) return 0;
    }
    return -1;
}
static int i2c_start(void)
{
    int e = 0;
    if ((rd(DDC(ddc, DDC_Y)) & (DDC_SCL | DDC_SDA)) != (DDC_SCL | DDC_SDA)) {   /* also a repeated start */
        line(DDC_SCL, 0);
        line(DDC_SDA, 1);
        udelay(2);
        e = scl_up();
        udelay(5);
    }
    line(DDC_SDA, 0); udelay(5);
    line(DDC_SCL, 0); udelay(5);
    return e;
}
static void i2c_stop(void)
{
    line(DDC_SCL, 0); line(DDC_SDA, 0); udelay(2);
    line(DDC_SCL, 1); udelay(5);
    line(DDC_SDA, 1); udelay(5);
}
static int i2c_bit(int out)                         /* one clock: drive out (1 lets go), what the line was */
{
    line(DDC_SDA, out); udelay(2);
    if (scl_up()) return -1;
    udelay(5);
    int v = !!(rd(DDC(ddc, DDC_Y)) & DDC_SDA);
    line(DDC_SCL, 0); udelay(5);
    return v;
}
static int i2c_put(u8 b)
{
    for (int i = 7; i >= 0; i--) if (i2c_bit((b >> i) & 1) < 0) return -1;
    return i2c_bit(1) ? -1 : 0;                     /* acknowledged: low */
}
static int i2c_get(u8 *b, int last)
{
    *b = 0;
    for (int i = 7; i >= 0; i--) { int v = i2c_bit(1); if (v < 0) return -1; *b |= (u8)(v << i); }
    return i2c_bit(last) < 0 ? -1 : 0;
}
static int edid_block(int n, u8 *buf)
{
    for (int attempt = 0; attempt < 3; attempt++) {
        int e = 0;
        if (n >= 2) e = i2c_start() || i2c_put(0x60) || i2c_put((u8)(n >> 1));   /* E-DDC segment */
        if (!e) e = i2c_start() || i2c_put(0xA0) || i2c_put((u8)((n & 1) << 7)) || i2c_start() || i2c_put(0xA1);
        for (int i = 0; i < 128 && !e; i++) e = i2c_get(buf + i, i == 127);
        i2c_stop();
        u8 s = 0;
        for (int i = 0; i < 128; i++) s += buf[i];
        if (!e && !s) return 0;
    }
    return -1;
}

/* ---------------------------------------------------------------- EDID */
#define MAXBLK 4
static u8 edid[MAXBLK * 128];

/* The monitor on DDC port p into edid: its blocks, 0: none answers */
static int read_edid(int p)
{
    ddc = p;
    u32 m = rd(DDC(p, DDC_MASK)), a = rd(DDC(p, DDC_A)), en = rd(DDC(p, DDC_EN)), phy = 0;
    int rxsel = C->major > 2 || C->minor;           /* DCN 2.1 on */
    if (m == 0xFFFFFFFF) return 0;
    if (rxsel) { phy = rd(PHY_AUX_CNTL); mask(PHY_AUX_CNTL, 3u << (10 + 2 * p), 1u << (10 + 2 * p)); }
    wr(DDC(p, DDC_MASK), (m & ~DDC_AUX_MODE) | DDC_PULLDOWN);
    if (m & DDC_AUX_MODE) mdelay(3);                /* the pad discharged after the AUX's levels */
    mask(DDC(p, DDC_A), DDC_SCL | DDC_SDA, 0);
    mask(DDC(p, DDC_EN), DDC_SCL | DDC_SDA, 0);
    mask(DDC(p, DDC_MASK), DDC_SCL | DDC_SDA, DDC_SCL | DDC_SDA);
    udelay(20);
    memset(edid, 0, sizeof edid);
    int n = 0;
    if (!edid_block(0, edid) && !memcmp(edid, "\x00\xFF\xFF\xFF\xFF\xFF\xFF\x00", 8)) {
        int all = edid[126] + 1;
        if (all > MAXBLK) all = MAXBLK;
        for (n = 1; n < all && !edid_block(n, edid + n * 128); n++) {}
    }
    wr(DDC(p, DDC_EN), en);
    wr(DDC(p, DDC_A), a);
    wr(DDC(p, DDC_MASK), m);
    if (rxsel) wr(PHY_AUX_CNTL, phy);
    return n;
}

static void add_dtd(struct sink *s, const u8 *d)
{
    if (!(d[0] | d[1]) || s->ndtd >= (int)(sizeof s->dtd / sizeof s->dtd[0])) return;
    struct mode *m = &s->dtd[s->ndtd++];
    m->clock = (u32)(d[0] | d[1] << 8) * 10;
    m->hdisp = (u16)(d[2] | (d[4] & 0xF0) << 4);
    m->htot = (u16)(m->hdisp + (d[3] | (d[4] & 0x0F) << 8));
    m->vdisp = (u16)(d[5] | (d[7] & 0xF0) << 4);
    m->vtot = (u16)(m->vdisp + (d[6] | (d[7] & 0x0F) << 8));
}

/* Linux: drm_detect_hdmi_monitor, drm_detect_monitor_audio */
static void parse_edid(int blocks, struct sink *s)
{
    const u8 *e = edid;
    memset(s, 0, sizeof *s);
    s->found = 1;
    memcpy(s->ids, e + 8, 4);
    for (int k = 54; k <= 108; k += 18) {
        add_dtd(s, e + k);
        if (!e[k] && !e[k + 1] && e[k + 3] == 0xFC) {       /* the monitor's name */
            int n = 0;
            for (int i = 0; i < 13 && e[k + 5 + i] != 0x0A; i++) s->name[n++] = (char)e[k + 5 + i];
            while (n && s->name[n - 1] == ' ') n--;
            s->name[n] = 0;
        }
    }
    for (int b = 1; b < blocks; b++) {
        const u8 *c = e + b * 128;
        if (c[0] != 0x02) continue;                 /* CTA-861 */
        if (c[3] & 0x40) s->audio = 1;              /* basic audio */
        if (c[1] < 3 || c[2] < 4 || c[2] > 127) continue;
        for (int i = 4; i < c[2]; i += (c[i] & 0x1F) + 1) {
            int tag = c[i] >> 5, len = c[i] & 0x1F;
            const u8 *db = c + i;
            if (i + len >= c[2]) break;
            if (tag == 1) {                         /* sound formats: PCM's, with the most channels */
                for (int k = 1; k + 2 <= len; k += 3) {
                    s->audio = 1;
                    if ((db[k] >> 3 & 15) == 1 && (!s->sad[0] || (db[k] & 7) > (s->sad[0] & 7))) memcpy(s->sad, db + k, 3);
                }
            } else if (tag == 3 && len >= 3) {      /* HDMI's (00-0C-03) or the HDMI Forum's (C4-5D-D8) */
                if ((db[1] == 0x03 && db[2] == 0x0C && db[3] == 0x00) || (db[1] == 0xD8 && db[2] == 0x5D && db[3] == 0xC4)) s->hdmi = 1;
            } else if (tag == 4 && len >= 1) {
                s->speakers = db[1] & 0x7F;
            } else if (tag == 7 && len >= 2 && db[1] == 0 && (db[2] & 0x40)) {
                s->qs = 1;                          /* RGB range selectable */
            }
        }
        for (int i = c[2]; i + 18 <= 127; i += 18) add_dtd(s, c + i);
    }
    if (!s->sad[0]) memcpy(s->sad, "\x09\x07\x01", 3);      /* stereo, 32/44.1/48 kHz, 16 bits */
    if (!s->speakers) s->speakers = 1;                       /* front left, right */
}
static void basic_sink(struct sink *s)              /* no EDID: a monitor that plays plain stereo */
{
    memset(s, 0, sizeof *s);
    s->hdmi = s->audio = s->speakers = 1;
    strcpy(s->name, "HDMI");
    memcpy(s->sad, "\x09\x07\x01", 3);
}

/* ------------------------------------------------------------ the links */
static u32 refresh(const struct mode *m)
{
    u32 t = (u32)m->htot * m->vtot;
    return t ? (u32)(((uint64_t)m->clock * 1000 + t / 2) / t) : 0;
}
static const struct mode cea[] = {                  /* vic 0: known, but not sent as one */
    { 594000, 3840, 4400, 2160, 2250, 97 }, { 594000, 3840, 5280, 2160, 2250, 96 },
    { 297000, 3840, 4400, 2160, 2250,  0 }, { 297000, 3840, 5280, 2160, 2250,  0 }, { 297000, 3840, 5500, 2160, 2250, 0 },
    { 148500, 1920, 2200, 1080, 1125, 16 }, { 148500, 1920, 2640, 1080, 1125, 31 }, { 74250, 1920, 2200, 1080, 1125, 34 },
    {  74250, 1280, 1650,  720,  750,  4 }, {  74250, 1280, 1980,  720,  750, 19 },
    {  27000,  720,  858,  480,  525,  2 }, {  27000,  720,  864,  576,  625, 17 },
    {  25175,  640,  800,  480,  525,  1 },
};
static int same_timing(const struct mode *a, const struct mode *b)
{
    return a->hdisp == b->hdisp && a->vdisp == b->vdisp && a->htot == b->htot && a->vtot == b->vtot;
}
static int near(u32 a, u32 b) { return (a > b ? a - b : b - a) <= b / 33; }     /* 3% */

/* Frames per second of an OTG, from its frame counter: the time from one
   change to the 8th after, in 0.1 ms. No register has an HDMI output's
   pixel clock, and 4K at 30 and 60 Hz differ in nothing else. 0: it stands. */
static u32 measure_hz(int otg)
{
    u32 r = OTG(otg, OTG_FRAME_COUNT), f = rd(r), t;
    for (t = 0; rd(r) == f; t++) { if (t > 1000) return 0; udelay(100); }
    f = rd(r);
    for (t = 0; ((rd(r) - f) & 0xFFFFFF) < 8; t++) { if (t > 8000) return 0; udelay(100); }
    return t ? (80000 + t / 2) / t : 0;
}

/* The exact pixel clock: the measured rate, then the standard timing or the
   monitor's own that is this one */
static void find_clock(struct link *l)
{
    struct mode *m = &l->m;
    u32 hz = l->hz_seen ? (u32)l->hz_seen : 60, est = (u32)((uint64_t)m->htot * m->vtot * hz / 1000);
    m->clock = 0; m->vic = 0;
    for (unsigned i = 0; i < sizeof cea / sizeof cea[0]; i++)
        if (same_timing(m, &cea[i]) && near(est, cea[i].clock)) { m->clock = cea[i].clock; m->vic = cea[i].vic; return; }
    for (int i = 0; i < l->s.ndtd; i++)
        if (same_timing(m, &l->s.dtd[i]) && near(est, l->s.dtd[i].clock)) { m->clock = l->s.dtd[i].clock; return; }
    m->clock = est;
}

/* Every DIG on with TMDS. Linux: dcn10_get_dig_frontend, enc1_dig_source_otg, optc1_get_otg_active_size */
static void find_links(void)
{
    nlinks = 0;
    for (int b = 0; b < C->digs; b++) {
        u32 be = rd(DIG(b, be)), en = rd(DIG(b, be) + 1), src = (be >> 8) & 0x7F;
        if (be == 0xFFFFFFFF || !(en & 1) || !src) continue;
        int fe = 0;
        while (!(src & (1u << fe))) fe++;
        int mode = (int)(be >> 16) & 7, otg = (int)rd(DIG(fe, fe)) & 7;
        if (fe >= C->digs || otg > 5 || !(rd(OTG(otg, OTG_CONTROL)) & 1)) continue;
        struct link *l = &links[nlinks];
        memset(l, 0, sizeof *l);
        l->be = b; l->fe = fe; l->otg = otg; l->hpd = (int)(be >> 28) & 7; l->port = l->ep = -1;
        u32 hb = rd(OTG(otg, OTG_H_BLANK)), vb = rd(OTG(otg, OTG_V_BLANK));
        l->m.htot = (u16)((rd(OTG(otg, OTG_H_TOTAL)) & 0x7FFF) + 1);
        l->m.vtot = (u16)((rd(OTG(otg, OTG_V_TOTAL)) & 0x7FFF) + 1);
        l->m.hdisp = (u16)((hb & 0x7FFF) - ((hb >> 16) & 0x7FFF));
        l->m.vdisp = (u16)((vb & 0x7FFF) - ((vb >> 16) & 0x7FFF));
        say("DIG %c: OTG %d, %s, %ux%u", 'A' + b, otg, mode == MODE_HDMI ? "HDMI" : mode == MODE_DVI ? "HDMI port in DVI mode" :
            mode == 0 || mode == 5 ? "DisplayPort" : "other", l->m.hdisp, l->m.vdisp);
        if (mode != MODE_HDMI && mode != MODE_DVI) continue;
        l->dvi = mode == MODE_DVI;
        l->fw_be = be; l->fw_hdmi = rd(DIG(fe, hdmi)); l->fw_vbi = rd(DIG(fe, vbi)); l->fw_db = rd(DIG(fe, db));
        l->fw_apkt = rd(DIG(fe, apkt)); l->fw_acrp = rd(DIG(fe, acrp)); l->fw_info0 = rd(DIG(fe, info0)); l->fw_ctl = rd(DIG(b, ctl));
        l->fw_gen0 = rd(DIG(fe, gen0)); l->fw_gen1 = rd(DIG(fe, gen1));
        nlinks++;
    }
}

/* Which monitor is on a link. The connector's DDC port is in the VBIOS,
   which an APU's graphics keep in the system's: so by what answers. The
   one there is; the one with this mode of its own; the hot plug pin's. */
static int find_sink(struct link *l)
{
    int n = 0, one = -1, exact = -1, nexact = 0;
    if (want_port >= 0) {
        if (!sinks[want_port].found) { say("DIG %c: no monitor answers on DDC port %d", 'A' + l->be, want_port + 1); return -1; }
        one = want_port;
        n = 1;
    } else {
        for (int p = 0; p < DDC_PORTS; p++) {
            if (!sinks[p].found) continue;
            n++; one = p;
            if (sinks[p].ndtd && same_timing(&l->m, &sinks[p].dtd[0])) { exact = p; nexact++; }
        }
    }
    int p = n == 1 ? one : nexact == 1 ? exact : n && l->hpd < DDC_PORTS && sinks[l->hpd].found ? l->hpd : -1;
    if (p < 0) {
        if (n) say("DIG %c: can't tell which of the %d monitors is on it: VMMOD radhdmi on port=N", 'A' + l->be, n);
        return -1;
    }
    l->port = p;
    l->s = sinks[p];
    return 0;
}

/* ------------------------------------------------------------- packets */
/* The memory the HDMI encoder and its audio formatter work in, on: Linux at
   start-up (dcn10_init_hw: "power AFMT HDMI memory", dcn10_dio_mem_pwr_ctrl).
   Firmware that lights a port as DVI has no need of it and may leave it off */
static int mem_on;
static u32 fw_mem;
static void memory_on(void)
{
    if (mem_on || D) return;                        /* (DCE: Linux leaves it to the hardware) */
    fw_mem = rd(DIO_MEM_CTRL);
    u32 s = rd(DIO_MEM_STATUS), s1 = L->vpg ? 0 : rd(DIO_MEM_STATUS1);
    wr(DIO_MEM_CTRL, 0);
    udelay(100);
    mem_on = 1;
    say("encoder memory on: control %08x -> %08x, state %08x %08x -> %08x %08x", fw_mem, rd(DIO_MEM_CTRL), s, s1,
        rd(DIO_MEM_STATUS), L->vpg ? 0 : rd(DIO_MEM_STATUS1));
}
static void memory_back(void)
{
    if (!mem_on) return;
    wr(DIO_MEM_CTRL, fw_mem);
    mem_on = 0;
}

/* Generic packet 0. Linux: enc1_update_generic_info_packet, vpg3_update_generic_info_packet */
static void packet0(int fe, const u8 *f, int n)
{
    u32 w[9];                                       /* header, then the content from the checksum on */
    memset(w, 0, sizeof w);
    w[0] = f[0] | (u32)f[1] << 8 | (u32)f[2] << 16;
    for (int i = 3; i < n; i++) w[1 + (i - 3) / 4] |= (u32)f[i] << (8 * ((i - 3) & 3));
    if (L->vpg) {
        u32 v = DIG(fe, vpg);
        if (C->minor && (rd(v + VPG_MEM) & 0x100)) { mask(v + VPG_MEM, 0x11, 0x01); udelay(10); }   /* DCN 3.1: awake */
        for (int i = 0; i < 50 && (rd(v + VPG_STATUS) & 2); i++) udelay(10);
        mask(v + VPG_STATUS, 0x10, 0x10);
        mask(v + VPG_INDEX, 0xFF, 0);
        for (int i = 0; i < 9; i++) wr(v + VPG_DATA, w[i]);  /* the index steps by itself */
        mask(v + VPG_IMMEDIATE, 1, 1);
    } else {
        for (int i = 0; i < 50 && (rd(DIGX(fe, AFMT_VBI)) & (1u << 16)); i++) udelay(10);
        mask(DIGX(fe, AFMT_VBI), 1u << 17, 1u << 17);
        mask(DIGX(fe, AFMT_VBI), 0xF0000000u, 0);
        for (u32 i = 0; i < 9; i++) wr(DIGX(fe, AFMT_GENERIC_HDR) + i, w[i]);
        mask(DIGX(fe, AFMT_VBI1), 4, 4);
    }
}

static int colortest;                               /* tell the monitor the colors are YCbCr: wrong ones, if it gets the packets */
static void send_avi(struct link *l)
{
    u8 f[17];                                       /* type, version, length, checksum, 13 bytes */
    memset(f, 0, sizeof f);
    f[0] = 0x82; f[1] = 2; f[2] = 13;
    f[4] = colortest ? 0x50 : 0x10;                 /* RGB, active format present */
    int wide = l->m.hdisp * 9 == l->m.vdisp * 16 ? 2 : l->m.hdisp * 3 == l->m.vdisp * 4 || l->m.vic == 2 || l->m.vic == 17 ? 1 : 0;
    f[5] = (u8)(wide << 4 | 8);
    f[6] = l->s.qs ? 2 << 2 : 0;                    /* full range, where the monitor can be told */
    f[7] = l->m.vic;
    u8 sum = 0;
    for (int i = 0; i < 17; i++) sum += f[i];
    f[3] = (u8)(0x100 - sum);
    if (D) {                                        /* Linux: dce110_stream_encoder_update_hdmi_info_packets */
        u32 r = DIGX(l->fe, AFMT_AVI_INFO0), w[4];
        memset(w, 0, sizeof w);
        for (int i = 3; i < 17; i++) w[(i - 3) / 4] |= (u32)f[i] << (8 * ((i - 3) & 3));
        w[3] |= (u32)f[1] << 24;                    /* its version */
        for (u32 i = 0; i < 4; i++) wr(r + i, w[i]);
        mask(DIG(l->fe, info1), 0x3F, 2);
        mask(DIG(l->fe, info0), AVI_SEND, AVI_SEND);
        l->our_avi = 1;
        return;
    }
    if (C->major > 1) mask(DIG(l->fe, db), 1u << 12, 1u << 12);      /* no double buffering */
    packet0(l->fe, f, 17);
    if (C->major == 1) {
        mask(DIG(l->fe, gen0), 0x3F0003, 2u << 16 | 3);              /* line 2, continuous, send */
    } else {
        mask(DIG(l->fe, gen0), 3, 3);
        mask(DIG(l->fe, gen1), 0xFFFF, 2);
    }
    l->our_avi = 1;
}

/* Linux: enc1_stream_encoder_hdmi_set_stream_attribute, enc1_se_setup_hdmi_audio, afmt3_setup_hdmi_audio.
   A link the firmware has in HDMI mode keeps its HDMI_CONTROL: the
   scrambling above 340 MHz is set there. */
static void hdmi_mode(struct link *l)
{
    int fe = l->fe;
    if (!D || !D->noclock) mask(DIG(fe, afmt), 1, 1);       /* the formatter's clock */
    if (L->amem) mask(DIG(fe, amem), 0x30, 0);      /* its memory not forced off */
    udelay(10);
    /* CTL0 is on in the preamble before every data island (HDMI 1.4b, 5.2.1.1):
       without it a monitor shows the picture and never sees a packet, sound
       included. Linux sets it at start-up ("a legacy setting", enc2_hw_init) */
    mask(DIG(l->be, ctl), 1, 1);
    if (l->dvi) {
        mask(DIG(fe, hdmi), 0x3100001F, 0x19);      /* packets, 24 bits, no scrambling */
        send_avi(l);
        mask(DIG(l->be, be), 7u << 16, (u32)MODE_HDMI << 16);
    } else if (!(l->fw_gen0 & 2) && !(D && (l->fw_info0 & AVI_SEND))) {
        send_avi(l);                                /* HDMI, but nothing says what the picture is */
    }
    mask(DIG(fe, vbi), 0x1000, 0x31);               /* General Control every frame, null packets; no ACP */
    mask(DIG(fe, gc), 1, 0);                        /* AVMute off */
/* the audio InfoFrame, in every frame (bit 5), not once: a TV stays
       silent without it. Firmware that set the port up for HDMI has that
       bit on, as Linux's amdgpu counts on; for DVI not */
    mask(DIG(fe, info0), 0x30, 0x30);               /* on line 2 */
    mask(DIG(fe, info1), 0x3F00, 2u << 8);
    mask(DIG(fe, ainfo), 0xC0, 0x80);               /* its contents from the audio endpoint, kept up to date */

    /* audio packets a line: as many as Linux's radeon and older amdgpu set
       (a port the firmware set up for DVI can have none: silence) */
    mask(DIG(fe, apkt), 0x30, 0x10);
    if (!L->vpg) mask(DIG(fe, apkt), 0x1F0000, 3u << 16);           /* (DCN 3 has no such field) */
    mask(DIG(fe, pkt), 1u << 11, 1u << 11);         /* its FIFO emptied whenever the stream stops */
    mask(DIG(fe, pkt), 1u << 26, 1u << 26);         /* channel status from the registers below */
    mask(DIG(fe, pkt2), 1u << 28 | 1, 0);
    static const u32 n[3] = { 4096, 6272, 6144 };   /* 32, 44.1, 48 kHz: CTS is then the clock in kHz */
    for (u32 i = 0; i < 3; i++) {
        mask(DIG(fe, acr) + 2 * i, 0xFFFFF000u, l->m.clock << 12);
        mask(DIG(fe, acr) + 2 * i + 1, 0xFFFFF, n[i]);
    }
    mask(DIG(fe, acrp), 0x80001100u, 1u << 12);     /* sent by itself, CTS counted by the hardware */
    mask(DIG(fe, cs0), 0x30F00000, 1u << 20);
    mask(DIG(fe, cs1), 0x00F00000, 2u << 20);
    mask(DIG(fe, cs2), 0x00FFFFFF, 0x876543);
}

/* --------------------------------------------------------------- audio */
/* The HD Audio function (the GPU's function 1), awake: asleep (D3), the
   endpoints' registers don't answer either (Linux: enable_pme_wa). */
static int audio_function(void)
{
    struct vmd_pci a = { gpu.bus, gpu.dev, 1 };
    u32 id = K->pci_read(&a, 0);
    if (id == 0xFFFFFFFF || (K->pci_read(&a, 8) >> 16) != 0x0403) {
        say("no HD Audio function at %02x:%02x.1 (%08x): no HDMI sound", a.bus, a.dev, id);
        return -1;
    }
    if (!(K->pci_read(&a, 0x10) & ~15u) && !K->pci_read(&a, 0x14)) {
        say("HD Audio %04x at %02x:%02x.1 has no address (the firmware gave it none): no HDMI sound", id >> 16, a.bus, a.dev);
        return -1;
    }
    int was = K->pci_d0 ? K->pci_d0(&a) : -1;
    say("HD Audio %04x at %02x:%02x.1%s", id >> 16, a.bus, a.dev, was > 0 ? ", was asleep" : "");
    return 0;
}

/* Linux: the endpoint of the encoder's own number, if it's wired; else a free one */
static int find_endpoint(int fe)
{
    for (int k = 0; k < 7; k++) {
        int e = k ? k - 1 : fe, used = 0;
        for (int i = 0; i < nlinks; i++) used |= links[i].on && links[i].ep == e;
        u32 c = az_rd(e, AZI_CONFIG_DEFAULT);
        if (!used && c && c != 0xFFFFFFFF && c >> 30 != 1) return e;
    }
    return -1;
}

/* Linux: dce_aud_hw_init, dce_aud_az_configure, dce_aud_az_enable */
static void endpoint_on(int e, const struct sink *s)
{
    az_wr(e, AZI_HOT_PLUG, az_rd(e, AZI_HOT_PLUG) | HP_CLOCK_ON);
    mask(AZ_SIZE_RATES, 0xFFF, 0x70);               /* 32, 44.1, 48 kHz */
    mask(AZ_POWER_STATES, 0xC0000000u, 0xC0000000u);
    az_wr(e, AZI_SPEAKERS, (az_rd(e, AZI_SPEAKERS) & ~(0x7Fu | SPK_HDMI | SPK_DP | 1u << 18 | 3u << 24)) | s->speakers | SPK_HDMI);
    for (u32 i = 0; i < 14; i++)                    /* PCM is what vmdos plays */
        az_wr(e, AZI_DESCRIPTOR0 + i, i ? 0 : (s->sad[0] & 7u) | (u32)s->sad[1] << 8 | (u32)s->sad[2] << 16 | (u32)s->sad[1] << 24);
    az_wr(e, AZI_HBR, az_rd(e, AZI_HBR) & ~1u);
    u32 w[9];
    memset(w, 0, sizeof w);
    w[0] = s->ids[0] | (u32)s->ids[1] << 8 | (u32)s->ids[2] << 16 | (u32)s->ids[3] << 24;
    w[1] = strlen(s->name) + 1;
    w[2] = (u32)e;
    w[3] = (u32)gpu.bus << 8 | (u32)gpu.dev << 3 | gpu.fn;
    for (u32 i = 0; s->name[i]; i++) w[4 + i / 4] |= (u32)(u8)s->name[i] << (8 * (i & 3));
    for (u32 i = 0; i < 9; i++) az_wr(e, AZI_SINK_INFO0 + i, w[i]);
    u32 hp = az_rd(e, AZI_HOT_PLUG) | HP_CLOCK_ON | HP_AUDIO_ENABLED;
    az_wr(e, AZI_HOT_PLUG, hp);
    az_wr(e, AZI_HOT_PLUG, hp & ~HP_CLOCK_ON);
}

/* Linux: dce_aud_wall_dto_setup: 24 MHz out of the pixel clock. One for all
   HDMI outputs: the first one's. */
static void audio_clock(const struct link *l)
{
    mask(DCCG_AUDIO_DTO_SOURCE, C->major == 3 && C->minor ? 0x77 : 0x37, (u32)l->otg);
    wr(DCCG_AUDIO_DTO0_MODULE, l->m.clock * 10);
    wr(DCCG_AUDIO_DTO0_PHASE, 240000);
}

static void link_off(struct link *l)                /* sound off, HDMI mode as the firmware had it */
{
    int fe = l->fe;
    mask(DIG(fe, pkt), 1, 0);
    az_wr(l->ep, AZI_HOT_PLUG, az_rd(l->ep, AZI_HOT_PLUG) & ~(HP_AUDIO_ENABLED | HP_CLOCK_ON));
    wr(DIG(fe, info0), l->fw_info0);
    mask(DIG(fe, acrp), 1u << 12, 0);
    if (l->our_avi && !D) { wr(DIG(fe, gen0), l->fw_gen0); wr(DIG(fe, gen1), l->fw_gen1); wr(DIG(fe, db), l->fw_db & 0x1000); }
    wr(DIG(fe, vbi), l->fw_vbi);
    wr(DIG(fe, apkt), l->fw_apkt);
    if (l->dvi) {
        mask(DIG(l->be, be), 7u << 16, l->fw_be & 7u << 16);
        wr(DIG(fe, hdmi), l->fw_hdmi);
        wr(DIG(l->be, ctl), l->fw_ctl);
    }
    l->on = l->our_avi = 0;
}

/* What AMD's codecs want beyond the HD Audio spec (Linux: atihdmi.c): they
   take the channel allocation and slots by verbs of their own instead of
   InfoFrame bytes. And before anything is looked at (nid 0), and again when
   a pin is played through: vmdos resets the HD Audio controller each time,
   and an endpoint must say its monitor is there after that too. */
static void endpoints_check(void)
{
    for (int i = 0; i < nlinks; i++) {
        struct link *l = &links[i];
        if (!l->on) continue;
        u32 h = az_rd(l->ep, AZI_HOT_PLUG), s = az_rd(l->ep, AZI_SPEAKERS), p = rd(DIG(l->fe, pkt));
        if ((h & HP_AUDIO_ENABLED) && (s & SPK_HDMI) && (p & 1) && h != 0xFFFFFFFF) continue;
        say("DIG %c: the reset took its sound (endpoint %08x %08x, AFMT %08x): on again", 'A' + l->be, h, s, p);
        endpoint_on(l->ep, &l->s);
        hdmi_mode(l);
        wr(DIG(l->fe, src), (u32)l->ep);
        mask(DIG(l->fe, pkt2), 0xFF00, 0x0300);
        mask(DIG(l->fe, pkt), 1, 1);
    }
}
static void codec(u32 id, int nid, u32 (*verb)(int nid, u32 verb, u32 payload))
{
    if (id >> 16 != 0x1002) return;
    endpoints_check();
    if (!nid) return;
    int rev3 = (id & 0xFFFF) == 0xAA01 && (verb(0, 0xF00, 0x02) & 0xFF00) >= 0x0300, single = rev3;
    verb(nid, 0x771, 0);                            /* channel allocation: front left, right */
    verb(nid, 0x772, 0);                            /* no downmix information */
    verb(nid, 0x789, (u32)single);                  /* each channel its own slot; an older codec's go in pairs */
    /* Every slot, as Linux (hdmi_std_setup_channel_mapping): 0 and 1 take
       channels 0 and 1, the other six are off. Left on (they are, after a
       reset), what goes out isn't the stereo the InfoFrame announces */
    for (u32 s = 0; s < 8; s++) {
        if ((s & 1) && !single) continue;           /* a pair: its even slot's verb */
        verb(nid, 0x777 + s / 2 + (s & 1) * 0x0E, s > 1 ? 0 : s << 4 | 1);
    }
    if (rev3) {                                     /* and the pin's converters: how fast sound comes up (Linux: "default as per AMD spec") */
        u32 n = verb(nid, 0xF00, 0x0E) & 0x7F, c = verb(nid, 0xF02, 0);
        for (u32 i = 0; i < n && i < 4; i++, c >>= 8) if (c & 0x7F) verb((int)(c & 0x7F), 0x770, 180);
    }
    say("codec %08x revision %08x: slots %02x %02x %02x %02x, mode %x", id, verb(0, 0xF00, 0x02), verb(nid, 0xF77, 0) & 0xFF, verb(nid, 0xF85, 0) & 0xFF,
        verb(nid, 0xF78, 0) & 0xFF, verb(nid, 0xF86, 0) & 0xFF, verb(nid, 0xF89, 0) & 0xFF);
}
/* What the card makes of the samples: the clock regeneration it measures
   (at 48 kHz: N 6144, CTS the pixel clock in kHz; CTS 0: no audio clock or
   no samples), the formatter's state, errors */
static int live(const struct link *l, char *b, unsigned len)
{
    int f = l->fe;
    return snprintf(b, len, "CTS %u N %u (%u kHz), AFMT %08x, HDMI %08x, BE %08x, packets %08x (was %08x), ACR %08x, CTL %08x (was %08x)",
                    rd(DIG(f, acr) + 6) >> 12, rd(DIG(f, acr) + 7) & 0xFFFFF, l->m.clock, rd(DIG(f, pkt) - 1), rd(DIG(f, hdmi) + 1),
                    rd(DIG(l->be, be)), rd(DIG(f, apkt)), l->fw_apkt, rd(DIG(f, acrp)), rd(DIG(l->be, ctl)), l->fw_ctl);
}
/* Do the samples carry sound? The formatter's CRC over 480 of them, three
   times: all the same is silence (or nothing), different is sound */
static void sample_crc(const struct link *l, u32 *c)
{
    u32 r = DIG(l->fe, pkt) - 8;                    /* AFMT_AUDIO_CRC_CONTROL; the result is 6 on */
    for (int k = 0; k < 3; k++) {
        wr(r, 0);
        udelay(50);
        wr(r, 480u << 16 | 1);
        for (int i = 0; i < 300 && !(rd(r + 6) & 1); i++) udelay(100);
        c[k] = rd(r + 6);
    }
    wr(r, 0);
}
static void started(const struct vmd_pci *a)        /* vmdos plays through an HDMI output now */
{
    if (a->bus != gpu.bus || a->dev != gpu.dev) return;
    for (int i = 0; i < nlinks; i++) {
        struct link *l = &links[i];
        if (!l->on) continue;
        u32 p = DIG(l->fe, pkt);
        mask(p, 1, 0);                              /* the samples again from an empty FIFO */
        mask(p, 1u << 23, 1u << 23);
        udelay(100);
        mask(p, 1u << 23, 0);
        mask(DIG(l->fe, pkt2), 0xFF03, 0x0300);     /* two channels, the packets' layout by the hardware */
        mask(DIG(l->fe, acrp), 1u << 8, 0);         /* CTS as measured */
        /* (Linux's dce_v10_0_afmt_setmode, "fglrx sets" these) */
        wr(p - 7, 0x00FFFFFF); wr(p - 6, 0x007FFFFF); wr(p - 5, 1); wr(p - 4, 1);
        /* channel status and InfoFrame taken anew, from the stream there is now */
        mask(p, 1u << 26, 1u << 26);
        mask(DIG(l->fe, ainfo), 0x80, 0x80);
        mask(p, 1, 1);
        mdelay(20);
        char b[180];
        live(l, b, sizeof b);
        say("DIG %c plays: %s", 'A' + l->be, b);
    }
}
static void sounding(const struct vmd_pci *a)       /* and what vmdos sends isn't silence */
{
    if (a->bus != gpu.bus || a->dev != gpu.dev) return;
    for (int i = 0; i < nlinks; i++) {
        struct link *l = &links[i];
        if (!l->on) continue;
        u32 c[3];
        char b[180];
        sample_crc(l, c);
        say("DIG %c: samples at the port: %s (%08x %08x %08x)", 'A' + l->be, !((c[0] | c[1] | c[2]) & 1) ? "none counted" :
            c[0] == c[1] && c[1] == c[2] ? "silence" : "sound", c[0], c[1], c[2]);
        live(l, b, sizeof b);
        say("DIG %c: %s", 'A' + l->be, b);
    }
}
static const struct vmd_hda_quirk quirk = { 0, codec };

/* ------------------------------------------------------------- on, off */
/* The port off and on again (the picture is black meanwhile): Linux sets
   HDMI or DVI mode only on a port that's off (dcn10_link_encoder_setup, then
   the transmitter on), and a monitor looks again at what it gets */
static void port_restart(const struct link *l)
{
    u32 en = DIG(l->be, be) + 1, was = rd(en);
    mask(DIG(l->fe, pkt), 1, 0);
    wr(en, was & ~1u);
    mdelay(20);
    mask(DIG(l->be, be), 7u << 16, (u32)MODE_HDMI << 16);           /* the mode, now that it's off */
    if (L != &dcn32) mask(DIG(l->fe, fe), 1u << 10, 1u << 10);      /* DIG_START: its FIFO empty (gone from DCN 3.1.4 on) */
    mdelay(300);                                    /* long enough for a monitor to see it go */
    wr(en, was | 1);
    udelay(100);
    if (L != &dcn32) mask(DIG(l->fe, fe), 1u << 10, 0);
    mdelay(50);
    mask(DIG(l->fe, pkt), 1, 1);
    say("DIG %c: restarted in HDMI mode (enable %08x -> %08x, BE %08x, FE %08x)", 'A' + l->be, was, rd(en), rd(DIG(l->be, be)), rd(DIG(l->fe, fe)));
}
static void rescan(void)
{
    if (!KAPI_HAS(audio_rescan)) { say("sound: this vmdos can't be told to look again for the HDMI output"); return; }
    mdelay(20);
    K->audio_rescan();
}

static const char *silent = "";                     /* why there's no sound, in a few words */
static void hdmi_off(void)
{
    int n = 0;
    for (int i = 0; i < nlinks; i++)
        if (links[i].on) {
            link_off(&links[i]);
            n++;
            say("DIG %c: HDMI sound off (the firmware's picture stays)", 'A' + links[i].be);
        }
    memory_back();
    if (n) rescan();
}

static int hdmi_on(void)
{
    hdmi_off();
    find_links();
    memset(sinks, 0, sizeof sinks);
    for (int p = 0; p < C->ddcs; p++) {
        int n = read_edid(p);
        if (!n) continue;
        parse_edid(n, &sinks[p]);
        say("DDC port %d: \"%s\", %s, %s", p + 1, sinks[p].name[0] ? sinks[p].name : "?", sinks[p].hdmi ? "HDMI" : "DVI or DP",
            sinks[p].audio ? "takes sound" : "no sound");
    }
    int n = 0, audio = -1;
    silent = nlinks ? "" : "no HDMI output is lit (DisplayPort isn't done)";
    for (int i = 0; i < nlinks; i++) {
        struct link *l = &links[i];
        if (find_sink(l)) {
            if (!want_force && l->dvi) {
                say("DIG %c: no EDID, so HDMI or DVI isn't known: left alone (VMMOD radhdmi on force)", 'A' + l->be);
                silent = "the monitor's EDID can't be read: try VMMOD RADHDMI ON FORCE";
                continue;
            }
            say("DIG %c: no EDID: taken for an HDMI monitor with stereo sound%s", 'A' + l->be, want_force ? " (force)" : " (the firmware uses HDMI mode)");
            basic_sink(&l->s);
        } else if (!l->s.hdmi || !l->s.audio) {
            say("DIG %c: \"%s\" takes no HDMI sound", 'A' + l->be, l->s.name);
            silent = "the monitor's EDID says it takes no sound";
            continue;
        }
        if (audio < 0 && (audio = audio_function() ? 0 : 1) == 0) { silent = "the card's HD Audio function isn't there"; break; }
        l->hz_seen = (int)measure_hz(l->otg);
        find_clock(l);
        if (!l->hz_seen) say("DIG %c: its frame counter stands: 60 Hz assumed", 'A' + l->be);
        if ((l->ep = find_endpoint(l->fe)) < 0) { say("DIG %c: no audio endpoint left for it", 'A' + l->be); silent = "no audio endpoint answers"; continue; }
        memory_on();
        endpoint_on(l->ep, &l->s);
        hdmi_mode(l);
        wr(DIG(l->fe, src), (u32)l->ep);
        mask(DIG(l->fe, pkt2), 0xFF00, 0x0300);     /* two channels */
        if (!n) audio_clock(l);
        mask(DIG(l->fe, pkt), 1, 1);                /* samples */
        l->on = 1;
        u32 b = rd(DIG(l->be, be)), a = D && D->noclock ? 1 : rd(DIG(l->fe, afmt)), h = az_rd(l->ep, AZI_HOT_PLUG);
        if ((b >> 16 & 7) != MODE_HDMI || !(a & 1) || !(h & HP_AUDIO_ENABLED) || h == 0xFFFFFFFF) {
            say("DIG %c: the card didn't take it (BE %08x, AFMT %08x, endpoint %08x)", 'A' + l->be, b, a, h);
            link_off(l);
            silent = "the card didn't take the settings";
            continue;
        }
        if (want_restart && l->dvi) port_restart(l);
        say("DIG %c: HDMI %ux%u@%u, %u kHz, with sound (endpoint %d, HDMI mode %s, AVI %s)", 'A' + l->be, l->m.hdisp, l->m.vdisp,
            refresh(&l->m), l->m.clock, l->ep, l->dvi ? "turned on" : "was on", l->our_avi ? "ours" : "the firmware's");
        n++;
    }
    if (!nlinks) say("the firmware lit no HDMI/DVI output on this Radeon (lighting one isn't supported yet)");
    if (!n) return -1;
    rescan();
    say("sound: vmdos looks for the HDMI output now (Ctrl+Shift+F2 switches to it; audio=hdmi does at once)");
    return 0;
}

/* ------------------------------------------------- the picture's path */
/* Surface -> HUBP (reads it) -> DSCL (scales it) -> MPCC (mixes) -> OPP ->
   OPTC/OTG (a timing). Linux: dcn10_hubp.c, dcn10_dpp_dscl.c, dcn10_mpc.c,
   dcn10/20/30/31_optc.c. */
struct plane_regs { u16 hubp, dhubp, scl, dscl, dmpcc, dmux, lock, locksel, fbloc; u32 mpcc, mux; };
#define SEG3(o)                 (0x9000u + (o))
static const struct plane_regs pr10 = { 0x559, 0xC4, 0xC64, 0x11B, 0x1B, 1, 0x1B8D, 0x1B92, 0x493, SEG2(0x1630), SEG2(0x172F) };
static const struct plane_regs pr20 = { 0x5E5, 0xDC, 0xCEC, 0x16B, 0x1B, 4, 0x1B8B, 0x1B90, 0x493, SEG2(0x1271), SEG2(0x1385) };
static const struct plane_regs pr30 = { 0x5E5, 0xDC, 0xCFB, 0x16B, 0x20, 4, 0x1B8B, 0x1B92, 0x493, SEG3(0x0000), SEG3(0x0580) };
static const struct plane_regs pr31 = { 0x5E5, 0xDC, 0xCFB, 0x16B, 0x20, 4, 0x1B8B, 0x1B92, 0x475, SEG3(0x0000), SEG3(0x0580) };
static const struct plane_regs pr314 = { 0x5E5, 0xDC, 0xCFB, 0x16B, 0x20, 4, 0x1B8A, 0x1B91, 0x475, SEG3(0x0000), SEG3(0x0580) };
static const struct plane_regs pr32 = { 0x5E5, 0xDC, 0xCFB, 0x16B, 0x15, 4, 0x1B8A, 0x1B91, 0x475, SEG3(0x0000), SEG3(0x03D8) };
static const struct plane_regs *P;

#define HUBP(p, o)              (SEG2(P->hubp + (o)) + P->dhubp * (u32)(p))
#define  SURF_CONFIG            0                   /* 6:0 format, 9:8 rotation, 10 mirrored */
#define  SURF_TILING            2                   /* 4:0: 0 linear */
#define  VP_START               (C->major == 1 ? 3 : 4)     /* then size; the chroma's two; the second eye's two */
#define  VP_SIZE                (VP_START + 1)
#define SURF_PITCH(p)           HUBP(p, 0x22)       /* 13:0: pixels - 1 */
#define SURF_ADDR(p)            HUBP(p, C->major == 1 ? 0x24 : 0x25)    /* then the high half */
#define HUBPRET(p)              HUBP(p, 0x87)       /* 21:20 blue's channel, 23:22 red's */
#define DSCL(p, o)              (SEG2(P->scl + (o)) + P->dscl * (u32)(p))
#define  SCL_MODE               0                   /* 2:0: 0 bypass, 1 RGB */
#define  SCL_TAPS               1
#define  SCL_CONTROL            2
#define  SCL_2TAP               3                   /* bilinear, without the coefficient RAM */
#define  SCL_H_RATIO            5                   /* source / screen, 24 bits of fraction */
#define  SCL_H_INIT             6
#define  SCL_V_RATIO            9
#define  SCL_V_INIT             10
#define  SCL_V_INIT_BOT         11
#define  SCL_AUTOCAL            17
#define  SCL_RECOUT             22                  /* the picture's place: start, size */
#define  SCL_MPC_SIZE           24
#define  SCL_LB_MEM             26
#define OPTC(o, r)              (SEG2(0x1ACA + (r)) + 0x10u * (u32)(o))
#define  OPTC_GLOBAL            0                   /* 10: it ran dry, 12: clear that */
#define  OPTC_SOURCE            1

struct pipe { int otg, dpp, mpcc, opp; u32 w, h; uint64_t surf; };         /* w, h: the timing's */
#define MPCC(m, o)              (P->mpcc + P->dmpcc * (u32)(m) + (o))
#define  M_TOP                  0
#define  M_BOT                  1                   /* the mixer under it: 15 none */
#define  M_OPP                  2
#define  M_CONTROL              3                   /* 1:0: 2 its own picture only, 3 blended on the one under it */
#define  M_LOCK                 5
#define  M_BG                   (C->major == 3 && C->minor == 2 ? 10 : 9)      /* red, green, blue */
static struct pipe pipes[6];
static int npipes;

static void planes_of(void)
{
    P = C->major == 1 ? &pr10 : C->major == 2 ? &pr20 : C->minor == 0 ? &pr30 : C->minor == 2 ? &pr32 : L == &dcn32 ? &pr314 : &pr31;
}

/* DCE: a pipe is one of each: surface (DCP), scaler (SCL), blender (BLND),
   timing (CRTC). Linux: dce_mem_input.c, dce_transform.c, dce_hwseq.c. */
#define GRPH_ENABLE             0x1A00
#define GRPH_CONTROL            0x1A01              /* 1:0 depth (2: 32 bits), 10:8 format, 23:20 (DCE 12: 24:20) tiling */
#define GRPH_SWAP               0x1A03              /* 5:4 red's channel, 9:8 blue's */
#define GRPH_ADDR               0x1A04
#define GRPH_PITCH              0x1A06              /* pixels */
#define GRPH_ADDR_HIGH          0x1A07
#define GRPH_OFFSET_X           0x1A09              /* then y */
#define DSCL_MODE               0x1B42              /* 1:0: 0 bypass, 1 RGB; 4 (DCE 10 on) the scaler on */
#define DSCL_TAPS               0x1B43
#define DSCL_CONTROL            0x1B44              /* 0: past the edge, the edge again */
#define DSCL_BYPASS             0x1B45
#define DSCL_AUTO               0x1B47
#define DSCL_H_FILTER           0x1B48              /* 8: bilinear, without the coefficient RAM; then ratio, init */
#define DSCL_V_FILTER           0x1B4B
#define DSCL_SHARP              0x1B53
#define D_VP_START              0x1B5C              /* x << 16 | y; then size, width << 16 | height */
#define D_VP_SIZE               0x1B5D
#define D_OVERSCAN              0x1B5E              /* left << 16 | right; then top << 16 | bottom */
#define BLND_CONTROL            0x1B6D              /* 9:8: 0 this pipe's picture alone */
#define BLND_LOCK               0x1B73

static void dce_find_pipes(void)
{
    npipes = 0;
    for (u32 i = 0; i < 6; i++) {
        u32 c = rd(OTG(i, OTG_CONTROL));
        if (c == 0xFFFFFFFF || !(c & 1) || !(rd(dreg(i, GRPH_ENABLE)) & 1)) continue;
        if (rd(dreg(i, BLND_CONTROL)) & 0x300) { say("OTG %d: two pictures blended", (int)i); continue; }
        struct pipe *q = &pipes[npipes++];
        u32 hb = rd(OTG(i, OTG_H_BLANK)), vb = rd(OTG(i, OTG_V_BLANK));
        q->otg = q->dpp = q->mpcc = q->opp = (int)i;
        q->w = (hb & 0x3FFF) - (hb >> 16 & 0x3FFF);
        q->h = (vb & 0x3FFF) - (vb >> 16 & 0x3FFF);
        q->surf = (uint64_t)(rd(dreg(i, GRPH_ADDR_HIGH)) & 0xFF) << 32 | (rd(dreg(i, GRPH_ADDR)) & ~0xFFu);
    }
}

/* Every OTG on, back to the surface it shows */
static void find_pipes(void)
{
    if (D) { dce_find_pipes(); return; }
    npipes = 0;
    for (int o = 0; o < 6; o++) {
        u32 c = rd(OTG(o, OTG_CONTROL));
        if (c == 0xFFFFFFFF || !(c & 1)) continue;
        u32 s = rd(OPTC(o, OPTC_SOURCE));
        int newer = C->major == 3 && C->minor;
        u32 opp = newer ? s >> 16 & 15 : C->major == 1 ? s >> 8 & 7 : s >> 8 & 15;
        if (opp > 5 || (C->major > 1 && (s & 3))) { say("OTG %d: fed by more than one pipe (%08x)", o, s); continue; }
        u32 m = rd(P->mux + P->dmux * opp) & 15;
        if (m > 7) { say("OTG %d: shows nothing (OPP %u, mixer %u)", o, opp, m); continue; }
        u32 top = rd(MPCC(m, M_TOP)) & 15, bot = rd(MPCC(m, M_BOT)) & 15, mc = rd(MPCC(m, M_CONTROL));
        if (top > 5) { say("OTG %d: mixer %u shows no picture (%u)", o, m, top); continue; }
        /* The firmware can leave "under it" at 0: only a mixer that blends
           has one, and never itself (Linux: mpc1_init_mpcc_list_from_hw) */
        if ((mc & 3) == 3 && bot < 8 && bot != m) { say("OTG %d: two pictures blended (%u, %u, %08x)", o, top, bot, mc); continue; }
        struct pipe *q = &pipes[npipes++];
        u32 hb = rd(OTG(o, OTG_H_BLANK)), vb = rd(OTG(o, OTG_V_BLANK));
        q->otg = o; q->dpp = (int)top; q->mpcc = (int)m; q->opp = (int)opp;
        q->w = (hb & 0x7FFF) - (hb >> 16 & 0x7FFF);
        q->h = (vb & 0x7FFF) - (vb >> 16 & 0x7FFF);
        q->surf = (uint64_t)(rd(SURF_ADDR(top) + 1) & 0xFFFF) << 32 | rd(SURF_ADDR(top));
    }
}

/* The framebuffer pipe q shows, as the CPU sees it. 0: s filled */
static int pipe_screen(const struct pipe *q, struct vmd_screen *s)
{
    int d = q->dpp, plain, swapped;
    u32 cfg, til, sz, base, top;
    if (D) {
        u32 p = (u32)d, x = rd(dreg(p, GRPH_SWAP)), v = rd(dreg(p, D_VP_SIZE)), f = rd(D->fbloc);
        cfg = rd(dreg(p, GRPH_CONTROL)); til = cfg >> 20 & (D->v12 ? 31 : 15);
        sz = v << 16 | v >> 16;                     /* as DCN has it: height, width */
        base = f & 0xFFFF; top = f >> 16;
        plain = (cfg & 0x703) == 2 && til <= (D->v12 ? 0u : 1u) && !rd(dreg(p, GRPH_OFFSET_X)) && !rd(dreg(p, GRPH_OFFSET_X + 1));
        swapped = (x >> 4 & 3) == 2 && (x >> 8 & 3) == 2;
    } else {
        u32 x = rd(HUBPRET(d));
        cfg = rd(HUBP(d, SURF_CONFIG)); til = rd(HUBP(d, SURF_TILING)); sz = rd(HUBP(d, VP_SIZE));
        base = rd(SEG2(P->fbloc)) & 0xFFFFFF; top = rd(SEG2(P->fbloc) + 1) & 0xFFFFFF;
        plain = (cfg & 0x7F) == 8 && !(cfg & 0x700) && !(til & 0x1F);
        swapped = (x >> 22 & 3) == 2 && (x >> 20 & 3) == 3;
    }
    uint64_t bar = (uint64_t)K->pci_read(&gpu, 0x14) << 32 | (K->pci_read(&gpu, 0x10) & ~15u), mc = (uint64_t)base << 24;
    if ((K->pci_read(&gpu, 0x10) & 6) != 4) bar &= 0xFFFFFFFF;
    memset(s, 0, sizeof *s);
    s->w = sz & 0x3FFF; s->h = sz >> 16 & 0x3FFF;
    s->pitch = D ? (rd(dreg((u32)d, GRPH_PITCH)) & 0x7FFF) * 4 : ((rd(SURF_PITCH(d)) & 0x3FFF) + 1) * 4;
    s->bpp = 32;
    s->rpos = 16; s->gpos = 8; s->bpos = 0;
    if (swapped) { s->rpos = 0; s->bpos = 16; }
    if (!plain) { say("OTG %d: its picture isn't plain 32-bit color (%08x, tiling %08x)", q->otg, cfg, til); return -1; }
    if (!bar || q->surf < mc || q->surf >= (uint64_t)(top + 1) << 24 || q->surf - mc + s->pitch * s->h > 256u << 20) {
        say("OTG %d: its picture at %x%08x isn't where the CPU reaches (video memory at %x000000, BAR 0 %x%08x)", q->otg,
            (u32)(q->surf >> 32), (u32)q->surf, base, (u32)(bar >> 32), (u32)bar);
        return -1;
    }
    s->phys = bar + (q->surf - mc);
    return 0;
}

/* ------------------------------------------------- vmdos on this card */
/* The boot screen is on another card, but the firmware lit this one too:
   vmdos moves onto its framebuffer. */
static struct vmd_screen home;                      /* the screen before */
static int moved;

static int sc_on;
static void scale_off(void);

static int screen_take(void)
{
    struct vmd_screen now, s;
    if (!KAPI_HAS(video_screen)) { say("this vmdos can't change its screen (it needs the newer kernel)"); return -1; }
    if (K->video_screen(&now, 0)) { say("vmdos draws on no framebuffer now: nothing to move"); return -1; }
    if (!sc_on) find_pipes();
    if (!npipes) { say("the firmware lit no output on this Radeon: no screen to take"); return -1; }
    for (int i = 0; i < npipes; i++) {
        if (sc_on || pipe_screen(&pipes[i], &s)) continue;
        if (s.phys == now.phys) { say("vmdos is on this Radeon already"); return 0; }
        say("screen: OTG %d, %ux%u at %x%08x, pitch %u", pipes[i].otg, s.w, s.h, (u32)(s.phys >> 32), (u32)s.phys, s.pitch);
        if (K->video_screen(0, &s)) { say("screen: vmdos couldn't map it"); continue; }
        if (!moved) home = now;
        moved = 1;
        say("vmdos is on this Radeon's monitor now (VMMOD radhdmi screen off: back)");
        return 0;
    }
    if (sc_on) { say("vmdos is on this Radeon already"); return 0; }
    return -1;
}
static int screen_back(void)
{
    if (!moved) { say("vmdos is on the screen it booted on"); return 0; }
    if (K->video_screen(0, &home)) { say("vmdos couldn't go back to its first screen"); return -1; }
    moved = 0;
    say("vmdos is back on its first screen");
    return 0;
}

/* --------------------------------------------------------- GPU scaling */
/* vmdos draws the picture at the VGA's size in the framebuffer's corner:
   each pipe with that framebuffer reads just the corner (the viewport) and
   its scaler stretches it to the box. Linux: dpp1_dscl_set_scaler_manual_scale,
   min_set_viewport, between optc1_lock/optc3_lock and unlock: it all
   changes in one vertical blank. */
static const u8 keep_scl[] = { SCL_MODE, SCL_TAPS, SCL_CONTROL, SCL_2TAP, SCL_H_RATIO, SCL_H_INIT, 7, 8, SCL_V_RATIO, SCL_V_INIT, SCL_V_INIT_BOT,
                               12, 13, 14, SCL_AUTOCAL, SCL_RECOUT, SCL_RECOUT + 1, SCL_MPC_SIZE, SCL_LB_MEM };
#define NKEEP ((int)sizeof keep_scl)
static const u8 keep_m[] = { M_BOT, M_CONTROL, M_LOCK };
struct scaled { int otg, dpp, mpcc; u32 bx, by, bw, bh; u32 scl[sizeof keep_scl], vp[6], mix[3], bg[3]; };
static struct scaled scs[6];                        /* the pipes scaled, as they were */
static int nsc;
static u32 full_w, full_h;

static void otg_lock(int o, int on)
{
    if (on) {
        mask(OTG(o, P->locksel), 7u << 25, (u32)o << 25);
        wr(OTG(o, P->lock), 1);
        for (int i = 0; i < 100 && !(rd(OTG(o, P->lock)) & 0x100); i++) udelay(10);
    } else {
        wr(OTG(o, P->lock), 0);
    }
}
static int frames(int o, u32 n)                     /* n frames pass; -1: the timing stands */
{
    u32 r = OTG(o, OTG_FRAME_COUNT), f = rd(r);
    for (u32 t = 0; ((rd(r) - f) & 0xFFFFFF) < n; t++) { if (t > n * 600) return -1; udelay(100); }
    return 0;
}
/* Does the output run out of pixels? 1: in the 2 frames after a clear; -1: it stands */
static int runs_dry(int o)
{
    if (D) return frames(o, 2);                     /* (DCE: only whether it runs) */
    mask(OPTC(o, OPTC_GLOBAL), 1u << 12, 1u << 12);
    int e = frames(o, 2);                           /* (one with a change in it doesn't count) */
    mask(OPTC(o, OPTC_GLOBAL), 1u << 12, 0);
    if (e || frames(o, 2)) return -1;
    return rd(OPTC(o, OPTC_GLOBAL)) >> 10 & 1;
}
/* DCE's scaler: a pipe's registers scaling changes, as dreg numbers them */
static const u16 keep_dce[] = { DSCL_MODE, DSCL_TAPS, DSCL_CONTROL, DSCL_BYPASS, DSCL_AUTO, DSCL_H_FILTER, DSCL_H_FILTER + 1, DSCL_H_FILTER + 2,
                                DSCL_V_FILTER, DSCL_V_FILTER + 1, DSCL_V_FILTER + 2, DSCL_SHARP, D_VP_START, D_VP_SIZE, D_OVERSCAN, D_OVERSCAN + 1 };
#define NKEEPD ((int)(sizeof keep_dce / sizeof keep_dce[0]))
typedef char keep_fits[NKEEPD <= NKEEP ? 1 : -1];   /* (in scaled.scl) */

/* Linux: dce_pipe_control_lock: it all changes in one vertical blank */
static void dce_lock(u32 p, int on)
{
    u32 bits = 1u | 1u << 28 | (D->major >= 10 ? 1u << 29 | 1u << 31 : 0);     /* surface, scaler; blender, all together */
    mask(dreg(p, BLND_LOCK), bits, on ? bits : 0);
    if (!on && D->major == 11) wr(OTG(p, OTG_H_BLANK), rd(OTG(p, OTG_H_BLANK)));   /* Carrizo: "blnd_crtc_trigger" */
}
/* Linux: dce_transform_set_scaler, with two taps each way */
static void dce_scale(const struct scaled *q, const struct pipe *t, u32 sx, u32 sy, u32 sw, u32 sh, u32 x, u32 y, u32 w, u32 h)
{
    u32 p = (u32)q->dpp, hr = (u32)(((uint64_t)sw << 24) / w) & ~31u, vr = (u32)(((uint64_t)sh << 24) / h) & ~31u;
    dce_lock(p, 1);
    wr(dreg(p, DSCL_SHARP), 0);
    wr(dreg(p, D_OVERSCAN), x << 16 | (t->w - x - w));
    wr(dreg(p, D_OVERSCAN + 1), y << 16 | (t->h - y - h));
    wr(dreg(p, DSCL_BYPASS), 0);
    wr(dreg(p, DSCL_TAPS), 1u << 8 | 1);
    mask(dreg(p, DSCL_MODE), D->major >= 10 ? 0x13 : 3, D->major >= 10 ? 0x11 : 1);
    wr(dreg(p, DSCL_CONTROL), 1);
    wr(dreg(p, DSCL_AUTO), 0);
    wr(dreg(p, DSCL_H_FILTER), 1u << 8);
    wr(dreg(p, DSCL_V_FILTER), 1u << 8);
    wr(dreg(p, DSCL_H_FILTER + 1), hr);
    wr(dreg(p, DSCL_V_FILTER + 1), vr);
    wr(dreg(p, DSCL_H_FILTER + 2), (hr >> 1) + (3u << 23));         /* (ratio + 2 taps + 1) / 2 */
    wr(dreg(p, DSCL_V_FILTER + 2), (vr >> 1) + (3u << 23));
    wr(dreg(p, D_VP_START), sx << 16 | sy);
    wr(dreg(p, D_VP_SIZE), sw << 16 | sh);
    dce_lock(p, 0);
}
static void pipe_restore(const struct scaled *q)
{
    if (D) {
        dce_lock((u32)q->dpp, 1);
        for (int i = 0; i < NKEEPD; i++) wr(dreg((u32)q->dpp, keep_dce[i]), q->scl[i]);
        dce_lock((u32)q->dpp, 0);
        return;
    }
    otg_lock(q->otg, 1);
    for (int i = 0; i < NKEEP; i++) wr(DSCL(q->dpp, keep_scl[i]), q->scl[i]);
    for (u32 i = 0; i < 6; i++) wr(HUBP(q->dpp, VP_START) + (i ^ 1), q->vp[i ^ 1]);
    for (u32 i = 0; i < 3; i++) { wr(MPCC(q->mpcc, keep_m[i]), q->mix[i]); wr(MPCC(q->mpcc, M_BG + i), q->bg[i]); }
    otg_lock(q->otg, 0);
}
static void pipe_scale(const struct scaled *q, const struct pipe *t, u32 sx, u32 sy, u32 sw, u32 sh, u32 dx, u32 dy, u32 dw, u32 dh)
{
    int d = q->dpp;
    u32 x = q->bx + dx * q->bw / full_w, y = q->by + dy * q->bh / full_h;
    u32 w = (dw * q->bw / full_w) & ~1u, h = (dh * q->bh / full_h) & ~1u;
    u32 hr = (u32)(((uint64_t)sw << 24) / w) & ~31u, vr = (u32)(((uint64_t)sh << 24) / h) & ~31u;
    u32 hi = (hr >> 1) + (3u << 23), vi = (vr >> 1) + (3u << 23);   /* (ratio + 2 taps + 1) / 2 */
    if (D) { dce_scale(q, t, sx, sy, sw, sh, x, y, w, h); return; }
    otg_lock(q->otg, 1);
    wr(HUBP(d, VP_SIZE), sh << 16 | sw);     wr(HUBP(d, VP_START), sy << 16 | sx);
    wr(HUBP(d, VP_SIZE) + 4, sh << 16 | sw); wr(HUBP(d, VP_START) + 4, sy << 16 | sx);
    wr(DSCL(d, SCL_AUTOCAL), 0);
    wr(DSCL(d, SCL_CONTROL), 0);
    wr(DSCL(d, SCL_RECOUT), y << 16 | x);
    wr(DSCL(d, SCL_RECOUT + 1), h << 16 | w);
    wr(DSCL(d, SCL_MPC_SIZE), t->h << 16 | t->w);
    wr(DSCL(d, SCL_LB_MEM), (C->major == 3 && C->minor == 2 ? 31u : 63u) << 8);
    for (u32 c = 0; c < 3; c += 2) {                /* luma's, chroma's */
        wr(DSCL(d, SCL_H_RATIO) + c, hr); wr(DSCL(d, SCL_H_INIT) + c, hi);
    }
    for (u32 c = 0; c < 4; c += 3) {
        wr(DSCL(d, SCL_V_RATIO) + c, vr); wr(DSCL(d, SCL_V_INIT) + c, vi); wr(DSCL(d, SCL_V_INIT_BOT) + c, vi + vr);
    }
    wr(DSCL(d, SCL_TAPS), 0x1111);
    wr(DSCL(d, SCL_2TAP), 0x00010001);
    mask(DSCL(d, SCL_MODE), 7, 1);
    /* the mixer as Linux has it for one picture smaller than the screen
       (mpc1_insert_plane): that one alone, opaque, black around it */
    wr(MPCC(q->mpcc, M_BOT), 15);
    mask(MPCC(q->mpcc, M_CONTROL), 0xFFFF00F3u, 0xFFFF0000u | 2u << 4 | 2);
    wr(MPCC(q->mpcc, M_LOCK), (u32)t->opp);
    for (u32 i = 0; i < 3; i++) wr(MPCC(q->mpcc, M_BG + i), 0);
    otg_lock(q->otg, 0);
}
static void scale_off(void)
{
    for (int i = 0; i < nsc; i++) pipe_restore(&scs[i]);
    if (sc_on) say("GPU scaling off");
    sc_on = nsc = 0;
}
static uint64_t bar0(void)
{
    u32 lo = K->pci_read(&gpu, 0x10);
    return ((lo & 6) == 4 ? (uint64_t)K->pci_read(&gpu, 0x14) << 32 : 0) | (lo & ~15u);
}
static int our_bar(uint64_t phys) { uint64_t b = bar0(); return b && phys >= b && phys - b < 256u << 20; }
/* The picture's path as the registers have it, once, when it isn't as expected */
static void path_log(void)
{
    static int done;
    if (done++) return;
    if (D) {
        for (u32 o = 0; o < 6; o++)
            printf("radhdmi: path %u: CRTC %08x | surface %08x %08x at %x%08x pitch %u | scaler %08x viewport %08x %08x overscan %08x %08x blend %08x\n", o,
                   rd(OTG(o, OTG_CONTROL)), rd(dreg(o, GRPH_ENABLE)), rd(dreg(o, GRPH_CONTROL)), rd(dreg(o, GRPH_ADDR_HIGH)), rd(dreg(o, GRPH_ADDR)),
                   rd(dreg(o, GRPH_PITCH)), rd(dreg(o, DSCL_MODE)), rd(dreg(o, D_VP_START)), rd(dreg(o, D_VP_SIZE)), rd(dreg(o, D_OVERSCAN)),
                   rd(dreg(o, D_OVERSCAN + 1)), rd(dreg(o, BLND_CONTROL)));
        return;
    }
    for (int o = 0; o < C->digs; o++)
        printf("radhdmi: path %d: OTG %08x OPTC %08x mux %08x | mixer %08x %08x %08x %08x lock %08x | HUBP %08x tiling %08x viewport %08x size %08x pitch %08x at %x%08x | DSCL %08x recout %08x %08x auto %08x\n", o,
               rd(OTG(o, OTG_CONTROL)), rd(OPTC(o, OPTC_SOURCE)), rd(P->mux + P->dmux * (u32)o),
               rd(MPCC(o, M_TOP)), rd(MPCC(o, M_BOT)), rd(MPCC(o, M_OPP)), rd(MPCC(o, M_CONTROL)), rd(MPCC(o, M_LOCK)),
               rd(HUBP(o, SURF_CONFIG)), rd(HUBP(o, SURF_TILING)), rd(HUBP(o, VP_START)), rd(HUBP(o, VP_SIZE)), rd(SURF_PITCH(o)), rd(SURF_ADDR(o) + 1), rd(SURF_ADDR(o)),
               rd(DSCL(o, SCL_MODE)), rd(DSCL(o, SCL_RECOUT)), rd(DSCL(o, SCL_RECOUT + 1)), rd(DSCL(o, SCL_AUTOCAL)));
}
static int scaler_show(u32 sx, u32 sy, u32 sw, u32 sh, u32 dx, u32 dy, u32 dw, u32 dh)
{
    struct vmd_screen now, s;
    if (sx == dx && sy == dy && sw == dw && sh == dh) { if (sc_on) scale_off(); return 0; }   /* back to normal */
    if (K->video_screen(&now, 0)) return -1;
    if (sw < 64 || sh < 64 || sx + sw > now.w || sy + sh > now.h || dw < sw || dh < sh || dx + dw > now.w || dy + dh > now.h) return -1;
    int was = sc_on;
    if (!sc_on) {
        find_pipes();
        nsc = 0;
        full_w = now.w; full_h = now.h;
        for (int i = 0; i < npipes; i++) {
            struct pipe *t = &pipes[i];
            int bad = pipe_screen(t, &s);
            if (s.w != now.w || s.h != now.h) { say("OTG %d: reads %ux%u, vmdos's screen is %ux%u", t->otg, s.w, s.h, now.w, now.h); continue; }
            /* the only output on, on the card vmdos's screen is on: that's it, wherever the firmware says it is */
            if ((bad || s.phys != now.phys) && !(npipes == 1 && our_bar(now.phys))) continue;
            struct scaled *q = &scs[nsc];
            q->otg = t->otg; q->dpp = t->dpp; q->mpcc = t->mpcc;
            if (D) {
                u32 p = (u32)t->dpp, lr, tb;
                for (int k = 0; k < NKEEPD; k++) q->scl[k] = rd(dreg(p, keep_dce[k]));
                lr = rd(dreg(p, D_OVERSCAN)); tb = rd(dreg(p, D_OVERSCAN + 1));
                q->bx = lr >> 16 & 0x1FFF; q->by = tb >> 16 & 0x1FFF;
                q->bw = t->w - q->bx - (lr & 0x1FFF); q->bh = t->h - q->by - (tb & 0x1FFF);
                if (q->bw > t->w || q->bh > t->h) { q->bx = q->by = 0; q->bw = t->w; q->bh = t->h; }
                if (q->bw < full_w || q->bh < full_h) { say("GPU scaling: OTG %d scales the picture down already", t->otg); continue; }
                pipes[nsc++] = *t;
                continue;
            }
            for (u32 k = 0; k < 3; k++) { q->mix[k] = rd(MPCC(q->mpcc, keep_m[k])); q->bg[k] = rd(MPCC(q->mpcc, M_BG + k)); }
            for (int k = 0; k < NKEEP; k++) q->scl[k] = rd(DSCL(q->dpp, keep_scl[k]));
            for (u32 k = 0; k < 6; k++) q->vp[k] = rd(HUBP(q->dpp, VP_START) + k);
            u32 st = rd(DSCL(q->dpp, SCL_RECOUT)), z = rd(DSCL(q->dpp, SCL_RECOUT + 1));
            q->bx = st & 0x1FFF; q->by = st >> 16 & 0x1FFF; q->bw = z & 0x3FFF; q->bh = z >> 16 & 0x3FFF;
            if ((rd(DSCL(q->dpp, SCL_AUTOCAL)) & 3) || !q->bw || !q->bh || q->bx + q->bw > t->w || q->by + q->bh > t->h) {
                q->bx = q->by = 0; q->bw = t->w; q->bh = t->h;      /* placed by the hardware: the whole screen */
            }
            if (q->bw < full_w || q->bh < full_h) { say("GPU scaling: OTG %d scales the picture down already", t->otg); continue; }
            pipes[nsc++] = *t;                      /* pipes[i] is scs[i]'s */
        }
        if (!nsc) {                                 /* vmdos is on another card? */
            if (our_bar(now.phys)) { path_log(); no("no output matches this screen"); }
            return -1;
        }
        npipes = nsc;
    }
    u32 dry = 0;                                    /* (some say so all the time: not our doing) */
    if (!was) for (int i = 0; i < nsc; i++) if (runs_dry(scs[i].otg) == 1) dry |= 1u << scs[i].otg;
    for (int i = 0; i < nsc; i++) pipe_scale(&scs[i], &pipes[i], sx, sy, sw, sh, dx, dy, dw, dh);
    for (int i = 0; i < nsc; i++) {                 /* it runs on, and the scaler gets its pixels in time? */
        int o = scs[i].otg, d = 1;
        for (int k = 0; k < 4 && d == 1; k++) d = runs_dry(o);     /* a few frames to settle */
        u32 m = D ? rd(dreg((u32)scs[i].dpp, DSCL_MODE)) & 3 : rd(DSCL(scs[i].dpp, SCL_MODE));
        if (d == 1 && (dry >> o & 1)) d = 0;
        if (d || (m & 7) != 1) {
            say("GPU scaling: OTG %d: OPTC %08x, DSCL mode %08x", o, D ? 0 : rd(OPTC(o, OPTC_GLOBAL)), m);
            scale_off();
            path_log();
            no(d < 0 ? "the output stopped" : d ? "the card runs out of pixels" : "the card didn't take it");
            return -1;
        }
    }
    if (!was) say("GPU scaling on: %ux%u -> %ux%u at %u,%u (OTG %d%s)", sw, sh, dw, dh, dx, dy, scs[0].otg, nsc > 1 ? " and others" : "");
    sc_on = 1;
    return 0;
}
static const struct vmd_scaler scaler = { "radhdmi (Radeon)", scaler_show };

/* ----------------------------------------------------- the commands */
static int control(int op, void *vbuf, unsigned len)
{
    char *buf = vbuf;
    if (op == VMD_CTL_STATUS) {
        int on = 0;
        for (int i = 0; i < nlinks; i++) on += links[i].on;
        int n = snprintf(buf, len, "radhdmi: Radeon %04x (%s, %s), HDMI sound %s\r\n", gpu_dev, C->name, engine(), on ? "on" : "off");
        for (int i = 0; i < nlinks && n + 2 < (int)len; i++) {
            char b[180];
            if (!links[i].on) continue;
            live(&links[i], b, sizeof b);
            n += snprintf(buf + n, len - (unsigned)n, "now: %s\r\n", b);
            u32 c[3], f = (u32)links[i].fe;
            sample_crc(&links[i], c);
            if (n + 2 < (int)len)
                n += snprintf(buf + n, len - (unsigned)n, "samples: %s (%08x %08x %08x), InfoFrame %08x: %08x %08x, status %08x %08x\r\n",
                              !((c[0] | c[1] | c[2]) & 1) ? "none counted" : c[0] == c[1] && c[1] == c[2] ? "silence" : "sound", c[0], c[1], c[2],
                              rd(DIG(f, info0)), rd(DIG(f, pkt) - 12), rd(DIG(f, pkt) - 11), rd(DIG(f, cs0)), rd(DIG(f, cs1)));
        }
        for (const char *s = logbuf; *s && n + 3 < (int)len; s++) {
            if (*s == '\n') buf[n++] = '\r';
            buf[n++] = *s;
        }
        buf[n < (int)len ? n : (int)len - 1] = 0;
        return 0;
    }
    if (op == VMD_CTL_SCAN) { snprintf(buf, len, "radhdmi: nothing to scan (VMMOD radhdmi on | off | screen | regs | planes)"); return 0; }
    char cmd[128];
    strncpy(cmd, buf, sizeof cmd - 1);
    cmd[sizeof cmd - 1] = 0;
    for (char *c = cmd; *c; c++) *c = (char)tolower(*c);           /* DOS users type in capitals */
    if (!strncmp(cmd, "off", 3)) {
        hdmi_off();
        snprintf(buf, len, "radhdmi: HDMI sound off");
        return 0;
    }
    if (!strncmp(cmd, "screen", 6)) {
        int back = strstr(cmd, "off") != 0, e = back ? screen_back() : screen_take();
        int snd = 0;
        for (int i = 0; i < nlinks; i++) snd |= links[i].on;
        if (!e && !back && !snd) snd = !hdmi_on();
        if (!e && KAPI_HAS(audio_use)) {            /* its sound goes along */
            struct vmd_pci a = { gpu.bus, gpu.dev, 1 };
            if (back) K->audio_use(0); else if (snd) K->audio_use(&a);
        }
        snprintf(buf, len, "radhdmi: %s%s%s", e ? "the screen stays where it is (VMMOD radhdmi says why)" :
                 back ? "vmdos is on the screen it booted on" : "vmdos is on the Radeon's monitor",
                 e || back ? "" : snd ? ", its sound too" : "; no HDMI sound: ", e || back || snd ? "" : silent);
        return e ? 1 : 0;
    }
    if (!strncmp(cmd, "colortest", 9)) {            /* does the monitor get our packets? */
        int n = 0;
        colortest = !colortest;
        for (int i = 0; i < nlinks; i++) if (links[i].on && links[i].our_avi) { send_avi(&links[i]); n++; }
        if (!n) colortest = 0;
        snprintf(buf, len, !n ? "radhdmi: no InfoFrame of ours is being sent" : colortest ?
                 "radhdmi: color test ON: wrong colors (green, pink) mean the monitor gets the packets; the same again: off" : "radhdmi: color test off");
        return n ? 0 : 1;
    }
    if (D && !strncmp(cmd, "planes", 6)) {
        int n = snprintf(buf, len, "FB %08x, BAR 0 %08x %08x", rd(D->fbloc), K->pci_read(&gpu, 0x10), K->pci_read(&gpu, 0x14));
        if (!sc_on) find_pipes();
        for (int i = 0; i < npipes && n < (int)len; i++) {
            u32 p = (u32)pipes[i].dpp;
            n += snprintf(buf + n, len - n, "\r\nCRTC %u %ux%u: surface %x%08x pitch %u control %08x swap %08x\r\n"
                          "  viewport %08x %08x overscan %08x %08x lock %08x\r\n"
                          "  scaler %08x taps %08x auto %08x H %08x %08x %08x V %08x %08x %08x", p, pipes[i].w, pipes[i].h,
                          (u32)(pipes[i].surf >> 32), (u32)pipes[i].surf, rd(dreg(p, GRPH_PITCH)), rd(dreg(p, GRPH_CONTROL)), rd(dreg(p, GRPH_SWAP)),
                          rd(dreg(p, D_VP_START)), rd(dreg(p, D_VP_SIZE)), rd(dreg(p, D_OVERSCAN)), rd(dreg(p, D_OVERSCAN + 1)), rd(dreg(p, BLND_LOCK)),
                          rd(dreg(p, DSCL_MODE)), rd(dreg(p, DSCL_TAPS)), rd(dreg(p, DSCL_AUTO)),
                          rd(dreg(p, DSCL_H_FILTER)), rd(dreg(p, DSCL_H_FILTER + 1)), rd(dreg(p, DSCL_H_FILTER + 2)),
                          rd(dreg(p, DSCL_V_FILTER)), rd(dreg(p, DSCL_V_FILTER + 1)), rd(dreg(p, DSCL_V_FILTER + 2)));
        }
        return 0;
    }
    if (!strncmp(cmd, "planes", 6)) {               /* the picture's path */
        int n = snprintf(buf, len, "FB %06x..%06x offset %06x, BAR 0 %08x %08x", rd(SEG2(P->fbloc)), rd(SEG2(P->fbloc) + 1), rd(SEG2(P->fbloc) + 2),
                         K->pci_read(&gpu, 0x10), K->pci_read(&gpu, 0x14));
        if (!sc_on) find_pipes();
        for (int i = 0; i < npipes && n < (int)len; i++) {
            int o = pipes[i].otg, d = pipes[i].dpp;
            n += snprintf(buf + n, len - n, "\r\nOTG %d %ux%u: HUBP %d surface %x%08x pitch %08x format %08x tiling %08x xbar %08x\r\n"
                          "  viewport %08x %08x OPTC %08x %08x lock %08x\r\n"
                          "  DSCL mode %08x taps %08x 2tap %08x autocal %08x recout %08x %08x MPC %08x LB %08x\r\n"
                          "  ratio %08x %08x init %08x %08x", o, pipes[i].w, pipes[i].h, d, (u32)(pipes[i].surf >> 32), (u32)pipes[i].surf,
                          rd(SURF_PITCH(d)), rd(HUBP(d, SURF_CONFIG)), rd(HUBP(d, SURF_TILING)), rd(HUBPRET(d)),
                          rd(HUBP(d, VP_START)), rd(HUBP(d, VP_SIZE)), rd(OPTC(o, OPTC_GLOBAL)), rd(OPTC(o, OPTC_SOURCE)), rd(OTG(o, P->lock)),
                          rd(DSCL(d, SCL_MODE)), rd(DSCL(d, SCL_TAPS)), rd(DSCL(d, SCL_2TAP)), rd(DSCL(d, SCL_AUTOCAL)),
                          rd(DSCL(d, SCL_RECOUT)), rd(DSCL(d, SCL_RECOUT + 1)), rd(DSCL(d, SCL_MPC_SIZE)), rd(DSCL(d, SCL_LB_MEM)),
                          rd(DSCL(d, SCL_H_RATIO)), rd(DSCL(d, SCL_V_RATIO)), rd(DSCL(d, SCL_H_INIT)), rd(DSCL(d, SCL_V_INIT)));
        }
        return 0;
    }
    if (!strncmp(cmd, "report", 6)) {               /* everything into the kernel log: DMESG > file */
        static char t[2048];
        strcpy(t, "regs"); control(VMD_CTL_SET, t, sizeof t); log_text(t);
        strcpy(t, "planes"); control(VMD_CTL_SET, t, sizeof t); log_text(t);
        snprintf(buf, len, "radhdmi: the registers are in the log now (DMESG > C:\\LOG.TXT keeps it)");
        return 0;
    }
    if (!strncmp(cmd, "regs", 4)) {
        int n = snprintf(buf, len, "BE");
        for (int s = 0; s < C->digs && n < (int)len; s++) n += snprintf(buf + n, len - n, " %08x/%x", rd(DIG(s, be)), rd(DIG(s, be) + 1));
        if (n < (int)len) n += snprintf(buf + n, len - n, "\r\nDTO %08x %u/%u", rd(DCCG_AUDIO_DTO_SOURCE), rd(DCCG_AUDIO_DTO0_PHASE), rd(DCCG_AUDIO_DTO0_MODULE));
        for (int i = 0; i < nlinks && n < (int)len; i++) {
            const struct link *l = &links[i];
            int f = l->fe, e = l->ep < 0 ? f : l->ep;
            n += snprintf(buf + n, len - n, "\r\nDIG %c FE %d OTG %d: %ux%u total %ux%u, %d Hz seen\r\n"
                          "  FE %08x HDMI %08x (was %08x) VBI %08x GEN %08x %08x GC %08x\r\n"
                          "  INFO %08x %08x ACR %08x %08x %08x APKT %08x\r\n"
                          "  AFMT %08x SRC %08x PKT %08x %08x MEM %08x\r\n"
                          "  endpoint %d: hot plug %08x speakers %08x PCM %08x config %08x\r\n"
                          "  now: HDMI status %08x, AFMT status %08x, CTS %u N %u, audio gating %08x",
                          'A' + l->be, f, l->otg, l->m.hdisp, l->m.vdisp, l->m.htot, l->m.vtot, l->hz_seen,
                          rd(DIG(f, fe)), rd(DIG(f, hdmi)), l->fw_hdmi, rd(DIG(f, vbi)), rd(DIG(f, gen0)), rd(DIG(f, gen1)), rd(DIG(f, gc)),
                          rd(DIG(f, info0)), rd(DIG(f, info1)), rd(DIG(f, acrp)), rd(DIG(f, acr) + 4), rd(DIG(f, acr) + 5), rd(DIG(f, apkt)),
                          D && D->noclock ? 0 : rd(DIG(f, afmt)), rd(DIG(f, src)), rd(DIG(f, pkt)), rd(DIG(f, pkt2)), L->amem ? rd(DIG(f, amem)) : 0,
                          e, az_rd(e, AZI_HOT_PLUG), az_rd(e, AZI_SPEAKERS), az_rd(e, AZI_DESCRIPTOR0), az_rd(e, AZI_CONFIG_DEFAULT),
                          rd(DIG(f, hdmi) + 1), rd(DIG(f, pkt) - 1), rd(DIG(f, acr) + 6) >> 12, rd(DIG(f, acr) + 7) & 0xFFFFF,
                          rd(D ? D->azgate : SEG2(0x3C2)));
        }
        return 0;
    }
    for (const char *a = cmd; *a; ) {
        while (*a == ' ') a++;
        if (!strncmp(a, "port=", 5)) {
            want_port = isdigit(a[5]) ? (int)strtoul(a + 5, 0, 10) - 1 : -1;
            if (want_port >= C->ddcs) want_port = -1;
        } else if (!strncmp(a, "norestart", 9)) {
            want_restart = 0;
        } else if (!strncmp(a, "force", 5)) {
            want_force = 1;
        } else if (!strncmp(a, "auto", 4)) {
            want_port = -1; want_force = 0;
        }
        while (*a && *a != ' ') a++;
    }
    int e = hdmi_on();
    want_restart = 1;                               /* (norestart: this once) */
    if (e) snprintf(buf, len, "radhdmi: no HDMI sound: %s", silent);
    else snprintf(buf, len, "radhdmi: HDMI sound on (Ctrl+Shift+F2 picks it)");
    return e ? 1 : 0;
}

/* ---------------------------------------------------------------- init */
static const struct chip *chip_of(u16 dev)
{
    for (unsigned i = 0; i < sizeof chips / sizeof chips[0]; i++)
        for (int k = 0; k < 24 && chips[i].ids[k]; k++) if (chips[i].ids[k] == dev) return &chips[i];
    return 0;
}

/* Card d, if it's one of these: its registers (BAR 5) mapped, C and L set */
static int open_card(const struct vmd_pci *d, u32 id)
{
    gpu = *d;
    gpu_dev = (u16)(id >> 16);
    C = chip_of(gpu_dev);
    if (!C) { say("Radeon %04x at %02x:%02x.%x isn't one it knows", gpu_dev, d->bus, d->dev, d->fn); return -1; }
    L = C->l;
    D = C->d;
    planes_of();
    K->pci_write(&gpu, 0x04, (K->pci_read(&gpu, 0x04) & 0xFFFF) | 0x06);   /* memory, bus master */
    mmio = (volatile u8 *)K->map_bar(&gpu, 5, 256 << 10);
    if (!mmio) { say("%04x at %02x:%02x.%x: can't map its registers", gpu_dev, d->bus, d->dev, d->fn); return -1; }
    say("Radeon %04x at %02x:%02x.%x: %s, %s", gpu_dev, d->bus, d->dev, d->fn, C->name, engine());
    return 0;
}

static int rad_init(const struct vmd_kapi *k)
{
    if (vmdlib_init(k, 64 << 10)) return 1;
    struct vmd_pci best = { 0, 0, 0 };
    u32 best_id = 0;
    for (int bus = 0; bus < 256; bus++)             /* the first card with an HDMI output lit, else the first */
        for (int dev = 0; dev < 32; dev++) {
            struct vmd_pci d = { (u8)bus, (u8)dev, 0 };
            u32 id = K->pci_read(&d, 0);
            if ((id & 0xFFFF) != 0x1002 || (K->pci_read(&d, 8) >> 24) != 0x03) continue;
            if (open_card(&d, id)) continue;
            find_links();
            if (!best_id || nlinks) { best = d; best_id = id; }
            if (nlinks) goto found;
        }
found:
    if (!best_id) { printf("radhdmi: no Radeon it knows\n"); vmdlib_exit(); return VMD_ERR_NODEV; }
    loglen = 0; logbuf[0] = 0;                      /* only the card taken, in VMMOD's text */
    if (open_card(&best, best_id)) { vmdlib_exit(); return 2; }
    if (KAPI_HAS(set_control)) K->set_control(control);
    if (KAPI_HAS(hda_quirk)) K->hda_quirk(&quirk);
    if (KAPI_HAS(audio_started)) K->audio_started(started);
    if (KAPI_HAS(audio_sounding)) K->audio_sounding(sounding);
    if (hdmi_on()) say("no HDMI sound now; VMMOD radhdmi on [port=N] [force] tries again");
    if (KAPI_HAS(video_screen)) K->video_scaler(&scaler);   /* scale=gpu, when vmdos is on this card */
    return 0;                                       /* loaded either way: it can try again */
}

const struct vmd_module vmd_module = { VMD_MAGIC, VMD_ABI, "radhdmi", "AMD Radeon HDMI: the firmware's picture, and its sound", 0, rad_init };
