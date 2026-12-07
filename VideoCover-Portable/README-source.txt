VideoCover Portable - Source Package

This archive contains C++ source, CMake configuration, batch build scripts, and documentation. It does not contain a compiled EXE/DLL or FFmpeg binaries.

Build on Windows 11 x64 with Visual Studio C++ tools and CMake:
1. Open x64 Native Tools Command Prompt.
2. Run build_portable.bat from this folder.
3. The script tries the project's ffmpeg\bin folder, then the WinGet Gyan.FFmpeg folder, then prompts for the FFmpeg bin path.
4. Build/package output is placed under dist\VideoCover.

Important compatibility note:
The thumbnail DLL now captures the existing thumbnail handler per extension and delegates to it when no custom cover exists. If it cannot identify an original handler, it skips registering that extension. This is designed to avoid replacing an existing thumbnail handler without a fallback. It still requires real Windows testing, particularly with third-party thumbnail providers.


Safety changes in this source revision
- Reads the named PreviousValue registry value and validates saved original CLSIDs.
- Registration rollback restores only VideoCover-owned mappings and preserves backups if restoration cannot be completed.
- Cache migration copies and verifies self-identifying JPEG files, rejects nested cache paths, and does not overwrite unrelated destination files.
- Cache clear and complete uninstall delete only JPEGs whose embedded source path matches the deterministic cache filename.
- Source-path metadata is embedded in JPEG APP15 segments before the image replaces the existing cover; a failed write prevents replacement.

Build note
- The source ZIP does not bundle FFmpeg binaries. build_portable.bat detects a WinGet FFmpeg installation or prompts for the bin folder containing ffmpeg.exe and ffprobe.exe.
- Build and runtime behavior must be verified on Windows 11 x64; this source package has not been compiled in the Linux packaging environment.

2026-12-07 - Refresh after external cache deletion
- Settings includes a folder scan for supported videos with no valid custom JPEG.
- Each matching video receives a targeted forced thumbnail extraction and Shell item update notification.
- No cache files are deleted and the global Windows thumbnail database is not cleared.


新版设置窗口补充：磁盘扫描在后台线程执行，显示持续滚动的忙碌进度条及已检查数量，扫描期间窗口保持响应且不能误关闭；扫描结束显示统计结果。设置窗口新增“卸载 VideoCover”入口，可选择正常卸载（保留缓存）或完全卸载（删除经校验的专属缓存）。卸载操作复用随软件提供的 uninstall.bat 和 clear_cache.ps1，完成后自动关闭主程序。


首次启动缓存位置说明：首次打开软件需要确认封面缓存目录。若继续使用之前保存的目录，原有 JPG 缓存封面继续生效；若选择新目录，不会复制或自动应用旧目录封面，旧目录缓存会保留，新生成的封面保存到新目录。以后启动不再重复询问。

手动迁移缓存：设置窗口提供“迁移并保存缓存”按钮。用户选择新目录后，程序先复制并校验原目录中所有符合 VideoCover 格式的 JPG 缓存；目标目录同名文件只有在内容完全一致时才允许复用，不会覆盖无关文件。全部迁移成功后才写入新目录配置并切换缓存位置，随后定向通知原视频刷新缩略图。原目录缓存不会自动删除。若迁移、校验或配置保存失败，仍使用原缓存目录；迁移过程中已复制到目标目录的文件会保留，便于安全重试。


2026-12-07 - First-run cache folder selection
- First launch opens a folder picker and preselects the previous cache directory when available; otherwise it starts at the nearest existing parent of the default cache path.
- The selected path is saved automatically. The Settings window only displays the current path and does not expose a separate path-save control.
- Selecting the same previous directory keeps existing JPG covers active. Selecting a different directory does not copy or load old cover images; old Explorer entries are targeted for refresh using embedded source-path metadata only.


FIX3 notes (2026-12-07):
- First-run selection is tied to a hidden marker file in the portable EXE directory as well as the registry flag. Removing/rebuilding the portable folder causes the picker to appear again; the saved cache directory is retained and preselected.
- The Settings scan now forces thumbnail extraction for every supported video, using the custom JPG when valid and the original handler otherwise.
- Scan locking affects Settings controls only. The underlying main window is already blocked by the modal Settings window and its controls are not separately toggled.
