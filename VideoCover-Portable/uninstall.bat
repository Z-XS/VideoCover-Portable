@echo off
setlocal EnableExtensions
cd /d "%~dp0"
echo ======================================================
echo VideoCover Uninstaller
echo ======================================================
echo.
set "FROM_SETTINGS=0"
if /i "%~1"=="normal" goto :normal_from_settings
if /i "%~1"=="complete" goto :complete_from_settings
echo Choose how to remove VideoCover:
echo.
echo [1] Normal uninstall - restore original thumbnails, keep cover cache
echo [2] Complete uninstall - restore original thumbnails, delete cover cache
 echo.
choice /c 12 /n /m "Select 1 or 2: "
if errorlevel 2 goto :complete
goto :normal

:normal_from_settings
set "FROM_SETTINGS=1"
:normal
echo.
echo Unregistering thumbnail provider and keeping the custom cover cache...
goto :unregister

:complete_from_settings
set "FROM_SETTINGS=1"
:complete
echo.
echo Complete uninstall selected. The custom cover cache will be deleted.
set "DELETE_CACHE=1"
goto :unregister

:unregister
set "NEED_FALLBACK=0"
if exist "%~dp0shell_extension\VideoCoverShell.dll" (
  "%SystemRoot%\System32\regsvr32.exe" /u /s "%~dp0shell_extension\VideoCoverShell.dll"
  if errorlevel 1 set "NEED_FALLBACK=1"
) else (
  set "NEED_FALLBACK=1"
)
if "%NEED_FALLBACK%"=="1" goto :fallback
goto :afterunregister

:fallback
echo DLL unregistration was unavailable or unsuccessful. Running targeted VideoCover-only cleanup...
powershell -NoProfile -ExecutionPolicy Bypass -Command ^
  "$ErrorActionPreference='Stop'; $clsid='{7D9F7E21-6D4A-4E89-9A5B-317C824E11A6}'; $handler='{E357FCCD-A995-4576-B01F-234630154E96}'; $exts=@('.mp4','.m4v','.mov','.mkv','.avi','.wmv','.flv','.webm','.ts','.m2ts','.mpg','.mpeg','.3gp','.mts','.vob','.ogv','.asf'); $backup='HKCU:\Software\VideoCover\OriginalHandlers'; $failed=$false; foreach($ext in $exts){ $key='HKCU:\Software\Classes\'+$ext+'\ShellEx\'+$handler; $b=$backup+'\'+$ext; $current=$null; try{$current=(Get-Item $key -ErrorAction Stop).GetValue('')}catch{}; if($current -eq $clsid){ $had=$null; try{$had=(Get-ItemProperty $b -Name HadValue -ErrorAction Stop).HadValue}catch{}; if($had -eq 1){ $previous=$null; try{$previous=(Get-ItemProperty $b -Name PreviousValue -ErrorAction Stop).PreviousValue}catch{}; if($previous){ $sub='Software\Classes\'+$ext+'\ShellEx\'+$handler; $rk=[Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($sub); $rk.SetValue('',[string]$previous,[Microsoft.Win32.RegistryValueKind]::String); $rk.Close() }else{$failed=$true; Write-Error ('Missing PreviousValue for '+$ext)} }elseif($had -eq 0){Remove-Item $key -Recurse -Force -ErrorAction SilentlyContinue}else{$failed=$true; Write-Error ('Missing backup marker for '+$ext)} } }; if($failed){exit 2}; Remove-Item ('HKCU:\Software\Classes\CLSID\'+$clsid) -Recurse -Force -ErrorAction SilentlyContinue; Remove-Item 'HKCU:\Software\VideoCover\OriginalHandlerMap' -Recurse -Force -ErrorAction SilentlyContinue; Remove-Item 'HKCU:\Software\VideoCover\OriginalHandlers' -Recurse -Force -ErrorAction SilentlyContinue; Remove-Item 'HKCU:\Software\VideoCover\SkippedExtensions' -Recurse -Force -ErrorAction SilentlyContinue"
if errorlevel 1 (
  set "UNREGISTER_FAILED=1"
  echo [ERROR] Registry restoration was incomplete. Backup keys were preserved; retry unregistration after reviewing VideoCoverShell.log.
  goto :finish
)

:afterunregister
if defined DELETE_CACHE goto :deletecache
goto :finish

:deletecache
set "CACHE_DIR="
for /f "tokens=2,*" %%A in ('reg query "HKCU\Software\VideoCover\Settings" /v CacheDirectory 2^>nul ^| findstr /i "CacheDirectory"') do set "CACHE_DIR=%%B"
if not defined CACHE_DIR if defined LOCALAPPDATA set "CACHE_DIR=%LOCALAPPDATA%\VideoCover\Cache"
if not exist "%~dp0clear_cache.ps1" (
  set "CACHE_DELETE_FAILED=1"
  echo [ERROR] clear_cache.ps1 is missing. Cache was not deleted and settings were retained.
  goto :finish
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0clear_cache.ps1" -CacheDirectory "%CACHE_DIR%"
if errorlevel 1 (
  set "CACHE_DELETE_FAILED=1"
  echo [ERROR] Cache cleanup was incomplete. Settings were retained; retry after checking file permissions.
  goto :finish
)
reg delete "HKCU\Software\VideoCover\Settings" /f >nul 2>nul
echo Verified VideoCover cache pairs deleted. Unrelated files were left untouched.
goto :finish

:finish
echo.
if defined UNREGISTER_FAILED (
  echo WARNING: Software registration cleanup is incomplete. Keep this folder and retry after reviewing the log.
  if "%FROM_SETTINGS%"=="0" pause
  exit /b 2
)
if defined CACHE_DELETE_FAILED (
  echo Software registration removed. Cache cleanup is incomplete; settings were retained.
  if "%FROM_SETTINGS%"=="0" pause
  exit /b 3
)
if defined DELETE_CACHE (
  echo Software registration and verified custom cover cache have been removed.
) else (
  echo Software registration removed. Custom cover cache has been kept as a backup.
)
echo Original video files were not modified. Explorer has been asked to refresh affected thumbnails.
echo The application folder will be deleted automatically after VideoCover exits.
set "REMOVE_SCRIPT=%TEMP%\VideoCoverRemove_%RANDOM%_%RANDOM%.cmd"
(
  echo @echo off
  echo timeout /t 5 /nobreak ^>nul
  echo cd /d "%TEMP%"
  echo rmdir /s /q "%~dp0"
  echo del "%%~f0"
) > "%REMOVE_SCRIPT%"
start "" /b "%ComSpec%" /c ""%REMOVE_SCRIPT%""
exit /b 0
