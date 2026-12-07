VideoCoverShell - Windows Explorer thumbnail handler

Purpose
- Reads the configured cache folder from HKCU\Software\VideoCover\Settings (CacheDirectory). If no custom folder is configured, it uses %LOCALAPPDATA%\VideoCover\Cache.
- The cache filename is derived from the normalized full path of the video.
- No *_cover.jpg file is created beside the original video.
- The DLL only reads the original video path; it never writes to the video.

Supported extensions
.mp4 .m4v .mov .mkv .avi .wmv .flv .webm .ts .m2ts .mpg .mpeg .3gp .mts .vob .ogv .asf

Build (Windows / Visual Studio x64)
1. Build from the project root using build_portable.bat, or build the complete CMake project.
2. Keep cover_cache.h in the project root; both the EXE and DLL use the same path-to-cache mapping.

Register
- Run register.bat, or launch VideoCover.exe to register the provider for the current user.
- Restart Windows Explorer if an existing thumbnail remains cached.

Diagnostics
- The DLL writes messages to %TEMP%\VideoCoverShell.log.
- Check for InitializeWithItem / InitializeWithFile, GetThumbnail, and Cached thumbnail returned.
- If the log says Cached cover missing, verify the CacheDirectory value under HKCU\Software\VideoCover\Settings, or the default %LOCALAPPDATA%\VideoCover\Cache folder.

Important
- Build as x64 for 64-bit Explorer.
- The handler uses IInitializeWithItem / IInitializeWithFile and DisableProcessIsolation=1.
- The original video is never modified.
