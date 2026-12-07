@echo off
setlocal
cd /d "%~dp0"
if exist "VideoCoverShell.dll" (
  "%SystemRoot%\System32\regsvr32.exe" /u /s "%~dp0VideoCoverShell.dll"
)
echo Thumbnail provider unregistration command completed.
echo Original video files and custom cover cache are not deleted.
pause
