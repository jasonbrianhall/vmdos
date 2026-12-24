/* vmd.h: loadable kernel modules (.VMD), the interface between vmdos and them.

   A module is a relocatable 32-bit ELF object (ld -r), loaded after boot by
   VMMOD.COM from DOS (usually C:\LIB\MODULES\<KIND>\NAME.VMD: NIC, WIFI, VIDEO ...). The kernel lays its
   sections out in its own memory, applies the R_386_32 / R_386_PC32 / PLT32
   relocations, finds the global symbol "vmd_module" (a struct vmd_module)
   and calls its init with the kernel's function table.

   Modules may not refer to anything in the kernel by name: every service
   they get is in struct vmd_kapi, so the kernel exports no symbols and its
   internals can change freely. Undefined symbols make the load fail.
   (libgcc is linked into the module: 64-bit division etc.)

   Bump VMD_ABI when a change breaks existing modules (a field removed or
   moved, a meaning changed). Adding fields at the end of vmd_kapi doesn't:
   check kapi->size for those. */
#ifndef VMD_H
#define VMD_H

#include <stdint.h>
#include <stddef.h>

#define VMD_MAGIC 0x31444D56u       /* "VMD1" */
#define VMD_ABI   2                 /* 2: vmd_netdev_ops.wifi */

#ifdef __cplusplus
extern "C" {
#endif

struct vmd_pci { uint8_t bus, dev, fn; };

/* ---- wireless cards: what every wireless driver offers, so one tool
   (VMWIFI.EXE, through INT 2Fh AX=5677h) works with all of them. The
   records are the same bytes in DOS (net/vmwifi/vmwifi.h): packed, fixed
   sizes. ---- */
enum {                              /* vmd_wifi_net.security, vmd_wifi_status.security */
    VMD_WIFI_OPEN = 0, VMD_WIFI_WEP = 1, VMD_WIFI_WPA = 2, VMD_WIFI_WPA2 = 3,
    VMD_WIFI_ENTERPRISE = 4,        /* 802.1X: listed, not joinable */
};
enum {                              /* signal units */
    VMD_WIFI_SIG_NONE = 0, VMD_WIFI_SIG_DBM = 1,
    VMD_WIFI_SIG_DB = 2,            /* above the noise floor */
    VMD_WIFI_SIG_REL = 3,           /* 0..signal_max */
};
struct vmd_wifi_net {               /* 48 bytes: a network a scan saw */
    char ssid[33];                  /* NUL-ended; "" hidden */
    uint8_t bssid[6];
    uint8_t channel;
    int8_t signal;
    uint8_t sigtype, sigmax;
    uint8_t security;
    uint8_t _pad[4];
} __attribute__ (( packed ));
enum {                              /* vmd_wifi_status.state */
    VMD_WIFI_OFF = 0,               /* radio off / no network asked for */
    VMD_WIFI_SEARCHING = 1,         /* looking for the network */
    VMD_WIFI_JOINING = 2,           /* found: authenticating, associating, handshaking */
    VMD_WIFI_JOINED = 3,
    VMD_WIFI_FAILED = 4,            /* the last try failed (error, error_text): it tries again */
};
struct vmd_wifi_status {            /* 96 bytes */
    uint8_t state;
    uint8_t security;
    uint8_t channel;
    int8_t signal;
    uint8_t sigtype, sigmax;
    uint8_t bssid[6];
    char ssid[33];                  /* the one asked for (joined, when JOINED) */
    uint8_t _pad1;
    int16_t error;                  /* the driver's code for the last failure (0: none) */
    char error_text[48];            /* what it means, for people */
} __attribute__ (( packed ));

struct vmd_card;
struct vmd_wifi_ops {
    int (*scan_start)(struct vmd_card *c);                          /* 0: started */
    int (*scan_results)(struct vmd_card *c, struct vmd_wifi_net *n, int max);   /* how many, or -VMD_CTL_PENDING while it scans */
    int (*connect)(struct vmd_card *c, const char *ssid, const char *key);  /* 0: trying (status says how it goes); key "": open */
    int (*status)(struct vmd_card *c, struct vmd_wifi_status *s);
    int (*disconnect)(struct vmd_card *c);                          /* leave the network, radio off */
};

/* One network card driven by a module. The kernel allocates it (zeroed),
   fills the PCI fields and ops, and calls ops->start; start fills mac[],
   name[] and priv. */
struct vmd_netdev_ops;
struct vmd_card {
    const struct vmd_netdev_ops *ops;
    struct vmd_pci pci;
    uint16_t vendor, device, sub_vendor, sub_device;
    uint8_t mac[6];
    char name[20];
    void *priv;                     /* the module's */
    void *kernel;                   /* the kernel's (its Card) */
};

/* As NicDriver (net.hpp). 0/1 for booleans. */
struct vmd_netdev_ops {
    int  (*match)(uint32_t id, uint32_t sub);          /* PCI vendor | device << 16, subsystem */
    int  (*start)(struct vmd_card *c);
    int  (*link)(struct vmd_card *c);                  /* associated / cable in */
    void (*set_mode)(struct vmd_card *c, int m);       /* packet driver receive mode 1..6 (1: nothing) */
    void (*set_mac)(struct vmd_card *c, const uint8_t *a);
    void (*poll)(struct vmd_card *c);                  /* the active card, every tick */
    int  (*send)(struct vmd_card *c, const uint8_t *frame, unsigned len);   /* an Ethernet II frame */
    void (*tick)(struct vmd_card *c);                  /* every card, every tick (0: none) */
    int  (*control)(struct vmd_card *c, int op, void *buf, unsigned len);   /* VMMOD's commands (0: none) */
    const struct vmd_wifi_ops *wifi;                   /* a wireless card's (0: wired) */
};

/* control ops (VMMOD.COM passes them through: INT 2Fh AX=564Fh BL=9) */
enum {
    VMD_CTL_STATUS = 1,             /* buf: text out (what VMMOD prints) */
    VMD_CTL_SET    = 2,             /* buf: "key=value" in (ssid=..., key=...) */
    VMD_CTL_SCAN   = 3,             /* buf: text out: the networks seen */
};
/* control's return: 0 done, VMD_CTL_PENDING not yet (VMMOD waits a moment
   and asks again: time doesn't pass inside the call), else an error */
#define VMD_CTL_PENDING 2

/* HD Audio quirks a driver module supplies (vmd_kapi.hda_quirk): what a
   chip needs beyond the HD Audio spec, kept out of the kernel. Either may be 0. */
struct vmd_hda_quirk {
    /* a controller, before its reset: its PCI ids and registers */
    void (*controller)(uint16_t vendor, uint16_t device, volatile void *regs);
    /* a codec (vendor << 16 | device): nid 0 when it is found, before its
       widgets are read; else a digital (HDMI/DP) pin just powered on.
       verb(nid, verb, payload): a 12-bit verb with an 8-bit payload */
    void (*codec)(uint32_t id, int nid, uint32_t (*verb)(int nid, uint32_t verb, uint32_t payload));
};

/* A video driver's scaler (vmd_kapi.video_scaler): vmdos draws the picture
   at the size a VGA card puts out, and the card stretches it to the screen.
   show(): framebuffer rectangle (sx,sy,sw,sh) shown in the screen box
   (dx,dy,dw,dh), both in framebuffer pixels; the whole framebuffer in
   itself is back to normal. 0: done; else it can't (vmdos scales it).
   Called from the video CPU, at a mode change or a scale setting. */
struct vmd_scaler {
    const char *name;
    int (*show)(uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh,
                uint32_t dx, uint32_t dy, uint32_t dw, uint32_t dh);
};

/* The screen vmdos draws on (vmd_kapi.video_screen): a linear framebuffer,
   32 bits a pixel, 8 a color */
struct vmd_screen {
    uint64_t phys;
    uint32_t w, h, pitch;           /* pitch: bytes */
    uint8_t bpp, rpos, gpos, bpos;  /* bpp: bits; where each color's lowest bit is */
};

/* A video driver that sets the monitor's mode (vmd_kapi.video_modes).
   list(): the modes the monitor on vmdos's screen takes, the monitor's own
   first: how many (0: none it can set, or the screen is another card's).
   set(): one of them; vmdos then draws at that size (the driver calls
   video_screen); 0, 0, 0: all as it was before the first set(). 0: done;
   else the picture is as it was, as far as the driver could. Both from ordinary code, not an interrupt. */
struct vmd_mode {
    uint16_t w, h, hz;
    uint16_t flags;                 /* 1: set now; 2: the monitor's own */
};
struct vmd_modes {
    const char *name;
    int (*list)(struct vmd_mode *m, int max);
    int (*set)(int w, int h, int hz);
};

struct vmd_kapi {
    uint32_t size;                  /* sizeof(struct vmd_kapi) of the kernel: newer fields past it are missing */
    uint32_t abi;                   /* VMD_ABI */

    void (*log)(const char *fmt, ...);                 /* the kernel log (DMESG, serial) */
    void (*logv)(const char *fmt, __builtin_va_list ap);

    /* memory: page-aligned and zeroed, identity-mapped below 4 GiB (the
       address is the bus address: usable for DMA as it is) */
    void *(*page_alloc)(uint32_t bytes);               /* 0 when out */
    void (*page_free)(void *p, uint32_t bytes);

    /* time */
    void (*udelay)(uint32_t us);                       /* busy wait */
    volatile uint32_t *ticks;                          /* milliseconds since boot (wraps) */

    /* PCI */
    uint32_t (*pci_read)(const struct vmd_pci *d, int off);              /* 32 bits, off & ~3 */
    void (*pci_write)(const struct vmd_pci *d, int off, uint32_t v);
    volatile void *(*map_bar)(const struct vmd_pci *d, int bar, uint32_t len);   /* a memory BAR, mapped */
    int (*pci_d0)(const struct vmd_pci *d);            /* wake it to D0 (the state it was in, -1: no PM) */

    /* network cards: the kernel scans PCI class 02 (any subclass) for
       devices ops->match takes that no driver has, and starts them */
    int (*register_netdev)(const struct vmd_netdev_ops *ops);   /* cards started */
    void (*rx)(struct vmd_card *c, const uint8_t *frame, unsigned len);   /* an Ethernet II frame in */
    int (*rx_room)(struct vmd_card *c);                /* room for another */

    /* firmware VMMOD put in the kernel (from C:\LIB\FIRMWARE, the Linux
       /lib/firmware paths): 0 when there's none by that name */
    const void *(*firmware)(const char *name, uint32_t *len);

    /* ---- added later: check size > offsetof(field) before using these ---- */

    /* any physical address (ACPI tables, firmware-reserved memory), mapped
       uncached; 0 if it can't be */
    volatile void *(*map_phys)(uint64_t phys, uint32_t len);

    /* a module that drives no network card: its VMMOD commands (VMMOD name
       [args]), as vmd_netdev_ops.control without the card. Call from init. */
    int (*set_control)(int (*fn)(int op, void *buf, unsigned len));

    /* a module's HD Audio quirks (struct vmd_hda_quirk), called by the
       kernel's HD Audio code from then on; one per module, 0 removes it */
    int (*hda_quirk)(const struct vmd_hda_quirk *q);

    /* graphics drivers: look again for HDMI/DisplayPort audio outputs (a
       port just lit, its audio enabled); how many outputs there are now */
    int (*audio_rescan)(void);

    /* a video driver's scaler (struct vmd_scaler): scale=gpu, or
       Ctrl+Shift+F8's "GPU scaling" step, use it; 0 removes them all.
       With several (a driver per card) each is asked, newest first, until
       one's show() does it: it must refuse a screen that isn't its card's
       (video_screen says which vmdos draws on) */
    int (*video_scaler)(const struct vmd_scaler *s);

    /* the screen vmdos draws on: into *now (0: not wanted); then, with to,
       onto that one from now on (another card's framebuffer; the old one is
       left black). 0: done. Call it from init or control; asking alone
       is fine in a scaler's show() too */
    int (*video_screen)(struct vmd_screen *now, const struct vmd_screen *to);

    /* why a scaler's show() refuses, in a few words: the note on the
       screen after Ctrl+Shift+F8 says it. Not for a screen that is another
       card's */
    void (*scaler_why)(const char *why);

    /* play through the HDMI/DP output of this HD Audio controller (after
       an audio_rescan asked for before it); 0: back to what played before */
    void (*audio_use)(const struct vmd_pci *hda);

    /* fn is called each time a stream has just started playing through an
       HDMI/DP output (hda: its controller): the graphics side can see that
       the samples arrive. One per module */
    int (*audio_started)(void (*fn)(const struct vmd_pci *hda));

    /* a video driver that shows vmdos's picture on more than one screen
       (the panel and an HDMI one): n of them, and select(which) to show
       0 all, or only screen 1..n (the others blanked). Ctrl+Shift+F8's GPU
       scaling then steps: all screens, screen 1 only, ... screen n only.
       n < 2 (or select 0): one step, as before. */
    int (*scaler_screens)(int n, int (*select)(int which));

    /* as audio_started, once half a second of sound that isn't silence has gone
       to that output since it started: what arrives can be judged */
    int (*audio_sounding)(void (*fn)(const struct vmd_pci *hda));

    /* a video driver that can change the monitor's resolution (struct
       vmd_modes); one per driver, the newest asked first */
    int (*video_modes)(const struct vmd_modes *m);
};

/* init's return values the kernel and VMMOD know (others: "failed") */
#define VMD_ERR_NODEV 11            /* no device it drives was found */

/* A module may also define this global: the firmware VMMOD should bring,
   once the module has looked at the hardware (one driver for many chips with
   a file each). Called when the module is linked, before init, instead of
   using the fixed list below; 0-terminated, 0: none.
     const char *const *vmd_firmware(const struct vmd_kapi *k); */

struct vmd_module {
    uint32_t magic;                 /* VMD_MAGIC */
    uint32_t abi;                   /* VMD_ABI it was built for */
    const char *name;               /* "ath9k" */
    const char *desc;               /* one line for VMMOD's list */
    const char *const *firmware;    /* files under C:\LIB\FIRMWARE it may want (0-terminated; 0: none) */
    int (*init)(const struct vmd_kapi *k);             /* 0: loaded; else an error (the module is dropped) */
};

#ifdef __cplusplus
}
#endif
#endif
