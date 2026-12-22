@ECHO OFF
PROMPT $P$G
PATH A:\;A:\VMDOS;A:\VMDOS\NET
SET MTCPCFG=A:\VMDOS\NET\VMTCP.CFG
SET BLASTER=A220 I5 D1 T4 P330
SET DIRCMD=/O:GN
LH A:\VMDOS\SHSUCDX /Q /D:?VMCD0001 >NUL
REM Long file names (INT 21h 71xxh) on FAT drives and CDs: DOSLFN. Not
REM wanted? Put REM in front of the LH line. (VMDOSNET drives have their own.)
LH A:\VMDOS\DOSLFN.COM >NUL
REM A folder QEMU shares (make run SHARE=dir) as drive V:, with long names:
REM VMDOSNET V: share
REM A Linux ext2/3/4 partition (VMDOSNET lists them): VMDOSNET L: LX1 /RW

REM Set volume (0-100); 0 is mute
vmvolume 60

LH A:\VMDOS\CTMOUSE.COM >NUL
ECHO.
ECHO FreeDOS on vmdos, from the built-in floppy (A:)
ECHO.
ECHO vmdos found no disk with FreeDOS (KERNEL.SYS) to use as C:, so it
ECHO started from this RAM floppy instead. Changes to A: are lost at power-off.
ECHO VMHD lists the PC's disks and puts a partition in a drive (VMHD C: 1).
ECHO The vmdos log (what it found, and why not C:): Ctrl+Shift+F10.
ECHO.
