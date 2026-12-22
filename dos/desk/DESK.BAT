@ECHO OFF
REM The desktop: start games and programs with the mouse (dos/desk).
REM It isn't in memory while a game runs: it ends, and starts again after.
:LOOP
C:\VMDOS\VMDESK.EXE /B
IF NOT ERRORLEVEL 1 GOTO END
CALL C:\VMDOS\DESKRUN.BAT
GOTO LOOP
:END
IF EXIST C:\VMDOS\DESKRUN.BAT DEL C:\VMDOS\DESKRUN.BAT
