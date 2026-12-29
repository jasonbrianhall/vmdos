Virtual Monitor DOS - Quick References
=======================

KEYBOARD SHORTCUTS (work in any game or at the DOS prompt)

  Ctrl+Shift+F2    Next sound output (PC Speaker, AC97, HDA, SB, or USB Audio)
  Ctrl+Shift+F3    Volume down 10%
  Ctrl+Shift+F4    Volume up 10%
  Ctrl+Shift+F5    Mute / unmute
  Ctrl+Shift+F6    Media console over the game, on / off: change CD
                     images, floppies and VMHD drives without leaving it
                     (type help; Esc closes it; the game keeps running).
                     "reboot" there restarts DOS without resetting the PC
                     (drives stay; "reboot 2": menu choice 2)
  Ctrl+Shift+F8    Scaling: sharp, smooth, xBRZ, widescreen (stretched to
                     fill the screen, no black bars), no scaling
  Ctrl+Shift+F9    Screenshot (kept in memory; save it with VMSHOT)
  Ctrl+Shift+F10   vmdos log over the game, on / off (the game keeps
                     running; Ctrl+Shift+arrows/PgUp/PgDn scroll it,
                     Ctrl+Shift+S saves it to C:\VMDOS\VMDOS.LOG)
  Ctrl+Shift+PgUp  Scrollback: page back through what scrolled off the DOS
                     screen (PgDn, Up/Down, Home/End too; the mouse
                     wheel scrolls it as well); any other key goes back
  Ctrl+Shift+C     Select text to copy: arrows move, Shift+arrows select
                     (PgUp goes into the scrollback), Enter copies, Esc
                     leaves. Or Ctrl+Shift and drag the mouse.
  Ctrl+Shift+V     Type the clipboard into DOS (the host's too, under
                     QEMU or virt-manager with the SPICE agent channel)
  Ctrl+Shift+F11   Slower (for games that run too fast)
  Ctrl+Shift+F12   Faster
  Ctrl+Shift+Del   Restart DOS in a moment, without resetting the PC
                     (drives stay). Twice within 3 s: the whole PC.
                     With a protected-mode program or Windows running,
                     press it twice (the first press only warns).
  Ctrl+Alt+Del     Restart the whole PC (DOS and Windows see it first)

  Changes show briefly at the top right of the screen.

DOS COMMANDS (in C:\VMDOS, on the PATH)

  DESK                  The desktop: start games and programs with the mouse.
                          Find Games looks through the drives; a right click on
                          a game has its speed, CD image and Sound Blaster. In
                          Files, click the address (or F4) and type a path,
                          C:\VMDOS; F2 renames. Settings has the screen size:
                          640 x 480 makes everything larger; Monitor changes its
                          real resolution (HSWHDMI, BSWHDMI: an HDMI monitor),
                          or lets it take each game's own while the game has the
                          whole screen. Long names need DOSLFN (AUTOEXEC.BAT).
                          It isn't in memory while a game runs. The DOS Prompt
                          opens in a window. Click the desktop, a taskbar button
                          or Start, or minimize it, and it waits in the taskbar,
                          with its directory and text; X or EXIT closes it. A
                          program in it has to be quit first: DOS runs one at a
                          time. Alt+Enter (or Ctrl+Shift+Enter) gives it the
                          whole screen and back. Drag it by its title; its right
                          and bottom edges resize it. A game in the window has
                          the mouse: Ctrl+Shift+F1, or Alt+Enter twice, frees
                          it, a click in the game gives it back. A game started
                          full screen goes into a window with Ctrl+Shift+Enter;
                          a right click on it has Play in a Window. To start
                          with the desktop, take the REM off its line at the end
                          of C:\AUTOEXEC.BAT
                          (uses DOS/32 Advanced DOS Extender technology)
  VMSHOT [file]         Save the last Ctrl+Shift+F9 screenshot as a BMP
                          (default VMSHOT.BMP)
  VMRES [COLSxROWS]     Show or set the text screen size, for SSH and the rest
                          (VMRES 80x50, VMRES 132x43, VMRES 25 goes back;
                          VMRES 1024x768 fills that resolution: 128x48)
  VMSPEED [speed]       Show or set the speed: VMSPEED 386, VMSPEED 486, VMSPEED P90,
                        percent (VMSPEED 5), VMSPEED FULL; VMSPEED /? lists them
  VMCACHE [/Z]          Show C:'s disk caches: size, use, hits (/Z: hits back to 0)
  VMVOLUME [percent]    Show or set the volume (VMVOLUME 40; VMVOLUME MUTE,
                          VMVOLUME ON). In AUTOEXEC.BAT it's set every boot
  VMPOWER [/V]          A laptop's battery: charge, time left, plugged in or not
  VMTEMP                The CPU's temperature and load; VMTEMP COOL: turbo off
  CWSDPMI               For DJGPP programs in VMHV; they start it themselves.
                        (C) 1995-2010 CW Sandmann; you have the right to its
                        source, csdpmi7s.zip at www.delorie.com/djgpp
                          (/V: capacity now and when new, power, voltage)
  DMESG                 vmdos's log (DMESG > LOG.TXT, DMESG | MORE)
  DMESG /K              Make C:\VMDOS\VMDOS.LOG: vmdos saves its log there
                          when it stops, or on Ctrl+Shift+S in the log
                          (for a crash or hang: read it after restarting)
  LSPCI [/V] [/X]       The PCI devices (/V details, /X config space in hex)
  LSUSB [/V]            The USB controllers and devices (/V classes)
  VMCD                  List CD drives and images
  VMCD F: C:\ISOS\X.ISO Put an ISO (or CUE sheet) in a CD drive (has to be on C:)
  VMFD A: DISK1.IMG     Put a floppy image in A: or B: (/E takes it out,
                          /R read-only, /BOOT boots it; will only boot 16 bit code)
  VMHD                  List other disks' partitions
  VMHD D: 3             Put partition 3 in D: (/R read-only, /E out)
  VMPKT                 Packet driver for the network card (INT 60h)
  VMIPX                 IPX for network games (load VMPKT first)
  VMNIC [n | AUTO]      List the network cards, or pick the one to use
  VMDOSNET X: XF1 /RW   An exFAT partition (USB sticks, SD cards) as drive X:
                          (VMDOSNET lists them; read-only without /RW). For every
                          start, put the line in C:\AUTOEXEC.BAT
  VMMOD LOAD ATH9K      Load a driver from C:\LIB\MODULES or a folder in it
                          (NIC, WIFI, VIDEO, ...; ATH9K: Atheros WiFi,
                          RTLWIFI: Realtek, BCM43XX and BRCMSMAC:
                          Broadcom, BCM43XX says which;
                          VMMOD alone lists what's loaded)
  VMMOD LOAD HSWHDMI    Intel Haswell and Broadwell (HD 5xxx, 6000) graphics:
                          light the HDMI port (the panel's
                          picture, and its sound: Ctrl+Shift+F2 picks it);
                          VMMOD HSWHDMI shows what it did, VMMOD HSWHDMI OFF,
                          VMMOD HSWHDMI ON MODE=1280x720 PORT=C; it also
                          lets scale=gpu (Ctrl+Shift+F8) scale on the card
  VMMOD LOAD BSWHDMI    The same for Intel Braswell and Cherry Trail (Celeron
                          and Pentium N3xxx/J3xxx, Atom x5/x7): VMMOD BSWHDMI,
                          VMMOD BSWHDMI OFF, VMMOD BSWHDMI ON MODE=1280x720;
                          scale=gpu works with one screen lit
  VMMOD LOAD SNBHDMI    Intel Sandy and Ivy Bridge graphics (HD 2000 to 4000):
                          lets scale=gpu (Ctrl+Shift+F8) scale on the card,
                          and sound on an HDMI monitor lit at boot;
                          VMMOD SNBHDMI, VMMOD SNBHDMI OFF
  VMMOD LOAD SKLHDMI    Intel Skylake to Comet Lake graphics (HD 5xx, UHD 6xx):
                          lets scale=gpu (Ctrl+Shift+F8) scale on the card;
                          VMMOD SKLHDMI, VMMOD SKLHDMI OFF, VMMOD SKLHDMI REPORT
                          (into DMESG). No HDMI sound or port lighting yet
                          VMMOD SKLHDMI RES: an HDMI monitor's resolutions,
                          RES 1280x720 sets one (DESK's Settings has them too),
                          RES 0 goes back
                          VMMOD SKLHDMI MODES: with GPU scaling on, an HDMI
                          monitor gets each DOS mode's own resolution, or the
                          nearest it has; MODES OFF: the first one always
  VMMOD LOAD NVHDMI     NVIDIA cards (GeForce 600 to RTX 40): sound on the HDMI
                          monitor (Ctrl+Shift+F2 picks it); VMMOD NVHDMI shows
                          what it did, VMMOD NVHDMI OFF, VMMOD NVHDMI ON FORCE
                          (GTX 16 to RTX 30: scale=gpu, Ctrl+Shift+F8, too,
                          and VMMOD NVHDMI MODES, as for SKLHDMI)
  VMMOD LOAD RADHDMI    AMD Radeons (HD 7790, R9 290 and RX 400 to RX 7000,
                          Vega, A-series and Ryzen graphics): the same; VMMOD RADHDMI, VMMOD RADHDMI OFF. Both can be
                          loaded, for a machine with one of each
                          VMMOD RADHDMI SCREEN moves vmdos onto the Radeon's
                          monitor, and the sound (SCREEN OFF: back); scale=gpu
                          works there
  VMWIFI                Pick a wireless network and join it (any wireless driver):
                          VMWIFI "name" passphrase, /L lists, /S status, /D leaves
  UPGRADE               Get the newest vmdos from GitHub (after STARTNET): only the
                          kernel, or everything. Files you edited (AUTOEXEC.BAT,
                          ...) are kept unless you choose the new ones;
                          UPGRADE /? lists its options
  VMSB                  Menu of sound outputs: press its number to switch
                          (shows which Sound Blaster, too)
  VMSB 16 | PRO         Sound Blaster 16 or Pro
  VMSB OUT n            Play through output n without the menu, or
                          VMSB OUT HDMI | HDA | USB | AC97 | SB | SPEAKER
                          (HDMI is used by default when a monitor is found; put
                          VMSB OUT HDA in AUTOEXEC.BAT to prefer the speakers)
  VMMIC [n | OFF | AUTO] List the microphones (each jack, and USB), or pick one
  VMSB MIC              Mic level meter (written for parrot but the parrot game doesn't
                          work because of the way it handles audio)

NETWORK: TCP/IP, IPv4 AND IPv6 (in C:\VMDOS\NET; STARTNET loads it all)

  DHCP [-4 | -6]        Get addresses (DHCPv4; IPv6 router, SLAAC, DHCPv6)
  VMTCP                 Show the settings (C:\VMDOS\NET\VMTCP.CFG)
  VMTCP IPADDR 1.2.3.4  Set one by hand (IPV6ADDR 2001:db8::5/64, ...)
  PING [-4 | -6] host   Ping a name or address
  NSLOOKUP name         Look up a name (-type=MX, AAAA, ...; or an address)
  NTPDATE [server]      Set the clock from NIST's time servers (or the one
                          given; -q only shows it). Local time: SET TZ=...,
                          e.g. SET TZ=EST5EDT,M3.2.0,M11.1.0 (else UTC)
  VMIPXBOX SERVER       Play IPX games with DOSBox players: they IPXNET
                          CONNECT to this PC; VMIPXBOX CONNECT host joins a
                          DOSBox server. vmdos keeps it running: then load
                          VMIPX and start the game. VMIPXBOX STOP ends it.

  WGET URL [FILE]  Download over HTTP or HTTPS (after STARTNET; -k: don't
                   check the certificate)
  CURL URL         curl: HTTP(S), FTP(S); curl -O URL saves it (after
                   STARTNET; -k: don't check the certificate)
  LYNX [URL]       Browse the web, text mode (after STARTNET; arrows follow
                   links, G opens a URL, Q quits; LYNX -dump URL > F.TXT
                   saves a page as text; the mouse clicks links).
                   Settings: C:\VMDOS\NET\LYNX.CFG
  OPENSSL ...      OpenSSL 3: DGST -sha256 FILE, GENPKEY, REQ, X509, VERIFY,
                   ENC, S_CLIENT -connect host:443 (OPENSSL HELP lists them)

  Remote prompt (off unless asked for): boot with remote=23 (remotepw=WORD for a password), run
  STARTNET, then "telnet <DOS's address>" from another computer shows this
  screen and types into it. Plain telnet: for your own network only.

SCREEN RESOLUTION AND SCALING

  vmdos can't switch the PC's real screen mode while DOS runs: the
  firmware only sets modes before the kernel starts, and switching later
  would need a driver for each graphics card. So the screen mode is
  picked once at boot (boot menu, "screen resolution", or vga=) and every
  DOS mode is scaled into it. Your monitor would scale anyway: a flat
  panel only shows its own size. 640x480 games look best at vga=640x480
  (drawn 1:1, the monitor stretches it) or vga=max (vmdos scales, the
  monitor doesn't).

BOOT OPTIONS

  Set when building the stick:  make esp KARGS="scale=smooth speed=50"
  or add them on the stick: EFI\VMDOS\VMDOS.CFG (one line, options
  separated by spaces) for a UEFI boot, the multiboot lines in
  BOOT\GRUB\GRUB.CFG for a legacy BIOS boot. The log's "cmdline:" line
  shows what the kernel got.

  Screen
    (default)      Whole-pixel scaling to the largest 4:3 box that fits
    scale=smooth   Blended (bilinear) scaling; Ctrl+Shift+F8 steps the modes
    scale=sharp    Whole-pixel scaling, no blending (the default)
    scale=off      No resampling: 640x480 is drawn 1:1, centered, with
                   black borders (whole multiples on bigger screens)
    aspect=fill    Stretch to the whole screen (Ctrl+Shift+F8's widescreen)
    nowc           Framebuffer not write-combining
    vga=ask        UEFI: list the screen modes at boot and ask which
    vga=N          UEFI: screen mode N (the number vga=ask shows)
    vga=WxH        UEFI: the mode of that size (vga=640x480)
    vga=max        UEFI: the largest mode (usually the panel's own size)
                   On a legacy BIOS boot, pick the size in the boot menu
                   instead ("screen resolution"), which UEFI has too.
    text=132x50    The DOS prompt's size from boot (VMRES's sizes; text=50
                   is 80x50, text=1920x1080 is 240x67)
  Speed
    speed=N        Run at N% of full speed from boot
  Sound
    audio=usb|hda|hdmi|ac97|sb|off   Pick the sound output
    latency=ms     Sound buffer length
    sb16=1         Sound Blaster 16 instead of Pro
    gus=off        No Gravis UltraSound (gus=260: at 260h; 240h otherwise)
  Memory
    noxms          No XMS driver (also in the boot menu)
    xms=MB  ems=MB  ems=0  dpmi=MB
  Disks
    cd=/ISOS/GAME.ISO     ISO in the CD drive at boot
    cdrives=N             Up to 4 CD drives
    fda=/DISKS/BOOT.IMG   Floppy image in A: at boot (boot=a boots it)
    diskcache=MB          C: cache (0 turns it off; not given: chosen from the RAM)
    wcache=MB             C: write-back cache (0: write through; not given: chosen from the RAM)
    usb=off  ide=off  ehci=off  c=ram
    volume=N              start at N% volume (as VMVOLUME N)
    automute=off          laptop speakers stay on with headphones plugged in
  Gamepads
    gravis=A       Joystick A a Gravis GamePad Pro (GrIP: all ten buttons
                   in games that support it); gravis=AB for B too. VMJOY's
                   G key and VMJOY GRAVIS=AB change it at the DOS prompt.
  Trouble
    debug=1|2|3    More in the log
    mouselog       Log the mouse driver's calls
    nodeferirq     DPMI games: timer and mouse in the middle of DOS calls
    norouteirq     DPMI games: IRQs from real mode via real-mode handlers
    bootlog=off    No boot messages on screen

More: README.md and TECHNICAL.md at https://github.com/jasonbrianhall/vmdos
