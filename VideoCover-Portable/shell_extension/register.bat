@echo off
setlocal
cd /d "%~dp0"
if not exist "VideoCoverShell.dll" (
  echo [ERROR] VideoCoverShell.dll was not found in this folder.
  pause
  exit /b 1
)
"%SystemRoot%\System32\regsvr32.exe" "%~dp0VideoCoverShell.dll"
if errorlevel 1 (
  echo [ERROR] Registration failed. Confirm this is a 64-bit DLL.
  pause
  exit /b 1
)
echo Registration completed for the current Windows user.
echo Restart Windows Explorer and use Large or Extra large icons.
pause
