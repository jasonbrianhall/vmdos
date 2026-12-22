@ECHO OFF
PROMPT $P$G
PATH C:\;C:\VMDOS;C:\VMDOS\NET;C:\VMDOS\EXT4;C:\BIN
SET MTCPCFG=C:\VMDOS\NET\VMTCP.CFG
SET BLASTER=A220 I5 D1 T4 P330
SET DIRCMD=/O:GN
REM Sound Blaster 16 (16-bit sound; Creative's own programs like Parrot
REM want it): take the REM off the next two lines. SB Pro otherwise.
REM C:\VMDOS\VMSB 16 >NUL
REM SET BLASTER=A220 I5 D1 H5 P330 T6
REM Gravis UltraSound: take the REM off the next two lines. Games that see
REM ULTRASND use it in place of the Sound Blaster; for MIDI music on it
REM (Doom, ULTRAMID) they want Gravis's patches in C:\ULTRASND\MIDI.
REM SET ULTRASND=240,3,3,7,7
REM SET ULTRADIR=C:\ULTRASND
LH C:\VMDOS\SHSUCDX /Q /D:?VMCD0001 >NUL
REM Long file names (INT 21h 71xxh) on FAT drives and CDs: DOSLFN. Not
REM wanted? Put REM in front of the LH line. (VMDOSNET drives have their own.)
LH C:\VMDOS\DOSLFN.COM
REM Keyboard layout other than US: take the REM off and give yours (MKEYB /?
REM lists them: GR German, FR French, UK British ...).
REM LH C:\VMDOS\MKEYB.EXE GR
REM A folder QEMU shares (make run SHARE=dir) as drive V:, with long names:
REM VMDOSNET V: share
REM A Linux ext2/3/4 partition of vmdos's disks as L: (VMDOSNET lists them;
REM read-only, /RW to write): VMDOSNET L: LX1
REM An exFAT one (a USB stick) as X: the same way: VMDOSNET X: XF1 /RW
REM Mouse driver (CuteMouse): some games need it (Warcraft II), most don't,
REM since vmdos has a mouse built in. Not needed? Put REM in front of the LH line.
LH C:\VMDOS\CTMOUSE.COM
REM Volume (100% otherwise; Ctrl+Shift+F3/F4 change it as you go): take
REM the REM off and give yours.
REM C:\VMDOS\VMVOLUME 40 >NUL
REM Gamepad buttons as keys: VMJOY maps them and saves C:\VMDOS\VMJOY.CFG,
REM which this loads (nothing happens if there is none).

REM Set volume (0-100); 0 is mute
vmvolume 60

C:\VMDOS\VMJOY /L
ECHO.
ECHO FreeDOS on vmdos (virtual-8086 mode)
ECHO.
REM The desktop (games and programs with the mouse) at every start: take the
REM REM off. DESK starts it any time.
REM C:\VMDOS\DESK
