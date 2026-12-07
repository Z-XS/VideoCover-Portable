@echo off
setlocal EnableExtensions
chcp 65001 >nul
pushd "%~dp0"
set "ROOT=%~dp0"
set "FFMPEG_BIN=%ROOT%ffmpeg\bin"

rem Try the user's WinGet Gyan.FFmpeg installation automatically before prompting.
if not exist "%FFMPEG_BIN%\ffmpeg.exe" if defined LOCALAPPDATA (
  for /d %%P in ("%LOCALAPPDATA%\Microsoft\WinGet\Packages\Gyan.FFmpeg*") do (
    for /d %%V in ("%%~fP\ffmpeg-*\bin") do (
      if exist "%%~fV\ffmpeg.exe" set "FFMPEG_BIN=%%~fV"
    )
  )
)

echo ======================================================
echo       VideoCover Portable - Build and Package
echo ======================================================
echo.
where cmake >nul 2>nul
if errorlevel 1 (
  echo [ERROR] CMake was not found.
  echo Open the VS 2022 x64 Native Tools Command Prompt and try again.
  pause
  popd
  exit /b 1
)

if not exist "%FFMPEG_BIN%\ffmpeg.exe" (
  echo ffmpeg.exe was not found in the package ffmpeg\bin folder.
  echo Enter the full path to the FFmpeg bin folder.
  echo Example: D:\ffmpeg\bin
  set /p "FFMPEG_BIN=FFmpeg bin folder: "
)
if not exist "%FFMPEG_BIN%\ffmpeg.exe" (
  echo [ERROR] ffmpeg.exe was not found.
  echo Check the folder path and try again.
  pause
  popd
  exit /b 1
)
if not exist "%FFMPEG_BIN%\ffprobe.exe" (
  echo [ERROR] ffprobe.exe was not found in the same folder.
  pause
  popd
  exit /b 1
)

echo.
echo [1/4] Configure x64 Release build...
cmake -S "%ROOT%." -B "%ROOT%build" -A x64
if errorlevel 1 goto :failed

echo.
echo [2/4] Build the application and thumbnail DLL...
cmake --build "%ROOT%build" --config Release --parallel
if errorlevel 1 goto :failed

set "STAGE=%ROOT%build\stage\VideoCover"
set "DIST=%ROOT%dist\VideoCover"
if not exist "%STAGE%\VideoCover.exe" (
  echo [ERROR] VideoCover.exe was not produced.
  goto :failed
)
if not exist "%STAGE%\shell_extension\VideoCoverShell.dll" (
  echo [ERROR] VideoCoverShell.dll was not produced.
  goto :failed
)

echo.
echo [3/4] Assemble portable folder...
if exist "%DIST%" rmdir /s /q "%DIST%"
if not exist "%ROOT%dist" mkdir "%ROOT%dist"
mkdir "%DIST%\tools"
mkdir "%DIST%\shell_extension"
copy /y "%STAGE%\VideoCover.exe" "%DIST%\VideoCover.exe" >nul
if errorlevel 1 goto :failed
copy /y "%STAGE%\shell_extension\VideoCoverShell.dll" "%DIST%\shell_extension\VideoCoverShell.dll" >nul
if errorlevel 1 goto :failed
copy /y "%ROOT%shell_extension\register.bat" "%DIST%\shell_extension\register.bat" >nul
copy /y "%ROOT%shell_extension\unregister.bat" "%DIST%\shell_extension\unregister.bat" >nul
xcopy "%FFMPEG_BIN%\*" "%DIST%\tools\" /E /I /Y >nul
if errorlevel 1 goto :failed
copy /y "%ROOT%uninstall.bat" "%DIST%\uninstall.bat" >nul
copy /y "%ROOT%clear_cache.ps1" "%DIST%\clear_cache.ps1" >nul
if errorlevel 1 goto :failed
copy /y "%ROOT%README.txt" "%DIST%\README.txt" >nul
if exist "%FFMPEG_BIN%\..\LICENSE.txt" copy /y "%FFMPEG_BIN%\..\LICENSE.txt" "%DIST%\FFmpeg-LICENSE.txt" >nul
if exist "%FFMPEG_BIN%\..\COPYING.txt" copy /y "%FFMPEG_BIN%\..\COPYING.txt" "%DIST%\FFmpeg-COPYING.txt" >nul
"%FFMPEG_BIN%\ffmpeg.exe" -version > "%DIST%\FFmpeg-version.txt" 2>&1

echo.
echo [4/4] Create ZIP archive...
set "ZIP=%ROOT%dist\VideoCover-Portable.zip"
if exist "%ZIP%" del /q "%ZIP%"
powershell -NoProfile -ExecutionPolicy Bypass -Command "Compress-Archive -LiteralPath '%DIST%' -DestinationPath '%ZIP%' -Force"
if errorlevel 1 (
  echo [WARNING] Portable folder is ready, but ZIP creation failed.
) else (
  echo ZIP created: "%ZIP%"
)
echo.
echo [SUCCESS] Portable folder created:
echo "%DIST%"
echo Copy the entire VideoCover folder to another Windows 10/11 x64 PC.
echo First launch attempts to register the thumbnail provider for this user.
pause
popd
exit /b 0

:failed
echo.
echo [FAILED] Build or packaging did not complete.
echo Review the error messages above.
pause
popd
exit /b 1
