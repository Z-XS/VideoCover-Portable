VideoCover Portable - Build and Use

BUILD
1. Open a Visual Studio x64 Native Tools Command Prompt.
2. Run build_portable.bat.
3. If requested, enter the FFmpeg bin folder containing ffmpeg.exe and ffprobe.exe.
4. The portable output is created in dist\VideoCover.

USE
- Run VideoCover.exe.
- Select one video or a folder, enter the timestamp in seconds, preview, and save.
- The original video file is never modified.
- No *_cover.jpg files are created beside videos.
- On first launch, choose the cover-cache folder in the folder picker. The selected path is saved automatically for this Windows user; the folder is not selected again while this portable application folder remains in place. If you uninstall/delete and re-extract or rebuild the portable folder, the picker appears again and preselects the previously saved cache path.
  If the previous cache folder is preselected, keep that folder to continue using its existing covers. If you choose a different folder, old covers are not copied or applied; new covers are saved to the new folder.
  The Settings window displays the active cache path and provides “迁移并保存缓存…”. Choose a new folder to copy and validate the existing managed JPG covers, then save and switch to the new folder. After the new location is active, only validated VideoCover JPGs in the old folder are deleted; unrelated files are preserved. If copying or validation fails, the active cache path is not changed.
- Each cached JPEG has a maximum dimension of 320 pixels on its longest side,
  preserves the video's aspect ratio, and uses JPEG quality 60. The source-video identity is embedded in a private JPEG APP15 metadata segment; no .vcp sidecar is created. Cache JPEG files are marked Hidden in Windows.
- The thumbnail DLL reads the cache and supplies the custom cover to Explorer.
- The first launch registers the thumbnail provider for the current Windows user.
- Before taking over a file extension, the DLL records that extension's existing thumbnail handler. If it cannot identify an original handler, it leaves that extension untouched.
- When no custom cover exists or a cached image cannot be decoded, the DLL delegates to the recorded original handler. This compatibility path must still be verified on the target Windows PC and with each third-party handler.

UNINSTALL
Run uninstall.bat and choose:
1. Normal uninstall: unregister the thumbnail provider and keep the cover cache.
2. Complete uninstall: unregister the provider and delete only verified VideoCover JPEG files from the configured folder. Verification reads the embedded source path and checks it against the cache filename; unrelated files and unverified images are left untouched.
After successful uninstall, the portable application folder is automatically deleted after the program exits. Both uninstall modes request restoration of the original video thumbnails; normal uninstall keeps the custom JPG cache as an unused backup, while complete uninstall deletes verified VideoCover cache files. Changing the cache location is saved per Windows user and is retained by normal uninstall.

NOTE
Keeping the cache alone does not make Explorer display custom covers after the
thumbnail DLL is unregistered. Reinstalling/registering the provider is required.
The cache is local to this Windows user and this computer.


设置窗口行为：缓存迁移/位置保存成功或缓存清理成功后，显示结果提示并自动关闭设置窗口；若操作失败或用户取消清理确认，则保留设置窗口，便于重试。

定向缓存清理：源视频完整路径写入 JPG 的私有 APP15 元数据段，不再生成独立 VCP 文件。缓存 JPG 设置为 Windows 隐藏属性；清除时读取 JPG 内嵌来源路径，仅刷新对应视频，不清理其他文件的 Windows 缩略图缓存。


缩略图刷新说明：保存单个视频封面或批量生成封面后，程序会通知资源管理器更新该视频，并请求 Windows 缩略图缓存强制重新提取。若资源管理器仍短暂显示旧图，可切换文件夹视图或重新打开该文件夹；Windows 自身缓存行为仍受系统版本和文件夹视图状态影响。
缓存清理说明：设置窗口中的“清除全部缓存”只删除能够通过 JPG 内嵌来源路径和缓存文件名校验的封面 JPEG；随后只对内嵌路径对应的视频执行定向缩略图重新提取和刷新，不调用全局 IThumbnailCache::Clear，也不清理 Windows 全局缩略图数据库。因此不会主动影响其他目录中无关图片或视频的缩略图。旧版 JPG+VCP 测试缓存不属于本版格式，不会被本版识别或自动迁移；正式使用新版前，建议先清空旧测试缓存目录。


Original thumbnail handler compatibility:
- The provider captures the active original thumbnail-handler CLSID per extension at registration time; it does not hard-code the CLSIDs observed on one computer.
- If an extension has no discoverable original handler, registration skips that extension instead of replacing its thumbnail behavior without a fallback.
- When no custom cover exists or a custom image cannot be decoded/resized, the provider attempts delegation using IInitializeWithFile, IInitializeWithItem, and IInitializeWithStream.
- Existing per-user extension mappings are backed up by their named `PreviousValue` and restored on unregister. If a backup is incomplete, the installer/uninstaller preserves the current registration and backup keys rather than deleting them. Machine-level registrations are not modified.
- Cache migration is available from Settings → “迁移并保存缓存…”. It copies and validates each self-identifying JPEG before switching the configured path. Existing destination files are never overwritten unless their contents are identical. After successful switch, only validated VideoCover JPGs in the old directory are deleted; unrelated files remain. A failed copy/validation does not switch the configured path.
- Cache cleanup requires valid embedded source-path metadata and the expected path-derived filename; a 32-character hexadecimal filename by itself is not considered proof of ownership. JPEG cache files are marked Hidden in Windows Explorer.
- The code has been edited and statically reviewed in this environment, but it has not been compiled or tested on Windows. Use the provided build script on the target Windows 11 x64 machine and test both custom-cover and no-cover behavior before relying on it.

磁盘扫描与封面刷新：打开“设置”→“扫描文件夹并刷新视频封面”，选择视频所在目录。程序递归检查支持的视频文件；存在有效 VideoCover JPG 的视频会强制重新提取当前自定义封面，没有有效自定义封面的视频则强制回退到原缩略图处理器。该操作不会删除任何 JPG，也不会清理 Windows 全局缩略图数据库。


新版设置窗口补充：磁盘扫描在后台线程执行，显示持续滚动的忙碌进度条及已检查数量，扫描期间窗口保持响应且不能误关闭；扫描结束显示统计结果。设置窗口新增“卸载 VideoCover”入口，可选择正常卸载（保留缓存）或完全卸载（删除经校验的专属缓存）。卸载操作复用随软件提供的 uninstall.bat 和 clear_cache.ps1，完成后自动关闭主程序。


首次启动缓存位置说明：首次打开软件需要确认封面缓存目录。若继续使用之前保存的目录，原有 JPG 缓存封面继续生效；若选择新目录，不会复制或自动应用旧目录封面，旧目录缓存会保留，新生成的封面保存到新目录。以后启动不再重复询问。
