Windows for Workgroups 3.11 on FreeDOS under vmdos
(You need your own copy of Windows; there is none in here.)

INSTALL
 1. Copy this folder to C:\WFW, run C:\WFW\INSTALL, restart.
 2. Start FreeDOS with menu choice 1 and type C:\WFW\WFW
    (Windows elsewhere: C:\WFW\WFW D:\WINDOWS)
Always start Windows with WFW, not WIN: without SHARE, or with ifsmgr.386,
vcache.386 and vshare.386 on, it crashes on FreeDOS. WFW sees to both.

INSTALLING WINDOWS ITSELF
 Copy its disks to a folder, say C:\WFWDISK. C:\WFW\WFW /S C:\WFWDISK then
 adds "FreeDOS (vmdos)" to the list of computers in its Setup: choose it
 there, and "Return to MS-DOS" at the end.
 Setup adds SMARTDRV to AUTOEXEC.BAT. Windows can't start with it on FreeDOS
 ("KRNL386.EXE. The file was not found"), and vmdos caches the disk itself:
 C:\WFW\WFW /F turns it off. Then restart.

UNDO
 C:\WFW\WFW /U turns the SYSTEM.INI lines WFW turned off on again (for
 shell=kernel, which needs none of this).
 The old kernel back: COPY /Y C:\KERNEL.OLD C:\KERNEL.SYS

KNOWN
 No Windows network (file sharing): its drivers need ifsmgr.386.
 After STARTNET, Windows says it can't find LFNXLAT.386: press a key.
 FreeDOS can damage a file that is open for writing twice and cut short.
 Keep backups.

SOURCES
 KERNEL.SYS: the FreeDOS kernel, github.com/FDOS/kernel, with SRC\KERNEL.PAT.
 GPL-2.0-or-later (SRC\COPYING).
 SHARE.COM: github.com/FDOS/share. GPL-2.0 or MIT.
 The commits they are built from: SRC\COMMITS.TXT. All of it is built by
 tools/build-wfw.sh in github.com/jasonbrianhall/vmdos.
