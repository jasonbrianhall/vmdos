@ECHO OFF
REM Windows (for Workgroups) 3.11 on FreeDOS.   WFW         starts C:\WINDOWS
REM WFW /S C:\WFWDISK: adds FreeDOS to Windows Setup's list of computers
REM WFW /F: turns off SMARTDRV, which Windows' Setup adds (then restart)
REM WFW D:\WIN: Windows is there.   WFW /U [dir]: SYSTEM.INI's lines back
IF "%1"=="/S" GOTO SETUP
IF "%1"=="/s" GOTO SETUP
IF "%1"=="/F" GOTO FIX
IF "%1"=="/f" GOTO FIX
IF "%1"=="/U" GOTO UNDO
IF "%1"=="/u" GOTO UNDO
SET WFWDIR=%1
IF "%WFWDIR%"=="" SET WFWDIR=C:\WINDOWS
C:\WFW\WFWPREP %WFWDIR%
IF ERRORLEVEL 1 GOTO END
REM DOSLFN asks Windows for a driver there isn't: out, and back afterwards
SET WFWLFN=
C:\VMDOS\DOSLFN -U >NUL
IF NOT ERRORLEVEL 1 SET WFWLFN=1
C:\WFW\SHARE
C:\WFW\WFWPREP /C
IF ERRORLEVEL 1 GOTO BACK
REM /N: without WfW's network (its drivers need ifsmgr.386)
%WFWDIR%\WIN /N
C:\WFW\WFWPREP /V
:BACK
IF "%WFWLFN%"=="1" LH C:\VMDOS\DOSLFN.COM >NUL
SET WFWLFN=
GOTO END
:SETUP
C:\WFW\WFWPREP /S %2
GOTO END
:FIX
C:\WFW\WFWPREP /F
GOTO END
:UNDO
C:\WFW\WFWPREP /U %2
:END
SET WFWDIR=
