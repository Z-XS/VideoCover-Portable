#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <thumbcache.h>
#include <memory>
#include <gdiplus.h>
#include <string>
#include <vector>
#include <filesystem>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cwctype>
#include <thread>
#include <atomic>
#include "cover_cache.h"
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "comctl32.lib")
using namespace Gdiplus;
namespace fs = std::filesystem;

static HWND gMain, gPreview, gInfo, gPath, gTime, gStatus, gPreviewBtn, gSaveBtn, gCopyBtn, gBatchBtn, gProgress;
static HWND gSettingsWindow = nullptr;
static HWND gScanProgress = nullptr;
static HWND gScanStatus = nullptr;
static HWND gScanButton = nullptr;
static std::atomic_bool gScanRunning{false};
static constexpr UINT WM_VC_SCAN_PROGRESS = WM_APP + 41;
static constexpr UINT WM_VC_SCAN_DONE = WM_APP + 42;
static constexpr int ID_SETTINGS_UNINSTALL = 206;
static constexpr int ID_SETTINGS_MIGRATE = 208;
struct ScanResult { size_t scanned{}; size_t refreshed{}; bool failed{}; };

static BOOL CALLBACK SetChildControlsEnabled(HWND child, LPARAM enabled) {
    const int id = GetDlgCtrlID(child);
    // Keep the scan animation and live status readable while every action is locked.
    if (id != 207 && child != gScanStatus) EnableWindow(child, enabled ? TRUE : FALSE);
    return TRUE;
}
static void SetScanUiLocked(bool locked) {
    // The settings window is modal and already blocks the main window. Do not
    // alter the underlying main-window controls while a settings scan runs.
    if (gSettingsWindow) EnumChildWindows(gSettingsWindow, SetChildControlsEnabled, locked ? FALSE : TRUE);
    if (gScanProgress) EnableWindow(gScanProgress, TRUE);
    if (gScanStatus) EnableWindow(gScanStatus, TRUE);
}
static ULONG_PTR gGdiToken{};
static std::wstring gVideo, gFolder, gPreviewFile;
static std::unique_ptr<Bitmap> gBitmap;
static bool gFolderMode=false;
static DWORD gLastExitCode=0;
static std::wstring gLastOutput;
static std::wstring gErrorDetails;
static unsigned long long gPreviewSeq=0;

std::wstring ExeDir(){ wchar_t b[MAX_PATH]{}; GetModuleFileNameW(nullptr,b,MAX_PATH); return fs::path(b).parent_path().wstring(); }
std::wstring QuoteArg(const std::wstring& value){
    // Windows CreateProcess command-line quoting rules (no cmd.exe involved).
    std::wstring out=L"\""; size_t slashes=0;
    for(wchar_t ch:value){
        if(ch==L'\\'){ ++slashes; continue; }
        if(ch==L'\"'){ out.append(slashes*2+1,L'\\'); out+=L'\"'; slashes=0; continue; }
        out.append(slashes,L'\\'); slashes=0; out+=ch;
    }
    out.append(slashes*2,L'\\'); out+=L'\"'; return out;
}
std::wstring DecodeOutput(const std::string& out){
    if(out.empty()) return L"";
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,out.data(),(int)out.size(),nullptr,0);
    UINT cp=CP_UTF8;
    if(n<=0){ cp=GetACP(); n=MultiByteToWideChar(cp,0,out.data(),(int)out.size(),nullptr,0); }
    if(n<=0) return L"(无法解码工具输出)";
    std::wstring w(n,L'\0'); MultiByteToWideChar(cp,0,out.data(),(int)out.size(),w.data(),n); return w;
}
std::wstring RunTool(const std::wstring& exe,const std::vector<std::wstring>& args){
    gLastExitCode=ERROR_GEN_FAILURE; gLastOutput.clear();
    SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE}; HANDLE rd=nullptr,wr=nullptr;
    if(!CreatePipe(&rd,&wr,&sa,0)) { gLastExitCode=GetLastError(); return L""; }
    SetHandleInformation(rd,HANDLE_FLAG_INHERIT,0);
    STARTUPINFOW si{}; si.cb=sizeof(si); si.dwFlags=STARTF_USESTDHANDLES|STARTF_USESHOWWINDOW;
    si.wShowWindow=SW_HIDE; si.hStdOutput=wr; si.hStdError=wr; si.hStdInput=GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    std::wstring command=QuoteArg(exe);
    for(const auto& a:args){ command+=L" "; command+=QuoteArg(a); }
    std::vector<wchar_t> mutableCommand(command.begin(),command.end()); mutableCommand.push_back(L'\0');
    std::wstring workdir=ExeDir();
    BOOL ok=CreateProcessW(exe.c_str(),mutableCommand.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,workdir.c_str(),&si,&pi);
    CloseHandle(wr);
    std::string output;
    if(ok){
        char buf[8192]; DWORD got=0;
        while(ReadFile(rd,buf,sizeof(buf),&got,nullptr) && got) output.append(buf,got);
        WaitForSingleObject(pi.hProcess,INFINITE); GetExitCodeProcess(pi.hProcess,&gLastExitCode);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    } else { gLastExitCode=GetLastError(); }
    CloseHandle(rd); gLastOutput=DecodeOutput(output);
    if(!ok){ wchar_t e[96]{}; swprintf_s(e,L"CreateProcessW 启动失败，Windows 错误码：%lu",(unsigned long)gLastExitCode); gLastOutput=e; }
    return gLastOutput;
}
std::wstring FindTool(const wchar_t* name){
    std::error_code ec;
    fs::path base=ExeDir();
    fs::path candidates[]={base/name,base/L"tools"/name,fs::current_path(ec)/name};
    for(const auto& p:candidates) if(fs::exists(p,ec) && !ec) return p.wstring();
    wchar_t found[MAX_PATH]{};
    if(SearchPathW(nullptr,name,nullptr,MAX_PATH,found,nullptr)>0) return found;
    return name;
}

bool SaveCompressedJpeg(const std::wstring& sourcePath, const fs::path& destination) {
    Bitmap source(sourcePath.c_str(), FALSE);
    if (source.GetLastStatus() != Ok) return false;
    UINT sw = source.GetWidth(), sh = source.GetHeight();
    if (!sw || !sh) return false;
    const double scale = (std::min)(1.0, 320.0 / (std::max)(sw, sh));
    UINT dw = (std::max)(1u, static_cast<UINT>(std::lround(sw * scale)));
    UINT dh = (std::max)(1u, static_cast<UINT>(std::lround(sh * scale)));
    Bitmap resized(dw, dh, PixelFormat24bppRGB);
    if (resized.GetLastStatus() != Ok) return false;
    Graphics graphics(&resized);
    graphics.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    graphics.Clear(Color(255, 255, 255));
    if (graphics.DrawImage(&source, 0, 0, dw, dh) != Ok) return false;

    UINT bytes = 0, count = 0;
    if (GetImageEncodersSize(&count, &bytes) != Ok || !bytes) return false;
    std::vector<BYTE> storage(bytes);
    auto* codecs = reinterpret_cast<ImageCodecInfo*>(storage.data());
    if (GetImageEncoders(count, bytes, codecs) != Ok) return false;
    CLSID jpegClsid{}; bool found = false;
    for (UINT i = 0; i < count; ++i) {
        if (wcscmp(codecs[i].MimeType, L"image/jpeg") == 0) { jpegClsid = codecs[i].Clsid; found = true; break; }
    }
    if (!found) return false;
    ULONG quality = 60;
    EncoderParameters params{};
    params.Count = 1;
    params.Parameter[0].Guid = EncoderQuality;
    params.Parameter[0].Type = EncoderParameterValueTypeLong;
    params.Parameter[0].NumberOfValues = 1;
    params.Parameter[0].Value = &quality;
    return resized.Save(destination.c_str(), &jpegClsid, &params) == Ok;
}

// Invalidate only one video item in Explorer. This deliberately avoids
// IThumbnailCache::Clear(), which would evict thumbnails belonging to unrelated files.
static void NotifyVideoThumbnailRemoved(const std::wstring& videoPath) {
    if (videoPath.empty()) return;
    // Force extraction for this one Shell item only. The VideoCover provider
    // now has no JPEG to return, so Explorer can discard the former custom cover.
    HRESULT initHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool uninitialize = (initHr == S_OK || initHr == S_FALSE);
    if (SUCCEEDED(initHr)) {
        IShellItem* item = nullptr;
        IThumbnailCache* cache = nullptr;
        ISharedBitmap* bitmap = nullptr;
        WTS_CACHEFLAGS cacheFlags{};
        WTS_THUMBNAILID thumbnailId{};
        HRESULT itemHr = SHCreateItemFromParsingName(videoPath.c_str(), nullptr, IID_PPV_ARGS(&item));
        HRESULT cacheHr = CoCreateInstance(CLSID_LocalThumbnailCache, nullptr, CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(&cache));
        if (SUCCEEDED(itemHr) && SUCCEEDED(cacheHr) && item && cache) {
            cache->GetThumbnail(item, 320, WTS_FORCEEXTRACTION | WTS_SCALETOREQUESTEDSIZE,
                                &bitmap, &cacheFlags, &thumbnailId);
        }
        if (bitmap) bitmap->Release();
        if (cache) cache->Release();
        if (item) item->Release();
    }
    if (uninitialize) CoUninitialize();
    SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW | SHCNF_FLUSH, videoPath.c_str(), nullptr);
}

void NotifyVideoThumbnailChanged(const std::wstring& videoPath) {
    // First notify Explorer that this specific file has changed.
    SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, videoPath.c_str(), nullptr);

    // Then ask the Windows thumbnail cache to force a fresh extraction.
    // The registered VideoCover provider reads our already-written JPEG cache,
    // so this refreshes Explorer's thumbnail without touching the source video.
    HRESULT initHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool uninitialize = (initHr == S_OK || initHr == S_FALSE);
    if (SUCCEEDED(initHr)) {
        IShellItem* item = nullptr;
        IThumbnailCache* cache = nullptr;
        ISharedBitmap* bitmap = nullptr;
        WTS_CACHEFLAGS cacheFlags{};
        WTS_THUMBNAILID thumbnailId{};
        HRESULT itemHr = SHCreateItemFromParsingName(videoPath.c_str(), nullptr, IID_PPV_ARGS(&item));
        HRESULT cacheHr = CoCreateInstance(CLSID_LocalThumbnailCache, nullptr, CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(&cache));
        if (SUCCEEDED(itemHr) && SUCCEEDED(cacheHr) && item && cache) {
            cache->GetThumbnail(item, 320, WTS_FORCEEXTRACTION | WTS_SCALETOREQUESTEDSIZE,
                                &bitmap, &cacheFlags, &thumbnailId);
        }
        if (bitmap) bitmap->Release();
        if (cache) cache->Release();
        if (item) item->Release();
    }
    if (uninitialize) CoUninitialize();

    // A final update notification asks open Explorer windows to repaint.
    SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW | SHCNF_FLUSH, videoPath.c_str(), nullptr);
}

bool EnsureShellExtensionRegistered(){
    const std::wstring clsidKey=L"Software\\Classes\\CLSID\\{7D9F7E21-6D4A-4E89-9A5B-317C824E11A6}\\InprocServer32";
    fs::path dll=fs::path(ExeDir())/L"shell_extension"/L"VideoCoverShell.dll";
    std::error_code ec;
    if(!fs::exists(dll,ec)){
        MessageBoxW(nullptr,L"没有找到 shell_extension\\VideoCoverShell.dll。\n主程序仍可生成封面，但资源管理器自定义缩略图暂不可用。",L"VideoCover - 缩略图组件缺失",MB_OK|MB_ICONWARNING);
        return false;
    }
    wchar_t registered[32768]{}; DWORD bytes=sizeof(registered); DWORD type=0;
    LONG query=RegGetValueW(HKEY_CURRENT_USER,clsidKey.c_str(),nullptr,RRF_RT_REG_SZ,&type,registered,&bytes);
    const wchar_t* extensions[] = { L".mp4", L".m4v", L".mov", L".mkv", L".avi", L".wmv", L".flv", L".webm", L".ts", L".m2ts", L".mpg", L".mpeg", L".3gp", L".mts", L".vob", L".ogv", L".asf" };
    bool allMappingsReady = true;
    for (const wchar_t* ext : extensions) {
        const std::wstring mappingKey = L"Software\\Classes\\" + std::wstring(ext) + L"\\ShellEx\\{E357FCCD-A995-4576-B01F-234630154E96}";
        wchar_t mapping[128]{}; DWORD mappingBytes = sizeof(mapping); DWORD mappingType = 0;
        LONG mappingQuery = RegGetValueW(HKEY_CURRENT_USER, mappingKey.c_str(), nullptr,
                                         RRF_RT_REG_SZ, &mappingType, mapping, &mappingBytes);
        if (mappingQuery != ERROR_SUCCESS) {
            const std::wstring skippedKey = L"Software\\VideoCover\\SkippedExtensions\\" + std::wstring(ext);
            DWORD skipped = 0, skippedBytes = sizeof(skipped), skippedType = 0;
            LONG skippedQuery = RegGetValueW(HKEY_CURRENT_USER, skippedKey.c_str(), nullptr,
                                             RRF_RT_REG_DWORD, &skippedType, &skipped, &skippedBytes);
            if (skippedQuery != ERROR_SUCCESS || skipped != 1) {
                allMappingsReady = false;
                break;
            }
        }
    }
    if (query == ERROR_SUCCESS && _wcsicmp(registered, dll.c_str()) == 0 && allMappingsReady) return true;

    wchar_t systemDir[MAX_PATH]{};
    UINT n=GetSystemDirectoryW(systemDir,MAX_PATH);
    if(!n || n>=MAX_PATH){
        MessageBoxW(nullptr,L"无法定位 Windows 系统目录，未能自动注册缩略图组件。",L"VideoCover",MB_OK|MB_ICONWARNING);
        return false;
    }
    fs::path regsvr=fs::path(systemDir)/L"regsvr32.exe";
    std::wstring command=QuoteArg(regsvr.wstring())+L" /s "+QuoteArg(dll.wstring());
    std::vector<wchar_t> mutableCommand(command.begin(),command.end()); mutableCommand.push_back(L'\0');
    STARTUPINFOW si{}; si.cb=sizeof(si); PROCESS_INFORMATION pi{};
    if(!CreateProcessW(nullptr,mutableCommand.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,ExeDir().c_str(),&si,&pi)){
        DWORD error=GetLastError();
        MessageBoxW(nullptr,(L"自动注册缩略图组件失败。Windows 错误码："+std::to_wstring(error)+L"\n你仍可使用主程序生成封面。可稍后运行 shell_extension\\register.bat。" ).c_str(),L"VideoCover",MB_OK|MB_ICONWARNING);
        return false;
    }
    WaitForSingleObject(pi.hProcess,15000); DWORD exitCode=ERROR_TIMEOUT;
    if(GetExitCodeProcess(pi.hProcess,&exitCode) && exitCode==STILL_ACTIVE){ TerminateProcess(pi.hProcess,ERROR_TIMEOUT); exitCode=ERROR_TIMEOUT; }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    if(exitCode!=0){
        MessageBoxW(nullptr,(L"缩略图组件自动注册未成功，regsvr32 退出码："+std::to_wstring(exitCode)+L"\n主程序仍可使用；可检查 shell_extension\\VideoCoverShell.dll。" ).c_str(),L"VideoCover",MB_OK|MB_ICONWARNING);
        return false;
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED,SHCNF_IDLIST,nullptr,nullptr);
    return true;
}

std::wstring GetField(const std::wstring& data,const std::wstring& key){ std::wistringstream in(data); std::wstring line; while(std::getline(in,line)){ auto pos=line.find(L'='); if(pos!=std::wstring::npos && line.substr(0,pos)==key) return line.substr(pos+1); } return L"未知"; }
std::wstring FormatDuration(const std::wstring& s){ try { double v=std::stod(s); int sec=(int)v; wchar_t b[80]; swprintf_s(b,L"%02d:%02d:%02d",sec/3600,(sec/60)%60,sec%60); return b; } catch(...) { return L"未知"; } }
std::wstring FormatContainer(const std::wstring& raw,const fs::path& p){ std::wstring v=raw; auto comma=v.find(L','); if(comma!=std::wstring::npos) v=v.substr(0,comma); if(v==L"未知" || v.empty()) v=p.extension().wstring(); std::transform(v.begin(),v.end(),v.begin(),towupper); if(!v.empty() && v[0]==L'.') v.erase(v.begin()); return v.empty()?L"未知":v; }
std::wstring VideoInfo(const fs::path& p){
    std::error_code ec; auto bytes=fs::file_size(p,ec); double mb=ec?0.0:(double)bytes/1024/1024;
    auto d=RunTool(FindTool(L"ffprobe.exe"),{L"-v",L"error",L"-select_streams",L"v:0",L"-show_entries",L"stream=codec_name,width,height,r_frame_rate:format=duration",L"-of",L"default=noprint_wrappers=1:nokey=0",p.wstring()});
    auto codec=GetField(d,L"codec_name"),w=GetField(d,L"width"),h=GetField(d,L"height"),fps=GetField(d,L"r_frame_rate"),dur=GetField(d,L"duration");
    if(d.empty() || gLastExitCode!=0){ wchar_t size[64]; swprintf_s(size,L"%.2f MB",mb); return L"文件名："+p.filename().wstring()+L"\r\n文件大小："+size+L"\r\n\r\n无法读取视频详细信息。\r\n请确认 ffprobe.exe 与软件 EXE 放在同一文件夹，且该视频可正常读取。\r\n诊断信息："+(gLastOutput.empty()?L"ffprobe 没有返回信息":gLastOutput); }
    if(fps!=L"未知"){ auto slash=fps.find(L'/'); if(slash!=std::wstring::npos){ try { double a=std::stod(fps.substr(0,slash)),b=std::stod(fps.substr(slash+1)); if(b) { wchar_t t[32]; swprintf_s(t,L"%.2f FPS",a/b); fps=t; } }catch(...){} } }
    wchar_t size[80]; swprintf_s(size,L"%.2f MB",mb);
    std::wstring ext=p.extension().wstring(); if(!ext.empty() && ext[0]==L'.') ext.erase(0,1); std::transform(ext.begin(),ext.end(),ext.begin(),towupper); if(ext.empty()) ext=L"未知";
    return L"文件名："+p.filename().wstring()+L"\r\n文件大小："+size+L"\r\n视频时长："+FormatDuration(dur)+L"\r\n分辨率："+w+L" × "+h+L"\r\n帧率："+fps+L"\r\n封装格式："+ext+L"\r\n视频编码："+codec;
}
bool IsVideo(const fs::path& p){ std::wstring e=p.extension().wstring(); std::transform(e.begin(),e.end(),e.begin(),towlower); const wchar_t* ex[]={L".mp4",L".mkv",L".avi",L".mov",L".wmv",L".flv",L".webm",L".m4v",L".ts",L".m2ts",L".mpeg",L".mpg",L".3gp",L".mts",L".vob",L".ogv",L".asf"}; for(auto x:ex) if(e==x) return true; return false; }
void SetStatus(const std::wstring& s){ SetWindowTextW(gStatus,s.c_str()); }
void HideCopyError(){ if(gCopyBtn){ ShowWindow(gCopyBtn,SW_HIDE); EnableWindow(gCopyBtn,FALSE); } }
void ShowCopyError(const std::wstring& details){ gErrorDetails=details; if(gCopyBtn){ SetWindowTextW(gCopyBtn,L"复制错误"); ShowWindow(gCopyBtn,SW_SHOW); EnableWindow(gCopyBtn,TRUE); } }
void ClearPreview(){ gBitmap.reset(); if(!gPreviewFile.empty()){ std::error_code ec; fs::remove(gPreviewFile,ec); } gPreviewFile.clear(); InvalidateRect(gPreview,nullptr,TRUE); EnableWindow(gSaveBtn,FALSE); HideCopyError(); gErrorDetails.clear(); }
bool ProbeDurationSeconds(const fs::path& file,double& seconds,std::wstring& diagnostic);

void RefreshPreview(){
    if(gFolderMode || gVideo.empty()){ SetStatus(L"当前为文件夹模式，请先选择单个视频"); return; }
    wchar_t t[128]{}; GetWindowTextW(gTime,t,128); std::wstring stamp=t; if(stamp.empty()) stamp=L"0";
    double requestedSeconds=0;
    try { size_t used=0; requestedSeconds=std::stod(stamp,&used); if(used!=stamp.size() || requestedSeconds<0 || !std::isfinite(requestedSeconds)){ SetStatus(L"截取时间格式不正确，请输入非负秒数，例如 5.250"); ShowCopyError(L"截取时间格式不正确："+stamp); return; } }
    catch(...){ SetStatus(L"截取时间格式不正确，请输入非负秒数，例如 5.250"); ShowCopyError(L"截取时间格式不正确："+stamp); return; }

    // Validate the requested timestamp before invoking FFmpeg. At the exact duration
    // there may be no decodable frame left, so treat >= duration as out of range.
    double durationSeconds=0; std::wstring probeDiagnostic;
    if(!ProbeDurationSeconds(fs::path(gVideo),durationSeconds,probeDiagnostic)){
        std::wstring message=L"无法读取该视频的时长，因此暂时不能生成预览。\n\n请确认 ffprobe.exe 与软件放在同一目录，且视频文件可正常读取。";
        MessageBoxW(gMain,message.c_str(),L"无法检查视频时长",MB_OK|MB_ICONERROR);
        SetStatus(L"无法读取视频时长，未生成预览");
        ShowCopyError(L"VideoCover 单视频时长检查失败\r\n视频文件："+gVideo+L"\r\nffprobe 路径："+FindTool(L"ffprobe.exe")+L"\r\n诊断信息：\r\n"+(probeDiagnostic.empty()?L"无错误输出":probeDiagnostic));
        return;
    }
    if(requestedSeconds>=durationSeconds){
        wchar_t req[64]{},dur[64]{}; swprintf_s(req,L"%.3f",requestedSeconds); swprintf_s(dur,L"%.3f",durationSeconds);
        std::wstring message=L"截取时间超出视频时长，未生成预览。\n\n设置时间："+std::wstring(req)+L" 秒\n视频时长："+dur+L" 秒\n\n请输入小于视频时长的时间。";
        MessageBoxW(gMain,message.c_str(),L"截取时间超出视频时长",MB_OK|MB_ICONWARNING);
        SetStatus(L"截取时间超出视频时长，未生成预览；原封面未更改");
        ShowCopyError(L"VideoCover 单视频截取时间超出视频时长\r\n视频文件："+gVideo+L"\r\n设置时间："+stamp+L" 秒\r\n视频时长："+dur+L" 秒\r\n处理结果：已阻止生成，原封面未更改。");
        return;
    }

    // Release GDI+'s previous file handle before cleaning the old preview image.
    gBitmap.reset();
    if(!gPreviewFile.empty()){ std::error_code ec; fs::remove(gPreviewFile,ec); }
    gPreviewFile.clear(); InvalidateRect(gPreview,nullptr,TRUE); EnableWindow(gSaveBtn,FALSE); HideCopyError(); gErrorDetails.clear();

    // A unique output filename prevents FFmpeg from colliding with a still-open/stale JPG.
    fs::path out=fs::temp_directory_path()/(L"VideoCover_preview_"+std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(++gPreviewSeq)+L".jpg");
    SetStatus(L"正在截取预览画面…");
    std::wstring ffmpeg=FindTool(L"ffmpeg.exe");
    RunTool(ffmpeg,{L"-hide_banner",L"-loglevel",L"error",L"-y",L"-ss",stamp,L"-i",gVideo,L"-vf",L"scale=trunc(iw/2)*2:trunc(ih/2)*2,format=yuvj420p",L"-c:v",L"mjpeg",L"-threads:v",L"1",L"-pix_fmt",L"yuvj420p",L"-strict",L"unofficial",L"-frames:v",L"1",L"-q:v",L"2",out.wstring()});
    std::error_code ec; bool outputExists=fs::exists(out,ec) && !ec; auto outputSize=outputExists?fs::file_size(out,ec):0;
    if(gLastExitCode!=0 || !outputExists || outputSize==0){
        wchar_t ecbuf[64]{}; swprintf_s(ecbuf,L"%lu (0x%08lX)",(unsigned long)gLastExitCode,(unsigned long)gLastExitCode);
        std::wstring tail=gLastOutput; if(tail.size()>260) tail=tail.substr(tail.size()-260);
        SetStatus(L"预览失败，错误码 "+std::wstring(ecbuf)+L"。点击‘复制错误’可复制完整诊断信息。");
        std::wstring details=L"VideoCover 预览失败\r\n视频文件："+gVideo+L"\r\n截取时间（秒）："+stamp+L"\r\nFFmpeg 路径："+ffmpeg+L"\r\n退出码："+ecbuf+L"\r\n输出信息：\r\n"+(gLastOutput.empty()?L"（FFmpeg 没有返回错误文本）":gLastOutput);
        ShowCopyError(details);
        if(outputExists) fs::remove(out,ec);
        return;
    }
    gPreviewFile=out.wstring(); gBitmap.reset(Bitmap::FromFile(gPreviewFile.c_str())); InvalidateRect(gPreview,nullptr,TRUE);
    if(gBitmap && gBitmap->GetLastStatus()==Ok){ EnableWindow(gSaveBtn,TRUE); HideCopyError(); SetStatus(L"预览已更新，可以保存封面"); }
    else { gBitmap.reset(); fs::remove(out,ec); gPreviewFile.clear(); SetStatus(L"预览图片读取失败，点击‘复制错误’可复制诊断信息"); ShowCopyError(L"VideoCover 预览图片读取失败。\r\n视频文件："+gVideo+L"\r\n截取时间："+stamp+L"\r\n输出文件："+out.wstring()); }
}
void CopyErrorToClipboard(){ if(gErrorDetails.empty()) return; if(!OpenClipboard(gMain)){ SetStatus(L"无法打开剪贴板，请稍后重试"); return; } EmptyClipboard(); size_t bytes=(gErrorDetails.size()+1)*sizeof(wchar_t); HGLOBAL mem=GlobalAlloc(GMEM_MOVEABLE,bytes); if(!mem){ CloseClipboard(); SetStatus(L"复制失败：内存分配失败"); return; } void* ptr=GlobalLock(mem); if(!ptr){ GlobalFree(mem); CloseClipboard(); SetStatus(L"复制失败：无法锁定内存"); return; } memcpy(ptr,gErrorDetails.c_str(),bytes); GlobalUnlock(mem); if(!SetClipboardData(CF_UNICODETEXT,mem)){ GlobalFree(mem); CloseClipboard(); SetStatus(L"复制失败：系统剪贴板不可用"); return; } CloseClipboard(); SetStatus(L"错误信息已复制到剪贴板"); }
LRESULT CALLBACK PreviewProc(HWND h,UINT m,WPARAM w,LPARAM l){ if(m==WM_CTLCOLORSTATIC){ HWND child=(HWND)l; RECT cr{}; GetWindowRect(child,&cr); MapWindowPoints(nullptr,h,(POINT*)&cr,2); if(cr.top<58){ SetTextColor((HDC)w,RGB(255,255,255)); SetBkMode((HDC)w,TRANSPARENT); return (LRESULT)GetStockObject(NULL_BRUSH); } }
 if(m==WM_PAINT){ PAINTSTRUCT ps; HDC dc=BeginPaint(h,&ps); RECT r; GetClientRect(h,&r); HBRUSH bg=CreateSolidBrush(RGB(250,251,253)); FillRect(dc,&r,bg); DeleteObject(bg); if(gBitmap && gBitmap->GetLastStatus()==Ok){ Graphics gr(dc); gr.SetInterpolationMode(InterpolationModeHighQualityBicubic); UINT bw=gBitmap->GetWidth(),bh=gBitmap->GetHeight(); double scale=std::min((double)(r.right-32)/bw,(double)(r.bottom-32)/bh); int dw=(int)(bw*scale),dh=(int)(bh*scale); gr.DrawImage(gBitmap.get(),(r.right-dw)/2,(r.bottom-dh)/2,dw,dh); } else { SetBkMode(dc,TRANSPARENT); SetTextColor(dc,RGB(125,135,150)); HFONT f=(HFONT)GetStockObject(DEFAULT_GUI_FONT); SelectObject(dc,f); DrawTextW(dc,L"选择一个视频，然后点击「生成预览」\n截取画面将在这里显示",-1,&r,DT_CENTER|DT_VCENTER|DT_WORDBREAK); } EndPaint(h,&ps); return 0;} return DefWindowProcW(h,m,w,l); }
void AddControl(const wchar_t* cls,const wchar_t* text,int x,int y,int w,int h,int id,DWORD style=WS_CHILD|WS_VISIBLE){ CreateWindowW(cls,text,style,x,y,w,h,gMain,(HMENU)(INT_PTR)id,GetModuleHandleW(nullptr),nullptr); }
std::wstring ReadTimeText(){ wchar_t t[128]{}; GetWindowTextW(gTime,t,128); return t[0]?t:L"0"; }
bool ValidTime(const std::wstring& stamp){ try{ size_t used=0; double v=std::stod(stamp,&used); return used==stamp.size() && v>=0 && std::isfinite(v); }catch(...){ return false; } }
void PumpMessages(){ MSG msg; while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){ TranslateMessage(&msg); DispatchMessageW(&msg); } }
bool ProbeDurationSeconds(const fs::path& file,double& seconds,std::wstring& diagnostic){
    std::wstring output=RunTool(FindTool(L"ffprobe.exe"),{
        L"-v",L"error",L"-show_entries",L"format=duration",
        L"-of",L"default=noprint_wrappers=1:nokey=1",file.wstring()
    });
    diagnostic=gLastOutput;
    if(gLastExitCode!=0 || output.empty()) return false;
    std::wistringstream lines(output); std::wstring line;
    while(std::getline(lines,line)){
        while(!line.empty() && iswspace(line.front())) line.erase(line.begin());
        while(!line.empty() && iswspace(line.back())) line.pop_back();
        if(line.empty()) continue;
        try{
            size_t used=0; double value=std::stod(line,&used);
            if(used==line.size() && std::isfinite(value) && value>0){ seconds=value; return true; }
        }catch(...){}
    }
    return false;
}
void BatchGenerate(){
    if(!gFolderMode || gFolder.empty()) return;
    std::wstring stamp=ReadTimeText();
    if(!ValidTime(stamp)){ SetStatus(L"截取时间格式不正确，请输入非负秒数，例如 5.250"); return; }
    double requestedSeconds=0;
    try { requestedSeconds=std::stod(stamp); } catch(...) { SetStatus(L"截取时间格式不正确"); return; }
    if(MessageBoxW(gMain,L"将处理所选文件夹及其全部子文件夹中的视频，统一使用当前截取时间。\n\n只有成功生成新封面后才会替换旧封面；超出视频时长的文件会跳过，原有封面不会被覆盖。是否继续？",L"确认批量生成",MB_ICONQUESTION|MB_YESNO)!=IDYES) return;

    std::vector<fs::path> files;
    std::error_code ec;
    SetStatus(L"正在扫描视频文件…"); SendMessageW(gProgress,PBM_SETPOS,0,0); PumpMessages();
    for(fs::recursive_directory_iterator it(gFolder,fs::directory_options::skip_permission_denied,ec),end;it!=end;it.increment(ec)){
        if(ec){ ec.clear(); continue; }
        if(!it->is_regular_file(ec)){ ec.clear(); continue; }
        if(IsVideo(it->path())) files.push_back(it->path());
    }
    const size_t total=files.size();
    if(total==0){ SetStatus(L"所选文件夹及其子文件夹中没有找到支持的视频文件"); return; }
    SendMessageW(gProgress,PBM_SETRANGE32,0,(LPARAM)total); SendMessageW(gProgress,PBM_SETPOS,0,0);
    EnableWindow(gBatchBtn,FALSE); EnableWindow(gPreviewBtn,FALSE); EnableWindow(gSaveBtn,FALSE);
    size_t ok=0,failed=0,skipped=0; std::wstring failures,skipDetails; std::wstring ffmpeg=FindTool(L"ffmpeg.exe");
    for(size_t i=0;i<total;++i){
        const fs::path& file=files[i];
        SetStatus(L"正在检查 "+std::to_wstring(i+1)+L" / "+std::to_wstring(total)+L"："+file.filename().wstring());
        SendMessageW(gProgress,PBM_SETPOS,(WPARAM)i,0); PumpMessages();

        double duration=0; std::wstring probeDiagnostic;
        if(!ProbeDurationSeconds(file,duration,probeDiagnostic)){
            ++failed;
            if(failures.size()<16000) failures+=L"文件："+file.wstring()+L"\r\n原因：无法读取视频时长，无法判断截取时间是否有效。\r\nffprobe：\r\n"+(probeDiagnostic.empty()?L"无错误输出":probeDiagnostic)+L"\r\n--------------------\r\n";
            SendMessageW(gProgress,PBM_SETPOS,(WPARAM)(i+1),0); PumpMessages();
            continue;
        }
        if(requestedSeconds>=duration){
            ++skipped;
            wchar_t dur[64]{}; swprintf_s(dur,L"%.3f",duration);
            if(skipDetails.size()<16000) skipDetails+=L"文件："+file.wstring()+L"\r\n设置时间："+stamp+L" 秒\r\n视频时长："+dur+L" 秒\r\n原因：截取时间达到或超出视频时长，已跳过，未覆盖原有封面。\r\n--------------------\r\n";
            SendMessageW(gProgress,PBM_SETPOS,(WPARAM)(i+1),0); PumpMessages();
            continue;
        }

        SetStatus(L"正在生成 "+std::to_wstring(i+1)+L" / "+std::to_wstring(total)+L"："+file.filename().wstring());
        PumpMessages();
        fs::path dest=vc_cache::CoverPathForVideo(file);
        std::error_code check;
        bool encoded=false;
        DWORD moveError=0;
        fs::path rawTemp, compressedTemp;
        if (!dest.empty()) {
            fs::create_directories(dest.parent_path(), check);
            if (!check) {
                const std::wstring suffix=L"_"+std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(i);
                rawTemp=dest.parent_path()/(dest.stem().wstring()+L"_raw"+suffix+L".jpg");
                compressedTemp=dest.parent_path()/(dest.stem().wstring()+L"_new"+suffix+L".jpg");
                fs::remove(rawTemp,check); check.clear(); fs::remove(compressedTemp,check); check.clear();
                RunTool(ffmpeg,{L"-hide_banner",L"-loglevel",L"error",L"-y",L"-ss",stamp,L"-i",file.wstring(),L"-vf",L"scale=trunc(iw/2)*2:trunc(ih/2)*2,format=yuvj420p",L"-c:v",L"mjpeg",L"-threads:v",L"1",L"-pix_fmt",L"yuvj420p",L"-strict",L"unofficial",L"-frames:v",L"1",L"-q:v",L"2",rawTemp.wstring()});
                bool rawExists=fs::exists(rawTemp,check)&&!check; auto rawBytes=rawExists?fs::file_size(rawTemp,check):0;
                encoded=(gLastExitCode==0 && rawExists && !check && rawBytes>0 && SaveCompressedJpeg(rawTemp.wstring(),compressedTemp));
                if (!encoded && gLastExitCode==0) { gLastExitCode=ERROR_INVALID_DATA; gLastOutput=L"封面压缩或缓存图片生成失败。"; }
                if (encoded) {
                    if (!vc_cache::RecordSourceVideo(compressedTemp, file)) {
                        gLastExitCode = ERROR_WRITE_FAULT;
                        gLastOutput = L"无法将来源信息写入 JPG 元数据；为保证缓存可安全迁移和清理，已保留原封面。";
                        encoded = false;
                    } else if (!MoveFileExW(compressedTemp.c_str(),dest.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) {
                        moveError=GetLastError(); encoded=false;
                    }
                }
            }
        }
        if (!rawTemp.empty()) fs::remove(rawTemp,check);
        if (!compressedTemp.empty()) fs::remove(compressedTemp,check);
        if (encoded) { ++ok; NotifyVideoThumbnailChanged(file.wstring()); }
        else {
            ++failed;
            if(failures.size()<16000){
                wchar_t ecbuf[64]{}; swprintf_s(ecbuf,L"%lu (0x%08lX)",(unsigned long)(moveError?moveError:gLastExitCode),(unsigned long)(moveError?moveError:gLastExitCode));
                failures+=L"文件："+file.wstring()+L"\r\n时间："+stamp+L" 秒\r\n缓存目标："+(dest.empty()?L"无法确定缓存目录":dest.wstring())+L"\r\n退出码："+ecbuf+L"\r\n"+(gLastOutput.empty()?L"封面缓存生成失败，请检查 LOCALAPPDATA 目录权限或 FFmpeg 输出。":gLastOutput)+L"\r\n--------------------\r\n";
            }
        }
        SendMessageW(gProgress,PBM_SETPOS,(WPARAM)(i+1),0); PumpMessages();
    }
    EnableWindow(gBatchBtn,TRUE);
    gErrorDetails=L"VideoCover 文件夹批量生成结果\r\n文件夹："+gFolder+L"\r\n统一截取时间："+stamp+L" 秒\r\n扫描视频："+std::to_wstring(total)+L"\r\n成功生成封面："+std::to_wstring(ok)+L"\r\n失败："+std::to_wstring(failed)+L"\r\n跳过（截取时间达到或超出视频时长）："+std::to_wstring(skipped)+L"\r\n\r\n"+
        (skipDetails.empty()?L"":L"跳过详情：\r\n"+skipDetails)+
        (failures.empty()?L"":L"失败详情：\r\n"+failures)+
        ((skipDetails.empty()&&failures.empty())?L"全部视频均成功生成封面。":L"");
    if(failed||skipped){ ShowCopyError(gErrorDetails); SetWindowTextW(gCopyBtn,L"复制结果"); SetStatus(L"批量处理完成：成功 "+std::to_wstring(ok)+L"，失败 "+std::to_wstring(failed)+L"，跳过 "+std::to_wstring(skipped)+L"。可复制处理报告。"); }
    else { HideCopyError(); SetStatus(L"批量处理完成：扫描 "+std::to_wstring(total)+L" 个视频，成功生成 "+std::to_wstring(ok)+L" 张封面。"); }
}

// ---------------- Cache settings window ----------------
static constexpr int ID_SETTINGS_CLEAR = 204;
static constexpr int ID_SETTINGS_REFRESH_MISSING = 205;
struct ManagedCacheEntry { fs::path cover; fs::path sourceVideo; };

static std::vector<ManagedCacheEntry> FindManagedCacheEntries(const fs::path& directory, bool& scanFailed) {
    std::vector<ManagedCacheEntry> entries;
    scanFailed = false;
    std::error_code ec;
    if (!fs::exists(directory, ec)) { scanFailed = static_cast<bool>(ec); return entries; }
    for (fs::directory_iterator it(directory, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        std::error_code itemError;
        if (!it->is_regular_file(itemError) || itemError) continue;
        const fs::path cover = it->path();
        if (_wcsicmp(cover.extension().c_str(), L".jpg") != 0 || !vc_cache::IsManagedCoverFile(cover)) continue;
        fs::path source;
        if (!vc_cache::ReadSourceVideo(cover, source)) continue;
        entries.push_back({cover, source});
    }
    scanFailed = static_cast<bool>(ec);
    return entries;
}

static bool FilesAreIdentical(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    const auto sizeA = fs::file_size(a, ec); if (ec) return false;
    const auto sizeB = fs::file_size(b, ec); if (ec || sizeA != sizeB) return false;
    HANDLE ha = CreateFileW(a.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (ha == INVALID_HANDLE_VALUE) return false;
    HANDLE hb = CreateFileW(b.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hb == INVALID_HANDLE_VALUE) { CloseHandle(ha); return false; }
    BYTE ba[64 * 1024], bb[64 * 1024];
    bool same = true;
    for (;;) {
        DWORD ra = 0, rb = 0;
        if (!ReadFile(ha, ba, sizeof(ba), &ra, nullptr) || !ReadFile(hb, bb, sizeof(bb), &rb, nullptr)) { same = false; break; }
        if (ra != rb || (ra && memcmp(ba, bb, ra) != 0)) { same = false; break; }
        if (!ra) break;
    }
    CloseHandle(hb); CloseHandle(ha);
    return same;
}

static bool CopyFileWithoutOverwritingUnrelated(const fs::path& source, const fs::path& target) {
    std::error_code ec;
    if (fs::exists(target, ec)) {
        if (ec || !FilesAreIdentical(source, target)) return false;
        DWORD attrs = GetFileAttributesW(target.c_str());
        return attrs != INVALID_FILE_ATTRIBUTES && SetFileAttributesW(target.c_str(), attrs | FILE_ATTRIBUTE_HIDDEN);
    }
    if (ec) return false;
    if (!fs::copy_file(source, target, fs::copy_options::none, ec) || ec) return false;
    DWORD attrs = GetFileAttributesW(target.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || !SetFileAttributesW(target.c_str(), attrs | FILE_ATTRIBUTE_HIDDEN)) return false;
    return true;
}

static fs::path NormalizeDirectoryPath(const fs::path& value, std::error_code& ec) {
    fs::path absolute = fs::absolute(value, ec).lexically_normal();
    if (ec) return {};
    std::wstring text = absolute.wstring();
    const size_t rootLength = absolute.root_path().wstring().size();
    while (text.size() > rootLength && !text.empty() && (text.back() == L'\\' || text.back() == L'/')) text.pop_back();
    return fs::path(text);
}

static bool IsPathWithin(const fs::path& child, const fs::path& parent) {
    std::error_code ec;
    const fs::path childPath = NormalizeDirectoryPath(child, ec); if (ec) return false;
    const fs::path parentPath = NormalizeDirectoryPath(parent, ec); if (ec) return false;
    const std::wstring c = childPath.wstring(), p = parentPath.wstring();
    if (c.size() < p.size()) return false;
    if (_wcsnicmp(c.c_str(), p.c_str(), p.size()) != 0) return false;
    if (c.size() == p.size()) return true;
    if (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) return true;
    return c[p.size()] == L'\\' || c[p.size()] == L'/';
}

static bool SameDirectoryPath(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    const fs::path pa = NormalizeDirectoryPath(a, ec); if (ec) return false;
    const fs::path pb = NormalizeDirectoryPath(b, ec); if (ec) return false;
    return _wcsicmp(pa.c_str(), pb.c_str()) == 0;
}

static bool MigrateCache(const fs::path& oldDir, const fs::path& newDir, std::wstring& message) {
    std::error_code ec;
    if (oldDir.empty() || newDir.empty()) { message = L"缓存目录路径无效。"; return false; }
    fs::path oldAbs = NormalizeDirectoryPath(oldDir, ec); if (ec) { message = L"无法解析原缓存目录。"; return false; }
    fs::path newAbs = NormalizeDirectoryPath(newDir, ec); if (ec) { message = L"无法解析新缓存目录。"; return false; }
    if (_wcsicmp(oldAbs.c_str(), newAbs.c_str()) == 0) {
        fs::create_directories(newAbs, ec);
        if (ec) { message = L"无法创建缓存目录：" + newAbs.wstring(); return false; }
        message = L"新旧缓存位置相同，无需迁移。"; return true;
    }
    if (IsPathWithin(newAbs, oldAbs) || IsPathWithin(oldAbs, newAbs)) {
        message = L"新旧缓存目录不能相互嵌套，请选择两个独立文件夹。"; return false;
    }
    fs::create_directories(newAbs, ec);
    if (ec) { message = L"无法创建新缓存目录：" + newAbs.wstring(); return false; }
    const bool oldExists = fs::exists(oldAbs, ec);
    if (ec) { message = L"无法访问原缓存目录。"; return false; }
    if (!oldExists) { message = L"原缓存目录尚不存在，无需迁移。"; return true; }
    bool scanFailed = false;
    const auto entries = FindManagedCacheEntries(oldAbs, scanFailed);
    if (scanFailed) { message = L"读取原缓存目录失败，迁移未完成；原缓存保持不变。"; return false; }
    size_t copiedEntries = 0;
    for (const auto& entry : entries) {
        const fs::path newCover = newAbs / entry.cover.filename();
        if (!CopyFileWithoutOverwritingUnrelated(entry.cover, newCover)) {
            message = L"迁移缓存失败：" + entry.cover.filename().wstring() +
                      L"\r\n新目录存在同名但内容不同的文件，或当前目录不可写。\r\n原缓存未删除，设置未切换。";
            return false;
        }
        if (!vc_cache::IsManagedCoverFile(newCover)) {
            message = L"迁移后的封面校验失败：" + entry.cover.filename().wstring() +
                      L"\r\n原缓存未删除，设置未切换。";
            return false;
        }
        ++copiedEntries;
    }
    message = L"已迁移并校验 " + std::to_wstring(copiedEntries) + L" 张单文件封面缓存。";
    return true;
}

static bool RefreshOldCacheAfterSwitch(const fs::path& oldDir, const fs::path& newDir) {
    if (SameDirectoryPath(oldDir, newDir)) return true;
    bool scanFailed = false;
    const auto entries = FindManagedCacheEntries(oldDir, scanFailed);
    for (const auto& entry : entries) NotifyVideoThumbnailRemoved(entry.sourceVideo.wstring());
    return !scanFailed;
}

// Delete only JPGs positively identified as VideoCover cache entries.
// Unrelated files and the old directory itself are always preserved.
static size_t DeleteManagedCacheFiles(const fs::path& oldDir, bool& scanFailed, size_t& deleteFailed) {
    scanFailed = false;
    deleteFailed = 0;
    std::error_code ec;
    if (!fs::exists(oldDir, ec)) { scanFailed = static_cast<bool>(ec); return 0; }
    const auto entries = FindManagedCacheEntries(oldDir, scanFailed);
    if (scanFailed) return 0;
    size_t removed = 0;
    for (const auto& entry : entries) {
        DWORD attrs = GetFileAttributesW(entry.cover.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) {
            if (!SetFileAttributesW(entry.cover.c_str(), FILE_ATTRIBUTE_NORMAL)) { ++deleteFailed; continue; }
        }
        std::error_code removeError;
        if (fs::remove(entry.cover, removeError) && !removeError) ++removed;
        else ++deleteFailed;
    }
    return removed;
}

static int CALLBACK CacheFolderPickerCallback(HWND dialog, UINT message, LPARAM, LPARAM data);

static void MigrateAndSaveCache() {
    if (gScanRunning.load()) return;

    const fs::path oldDir = vc_cache::CacheDirectory();
    const std::wstring initialPath = oldDir.wstring();
    BROWSEINFOW bi{};
    bi.hwndOwner = gSettingsWindow;
    bi.lpszTitle = L"选择新的封面缓存文件夹。迁移并校验成功、切换生效后，将自动删除旧目录中 VideoCover 生成的封面缓存。";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_EDITBOX;
    bi.lpfn = CacheFolderPickerCallback;
    bi.lParam = reinterpret_cast<LPARAM>(initialPath.c_str());
    LPITEMIDLIST id = SHBrowseForFolderW(&bi);
    if (!id) return;

    wchar_t selected[32768]{};
    const bool gotPath = SHGetPathFromIDListW(id, selected) != FALSE;
    CoTaskMemFree(id);
    if (!gotPath || !selected[0]) {
        MessageBoxW(gSettingsWindow, L"无法读取所选文件夹，缓存位置未更改。", L"迁移缓存", MB_OK | MB_ICONERROR);
        return;
    }

    std::error_code ec;
    const fs::path newDir(selected);
    fs::create_directories(newDir, ec);
    if (ec || !fs::is_directory(newDir, ec) || ec) {
        MessageBoxW(gSettingsWindow, L"无法创建或访问所选文件夹，请检查路径和权限。原缓存位置未更改。", L"迁移缓存", MB_OK | MB_ICONERROR);
        return;
    }

    std::wstring report;
    if (!MigrateCache(oldDir, newDir, report)) {
        MessageBoxW(gSettingsWindow, report.c_str(), L"迁移缓存失败", MB_OK | MB_ICONWARNING);
        return;
    }

    if (!SameDirectoryPath(oldDir, newDir) && !vc_cache::SetCacheDirectory(newDir)) {
        // Migration only copies files. If saving the new path fails, the active
        // registry setting remains the old path and the original cache is intact.
        MessageBoxW(gSettingsWindow,
            L"缓存文件已复制并校验，但无法保存新的缓存位置。软件仍使用原缓存目录；原缓存未删除。请检查当前用户注册表权限后重试。",
            L"保存缓存位置失败", MB_OK | MB_ICONERROR);
        return;
    }

    bool refreshOk = true;
    size_t deletedOld = 0, deleteFailed = 0;
    bool deleteScanFailed = false;
    if (!SameDirectoryPath(oldDir, newDir)) {
        refreshOk = RefreshOldCacheAfterSwitch(oldDir, newDir);
        // The new location is now active and all managed files were copied and
        // verified. Only now remove old VideoCover-owned JPGs.
        deletedOld = DeleteManagedCacheFiles(oldDir, deleteScanFailed, deleteFailed);
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    }

    if (!refreshOk) {
        report += L"\r\n\r\n新缓存位置已保存。部分视频的资源管理器缩略图未能自动刷新，可重新打开对应文件夹。";
    }
    report += L"\r\n\r\n已删除旧目录中的 VideoCover 封面缓存：" + std::to_wstring(deletedOld) + L" 个文件。";
    if (deleteScanFailed || deleteFailed) {
        report += L"\r\n仍有 " + std::to_wstring(deleteFailed + (deleteScanFailed ? 1 : 0)) + L" 项未能删除，请检查旧目录权限后手动清理。";
    }
    report += L"\r\n旧目录中的其他文件不会被删除。";
    if (gMain) SetStatus(L"缓存迁移完成，当前使用新缓存目录。");
    MessageBoxW(gSettingsWindow, report.c_str(), L"迁移并保存缓存完成", MB_OK | (refreshOk ? MB_ICONINFORMATION : MB_ICONWARNING));
    if (gSettingsWindow) DestroyWindow(gSettingsWindow);
}

static void RefreshMissingCoverFolder() {
    if (gScanRunning.load()) return;
    BROWSEINFOW bi{};
    bi.hwndOwner = gSettingsWindow;
    bi.lpszTitle = L"选择需要检查并刷新缩略图的视频文件夹";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    LPITEMIDLIST id = SHBrowseForFolderW(&bi);
    if (!id) return;

    wchar_t selected[MAX_PATH]{};
    const bool gotPath = SHGetPathFromIDListW(id, selected) != FALSE;
    CoTaskMemFree(id);
    if (!gotPath || !selected[0]) return;

    const fs::path root(selected);
    std::error_code ec;
    if (!fs::exists(root, ec) || ec || !fs::is_directory(root, ec) || ec) {
        MessageBoxW(gSettingsWindow, L"无法访问所选文件夹。", L"刷新缩略图", MB_OK | MB_ICONERROR);
        return;
    }

    gScanRunning.store(true);
    SetScanUiLocked(true);
    if (gScanButton) EnableWindow(gScanButton, FALSE);
    if (gScanProgress) {
        ShowWindow(gScanProgress, SW_SHOW);
        SendMessageW(gScanProgress, PBM_SETMARQUEE, TRUE, 35);
    }
    if (gScanStatus) SetWindowTextW(gScanStatus, L"正在扫描磁盘并检查封面，请稍候……");
    if (gMain) SetStatus(L"正在扫描所选目录；扫描期间软件仍可响应，请勿关闭窗口。");
    const HWND target = gSettingsWindow;

    std::thread([root, target]() {
        auto result = std::make_unique<ScanResult>();
        std::error_code iterError;
        fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, iterError), end;
        while (it != end) {
            if (iterError) {
                result->failed = true;
                iterError.clear();
                it.increment(iterError);
                continue;
            }
            std::error_code itemError;
            if (it->is_regular_file(itemError) && !itemError && IsVideo(it->path())) {
                ++result->scanned;
                const fs::path expectedCover = vc_cache::CoverPathForVideo(it->path());
                bool hasValidCover = false;
                if (!expectedCover.empty() && fs::exists(expectedCover, itemError) && !itemError)
                    hasValidCover = vc_cache::IsManagedCoverFile(expectedCover);
                if (hasValidCover) {
                    // Force Explorer to extract the current VideoCover JPG even
                    // when a valid cache already exists; migration used to do
                    // this implicitly, while the old scan only refreshed misses.
                    NotifyVideoThumbnailChanged(it->path().wstring());
                } else {
                    // No custom cover exists: force extraction to fall back to
                    // the original/native thumbnail provider.
                    NotifyVideoThumbnailRemoved(it->path().wstring());
                }
                ++result->refreshed;
                if ((result->scanned % 25) == 0)
                    PostMessageW(target, WM_VC_SCAN_PROGRESS, (WPARAM)result->scanned, (LPARAM)result->refreshed);
            } else if (itemError) {
                result->failed = true;
            }
            iterError.clear();
            it.increment(iterError);
        }
        if (iterError) result->failed = true;
        PostMessageW(target, WM_VC_SCAN_DONE, 0, (LPARAM)result.release());
    }).detach();
}

static void UninstallFromSettings() {
    const int choice = MessageBoxW(gSettingsWindow,
        L"请选择卸载方式：\r\n\r\n“是”：正常卸载，移除缩略图组件并恢复视频原有缩略图，保留封面缓存备份。\r\n\r\n“否”：完全卸载，移除缩略图组件、恢复视频原有缩略图，并删除经过验证的 VideoCover 专属封面缓存。\r\n\r\n两种方式都会自动删除本软件程序文件夹。原视频文件和其他图片不会被删除。",
        L"卸载 VideoCover", MB_YESNOCANCEL | MB_ICONWARNING | MB_DEFBUTTON1);
    if (choice == IDCANCEL) return;
    const bool normalMode = choice == IDYES;
    const wchar_t* mode = normalMode ? L"normal" : L"complete";
    if (gScanRunning.load()) {
        MessageBoxW(gSettingsWindow, L"磁盘扫描尚未结束，请完成扫描后再卸载。", L"无法卸载", MB_OK | MB_ICONINFORMATION);
        return;
    }
    const fs::path script = fs::path(ExeDir()) / L"uninstall.bat";
    if (!fs::exists(script)) {
        MessageBoxW(gSettingsWindow, L"找不到 uninstall.bat，请确认没有单独移动或删除卸载脚本。", L"卸载失败", MB_OK | MB_ICONERROR);
        return;
    }
    if (gSettingsWindow) EnableWindow(gSettingsWindow, FALSE);
    // Invalidate every known custom-cover video while the provider can still
    // delegate to the original handler. This restores native thumbnails for
    // both uninstall modes; normal uninstall merely keeps the unused JPG files.
    bool cacheScanFailed = false;
    const auto managedCovers = FindManagedCacheEntries(vc_cache::CacheDirectory(), cacheScanFailed);
    // Hide the custom JPGs temporarily so forced extraction falls through to
    // the original Windows/third-party thumbnail handler. Normal uninstall
    // restores these inert backups; complete uninstall deletes them.
    std::vector<std::pair<fs::path, fs::path>> heldCovers;
    for (const auto& entry : managedCovers) {
        fs::path held = entry.cover;
        held += L".vc-uninstall-hold";
        std::error_code moveError;
        fs::rename(entry.cover, held, moveError);
        if (!moveError) {
            heldCovers.emplace_back(entry.cover, held);
            NotifyVideoThumbnailRemoved(entry.sourceVideo.wstring());
        }
    }
    if (cacheScanFailed || heldCovers.size() != managedCovers.size()) {
        for (const auto& held : heldCovers) {
            std::error_code restoreError;
            fs::rename(held.second, held.first, restoreError);
        }
        if (gSettingsWindow) EnableWindow(gSettingsWindow, TRUE);
        MessageBoxW(gSettingsWindow, L"无法完整检查或暂存封面缓存，已取消卸载，避免部分视频无法恢复原有缩略图。请检查缓存目录权限后重试。", L"卸载已取消", MB_OK | MB_ICONWARNING);
        return;
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    SetStatus(L"正在恢复原有缩略图并卸载 VideoCover，请稍候……");
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"open";
    sei.lpFile = script.c_str();
    sei.lpParameters = mode;
    const std::wstring workingDirectory = ExeDir();
    sei.lpDirectory = workingDirectory.c_str();
    sei.nShow = SW_HIDE;
    gLastExitCode = ERROR_GEN_FAILURE;
    if (ShellExecuteExW(&sei) && sei.hProcess) {
        WaitForSingleObject(sei.hProcess, INFINITE);
        GetExitCodeProcess(sei.hProcess, &gLastExitCode);
        CloseHandle(sei.hProcess);
    } else {
        gLastExitCode = GetLastError();
    }
    if (gLastExitCode == 0) {
        for (const auto& held : heldCovers) {
            std::error_code cleanupError;
            if (normalMode) fs::rename(held.second, held.first, cleanupError);
            else fs::remove(held.second, cleanupError);
        }
        MessageBoxW(gMain, normalMode
            ? L"VideoCover 已正常卸载。视频原有缩略图已请求恢复，封面缓存备份已保留。程序文件夹将在软件退出后自动删除。"
            : L"VideoCover 已完全卸载。视频原有缩略图已请求恢复，经过验证的专属封面缓存已清理。程序文件夹将在软件退出后自动删除。",
            L"卸载完成", MB_OK | MB_ICONINFORMATION);
        if (gSettingsWindow) DestroyWindow(gSettingsWindow);
        PostMessageW(gMain, WM_CLOSE, 0, 0);
    } else {
        for (const auto& held : heldCovers) {
            std::error_code restoreError;
            if (fs::exists(held.second, restoreError) && !restoreError)
                fs::rename(held.second, held.first, restoreError);
        }
        if (gSettingsWindow) EnableWindow(gSettingsWindow, TRUE);
        std::wstring msg = L"卸载未能完整完成，程序窗口仍保持打开。\r\n错误码：" + std::to_wstring(gLastExitCode);
        if (!gLastOutput.empty()) msg += L"\r\n\r\n" + gLastOutput;
        MessageBoxW(gSettingsWindow, msg.c_str(), L"卸载失败", MB_OK | MB_ICONERROR);
    }
}

static void ClearAppCache() {
    if (MessageBoxW(gSettingsWindow,
        L"确定清除 VideoCover 当前缓存目录中的全部封面缓存吗？\r\n\r\n只删除能够通过 JPG 内嵌来源路径和文件名校验的 VideoCover 封面。不会清理 Windows 全局缩略图数据库，也不会删除目录中的其他图片或文件。",
        L"确认清除缓存", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;

    const fs::path dir = vc_cache::CacheDirectory();
    bool scanFailed = false;
    const auto entries = FindManagedCacheEntries(dir, scanFailed);
    size_t removed = 0, notified = 0;
    bool failed = scanFailed;
    std::vector<fs::path> affectedVideos;
    for (const auto& entry : entries) {
        std::error_code removeError;
        if (fs::remove(entry.cover, removeError)) { ++removed; affectedVideos.push_back(entry.sourceVideo); }
        if (removeError) failed = true;
    }

    std::sort(affectedVideos.begin(), affectedVideos.end(), [](const fs::path& a, const fs::path& b) {
        return _wcsicmp(a.c_str(), b.c_str()) < 0;
    });
    affectedVideos.erase(std::unique(affectedVideos.begin(), affectedVideos.end(), [](const fs::path& a, const fs::path& b) {
        return _wcsicmp(a.c_str(), b.c_str()) == 0;
    }), affectedVideos.end());
    for (const auto& video : affectedVideos) {
        NotifyVideoThumbnailRemoved(video.wstring());
        ++notified;
    }

    std::wstring msg = L"已删除 " + std::to_wstring(removed) + L" 个通过校验的 VideoCover 单文件封面缓存。\r\n已定向通知资源管理器刷新 " + std::to_wstring(notified) + L" 个对应视频。\r\n没有内嵌来源信息或校验不通过的文件会保留，不会仅凭文件名删除。";
    if (failed) msg += L"\r\n\r\n部分文件无法读取或删除，请检查文件占用、目录权限后重试。";
    MessageBoxW(gSettingsWindow, msg.c_str(), L"清除缓存结果", MB_OK | (failed ? MB_ICONWARNING : MB_ICONINFORMATION));
    if (failed) {
        if (gMain) SetStatus(L"缓存清理未全部完成，请检查占用文件或权限后重试。");
        return;
    }
    if (gMain) SetStatus(L"VideoCover 自身缓存已清理；仅刷新了 JPG 内嵌来源路径对应的视频。");
    if (gSettingsWindow) DestroyWindow(gSettingsWindow);
}

LRESULT CALLBACK SettingsProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: {
        HFONT f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        auto add = [&](const wchar_t* cls, const wchar_t* txt, int x, int y, int width, int height, int id, DWORD style = WS_CHILD | WS_VISIBLE) {
            HWND c = CreateWindowW(cls, txt, style, x, y, width, height, h, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
            SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE); return c;
        };
        add(L"STATIC", L"当前封面缓存目录（首次启动时选择，之后自动记住）", 22, 18, 430, 22, 0);
        const std::wstring cachePathText = vc_cache::CacheDirectory().wstring();
        add(L"EDIT", cachePathText.c_str(), 22, 48, 436, 30, 0, WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL | ES_READONLY);
        add(L"STATIC", L"首次启动自动记住目录；需要更换位置时可迁移并保存原有封面。", 22, 88, 436, 22, 0);
        add(L"BUTTON", L"迁移并保存缓存…", 22, 122, 180, 36, ID_SETTINGS_MIGRATE);
        add(L"STATIC", L"先复制并校验封面；切换成功后清理旧目录中的专属缓存。", 22, 164, 436, 22, 0);
        add(L"BUTTON", L"清除全部缓存", 22, 198, 150, 36, ID_SETTINGS_CLEAR);
        add(L"STATIC", L"清理仅影响本软件缓存，并定向刷新对应视频。", 22, 240, 436, 22, 0);
        gScanButton = add(L"BUTTON", L"扫描文件夹并刷新视频封面", 22, 274, 260, 36, ID_SETTINGS_REFRESH_MISSING);
        add(L"STATIC", L"逐个检查所选文件夹内的视频，并强制刷新其资源管理器封面。", 22, 316, 436, 22, 0);
        gScanStatus = add(L"STATIC", L"", 22, 350, 436, 22, 0, WS_CHILD | WS_VISIBLE);
        gScanProgress = add(PROGRESS_CLASSW, L"", 22, 374, 436, 16, 207, WS_CHILD | PBS_MARQUEE);
        add(L"STATIC", L"卸载软件", 22, 404, 120, 22, 0);
        add(L"BUTTON", L"卸载 VideoCover…", 22, 430, 160, 34, ID_SETTINGS_UNINSTALL);
        return 0;
    }
    case WM_COMMAND:
        if (gScanRunning.load()) return 0;
        switch (LOWORD(w)) {
        case ID_SETTINGS_MIGRATE: MigrateAndSaveCache(); return 0;
        case ID_SETTINGS_CLEAR: ClearAppCache(); return 0;
        case ID_SETTINGS_REFRESH_MISSING: RefreshMissingCoverFolder(); return 0;
        case ID_SETTINGS_UNINSTALL: UninstallFromSettings(); return 0;
        }
        break;
    case WM_VC_SCAN_PROGRESS:
        if (gScanStatus) {
            std::wstring status = L"已检查 " + std::to_wstring((size_t)w) + L" 个视频，已刷新 " + std::to_wstring((size_t)l) + L" 个……";
            SetWindowTextW(gScanStatus, status.c_str());
        }
        return 0;
    case WM_VC_SCAN_DONE: {
        std::unique_ptr<ScanResult> result((ScanResult*)l);
        gScanRunning.store(false);
        if (gScanProgress) { SendMessageW(gScanProgress, PBM_SETMARQUEE, FALSE, 0); ShowWindow(gScanProgress, SW_HIDE); }
        SetScanUiLocked(false);
        if (gPreviewBtn) EnableWindow(gPreviewBtn, (!gFolderMode && !gVideo.empty()) ? TRUE : FALSE);
        if (gSaveBtn) EnableWindow(gSaveBtn, (gBitmap && gBitmap->GetLastStatus() == Ok) ? TRUE : FALSE);
        if (gBatchBtn) EnableWindow(gBatchBtn, gFolderMode ? TRUE : FALSE);
        if (gScanButton) EnableWindow(gScanButton, TRUE);
        if (gScanStatus) SetWindowTextW(gScanStatus, L"扫描完成。");
        std::wstring report = L"检查完成。\r\n\r\n扫描视频：" + std::to_wstring(result->scanned) +
            L" 个\r\n已触发封面刷新的视频：" + std::to_wstring(result->refreshed) +
            L" 个\r\n\r\n本操作不会删除 JPG，也不会清理 Windows 全局缩略图缓存。";
        if (result->failed) report += L"\r\n\r\n部分文件或子目录无法读取，已跳过无法访问的内容。";
        MessageBoxW(gSettingsWindow, report.c_str(), L"刷新缩略图完成", MB_OK | (result->failed ? MB_ICONWARNING : MB_ICONINFORMATION));
        if (gMain) SetStatus(L"已完成所选目录的扫描和定向缩略图刷新。");
        return 0;
    }
    case WM_CLOSE: if (gScanRunning.load()) return 0; DestroyWindow(h); return 0;
    case WM_DESTROY: gSettingsWindow = nullptr; gScanProgress = nullptr; gScanStatus = nullptr; gScanButton = nullptr; return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

void OpenSettingsWindow() {
    if (gSettingsWindow) { SetForegroundWindow(gSettingsWindow); return; }
    WNDCLASSW wc{}; wc.lpfnWndProc = SettingsProc; wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"VideoCoverSettingsWindow"; wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1); RegisterClassW(&wc);
    gSettingsWindow = CreateWindowExW(WS_EX_DLGMODALFRAME, wc.lpszClassName, L"VideoCover 设置", WS_CAPTION | WS_SYSMENU,
        CW_USEDEFAULT, CW_USEDEFAULT, 490, 500, gMain, nullptr, wc.hInstance, nullptr);
    if (!gSettingsWindow) return;
    RECT owner{}, dlg{}; GetWindowRect(gMain, &owner); GetWindowRect(gSettingsWindow, &dlg);
    int x = owner.left + ((owner.right - owner.left) - (dlg.right - dlg.left)) / 2;
    int y = owner.top + ((owner.bottom - owner.top) - (dlg.bottom - dlg.top)) / 2;
    SetWindowPos(gSettingsWindow, HWND_TOP, x, y, 0, 0, SWP_NOSIZE);
    EnableWindow(gMain, FALSE); ShowWindow(gSettingsWindow, SW_SHOW); UpdateWindow(gSettingsWindow);
    MSG msg{};
    while (IsWindow(gSettingsWindow) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(gSettingsWindow, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    EnableWindow(gMain, TRUE); SetForegroundWindow(gMain);
}

static int CALLBACK CacheFolderPickerCallback(HWND dialog, UINT message, LPARAM, LPARAM data) {
    if (message == BFFM_INITIALIZED && data) {
        SendMessageW(dialog, BFFM_SETSELECTIONW, TRUE, data);
    }
    return 0;
}

static bool EnsureFirstRunCacheLocation() {
    if (vc_cache::IsCacheLocationConfirmed()) return true;

    const bool hasPrevious = vc_cache::HasSavedCacheDirectory();
    const fs::path previousDir = vc_cache::CacheDirectory();
    fs::path initialFolder = previousDir;
    std::error_code initialError;
    while (!initialFolder.empty() && !fs::exists(initialFolder, initialError)) {
        initialError.clear();
        const fs::path parent = initialFolder.parent_path();
        if (parent == initialFolder) break;
        initialFolder = parent;
    }
    const std::wstring initialPath = initialFolder.empty() ? std::wstring() : initialFolder.wstring();

    for (;;) {
        BROWSEINFOW bi{};
        bi.lpszTitle = hasPrevious
            ? L"首次启动：请选择封面缓存文件夹。选择原目录可继续使用原有封面；选择新目录不会应用旧封面。"
            : L"首次启动：请选择 VideoCover 封面缓存文件夹。选择后软件会自动记住此位置。";
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_EDITBOX;
        bi.lpfn = CacheFolderPickerCallback;
        bi.lParam = reinterpret_cast<LPARAM>(initialPath.c_str());
        LPITEMIDLIST id = SHBrowseForFolderW(&bi);
        if (!id) {
            const int retry = MessageBoxW(nullptr,
                L"尚未设置封面缓存位置。是否重新选择？\r\n选择“否”将退出软件。",
                L"VideoCover - 缓存位置未设置", MB_YESNO | MB_ICONWARNING);
            if (retry == IDYES) continue;
            return false;
        }

        wchar_t path[32768]{};
        const bool gotPath = SHGetPathFromIDListW(id, path) != FALSE;
        CoTaskMemFree(id);
        if (!gotPath || !path[0]) {
            MessageBoxW(nullptr, L"无法读取所选文件夹，请重新选择。", L"VideoCover", MB_OK | MB_ICONWARNING);
            continue;
        }

        std::error_code ec;
        fs::path selectedDir(path);
        fs::create_directories(selectedDir, ec);
        if (ec || !fs::is_directory(selectedDir, ec) || ec) {
            MessageBoxW(nullptr, L"无法创建或访问所选文件夹，请检查路径和权限后重新选择。", L"VideoCover", MB_OK | MB_ICONERROR);
            continue;
        }

        if (!vc_cache::SetCacheDirectory(selectedDir) || !vc_cache::SetCacheLocationConfirmed()) {
            // Restore the previously saved path if writing the confirmation flag failed.
            if (hasPrevious) vc_cache::SetCacheDirectory(previousDir);
            MessageBoxW(nullptr, L"记录缓存位置失败，请重新选择。", L"VideoCover", MB_OK | MB_ICONERROR);
            continue;
        }

        // When a different directory is selected, only the old JPG metadata is
        // consulted to invalidate those specific Explorer items. The old image
        // data is not loaded, copied, or used by the new cache location.
        if (hasPrevious && !SameDirectoryPath(previousDir, selectedDir)) {
            const bool refreshed = RefreshOldCacheAfterSwitch(previousDir, selectedDir);
            if (!refreshed) {
                MessageBoxW(nullptr,
                    L"已切换到新缓存目录，旧目录中的封面不会再被读取或应用。\r\n部分旧视频的资源管理器缩略图未能自动刷新；如仍显示旧图，请在资源管理器中手动刷新对应文件夹。",
                    L"缓存位置已切换", MB_OK | MB_ICONINFORMATION);
            }
        }
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
        return true;
    }
}

void ChooseVideo(){ wchar_t f[MAX_PATH]{}; OPENFILENAMEW ofn{sizeof(ofn)}; ofn.hwndOwner=gMain; ofn.lpstrFilter=L"视频文件\0*.mp4;*.mkv;*.avi;*.mov;*.wmv;*.flv;*.webm;*.m4v;*.ts;*.m2ts;*.mpeg;*.mpg;*.3gp;*.mts;*.vob;*.ogv;*.asf\0所有文件\0*.*\0"; ofn.lpstrFile=f; ofn.nMaxFile=MAX_PATH; ofn.Flags=OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST; if(GetOpenFileNameW(&ofn)){ gVideo=f; gFolder.clear(); gFolderMode=false; ClearPreview(); ShowWindow(gBatchBtn,SW_HIDE); ShowWindow(gProgress,SW_HIDE); SetWindowTextW(gPath,gVideo.c_str()); SetWindowTextW(gInfo,VideoInfo(gVideo).c_str()); EnableWindow(gPreviewBtn,TRUE); SetStatus(L"已选择单个视频。设置截取时间后即可生成预览"); } }
void ChooseFolder(){ BROWSEINFOW bi{}; bi.hwndOwner=gMain; bi.lpszTitle=L"选择视频文件夹"; LPITEMIDLIST id=SHBrowseForFolderW(&bi); if(!id)return; wchar_t path[MAX_PATH]{}; if(SHGetPathFromIDListW(id,path)){ gFolder=path; gVideo.clear(); gFolderMode=true; ClearPreview(); EnableWindow(gPreviewBtn,FALSE); ShowWindow(gBatchBtn,SW_SHOW); ShowWindow(gProgress,SW_SHOW); SetWindowTextW(gPath,gFolder.c_str()); size_t count=0; long double total=0; std::error_code ec; for(fs::recursive_directory_iterator it(gFolder,fs::directory_options::skip_permission_denied,ec),end;it!=end;it.increment(ec)){ if(ec){ec.clear();continue;} if(it->is_regular_file(ec)&&IsVideo(it->path())){++count; total+=it->file_size(ec);ec.clear();} } wchar_t info[512]; swprintf_s(info,L"文件夹：%s\r\n视频文件数量：%zu 个\r\n视频总大小：%.2f GB\r\n\r\n统计范围：包含所有子文件夹\r\n\r\n截取时间：使用左侧时间框，统一应用于所选文件夹及全部子文件夹",gFolder.c_str(),count,(double)(total/1024/1024/1024)); SetWindowTextW(gInfo,info); SetStatus(L"文件夹扫描完成。文件夹模式：可批量生成封面，子文件夹可通过重新选择该文件夹单独处理"); } CoTaskMemFree(id); }
LRESULT CALLBACK WndProc(HWND h,UINT m,WPARAM w,LPARAM l){
 if(m==WM_CREATE){ gMain=h; HFONT font=(HFONT)GetStockObject(DEFAULT_GUI_FONT); auto ctl=[&](HWND c){SendMessageW(c,WM_SETFONT,(WPARAM)font,TRUE);};
    AddControl(L"STATIC",L"VideoCover",28,16,220,34,0); AddControl(L"STATIC",L"视频封面工具  ·  绿色便携版",150,21,300,26,0);
    AddControl(L"STATIC",L"选择内容",28,72,180,24,0); AddControl(L"BUTTON",L"选择单个视频…",28,104,160,38,101); AddControl(L"BUTTON",L"选择文件夹…",198,104,150,38,102);
    gPath=CreateWindowW(L"EDIT",L"尚未选择文件",WS_CHILD|WS_VISIBLE|ES_AUTOHSCROLL|ES_READONLY|WS_BORDER,28,154,720,30,h,(HMENU)103,nullptr,nullptr); ctl(gPath);
    AddControl(L"STATIC",L"截取时间（秒）",28,207,160,24,0); AddControl(L"STATIC",L"支持小数，例如 1.250",28,231,220,20,0);
    gTime=CreateWindowW(L"EDIT",L"5.000",WS_CHILD|WS_VISIBLE|WS_BORDER|ES_AUTOHSCROLL,28,257,150,36,h,(HMENU)104,nullptr,nullptr); ctl(gTime);
    gPreviewBtn=CreateWindowW(L"BUTTON",L"生成预览",WS_CHILD|WS_VISIBLE|WS_TABSTOP,194,257,140,36,h,(HMENU)105,nullptr,nullptr); ctl(gPreviewBtn);
    AddControl(L"STATIC",L"视频信息",28,322,200,24,0); gInfo=CreateWindowW(L"EDIT",L"选择单个视频后显示文件大小、时长、分辨率、帧率、格式和编码。\r\n\r\n选择文件夹后显示视频数量及总大小。",WS_CHILD|WS_VISIBLE|WS_BORDER|ES_MULTILINE|ES_READONLY|WS_VSCROLL,28,352,430,245,h,(HMENU)107,nullptr,nullptr); ctl(gInfo);
    gBatchBtn=CreateWindowW(L"BUTTON",L"批量生成封面",WS_CHILD|WS_VISIBLE|WS_TABSTOP,28,610,190,36,h,(HMENU)112,nullptr,nullptr); ctl(gBatchBtn); ShowWindow(gBatchBtn,SW_HIDE);
    gProgress=CreateWindowW(PROGRESS_CLASSW,L"",WS_CHILD|WS_VISIBLE,230,619,228,18,h,(HMENU)113,nullptr,nullptr); SendMessageW(gProgress,PBM_SETRANGE32,0,100); SendMessageW(gProgress,PBM_SETPOS,0,0); ShowWindow(gProgress,SW_HIDE);
    AddControl(L"STATIC",L"封面预览",500,72,200,24,0); gPreview=CreateWindowW(L"STATIC",L"",WS_CHILD|WS_VISIBLE|WS_BORDER,500,104,570,493,h,(HMENU)108,nullptr,nullptr); SetWindowLongPtrW(gPreview,GWLP_WNDPROC,(LONG_PTR)PreviewProc);
    gSaveBtn=CreateWindowW(L"BUTTON",L"保存封面",WS_CHILD|WS_VISIBLE|WS_TABSTOP,930,615,140,42,h,(HMENU)106,nullptr,nullptr); ctl(gSaveBtn); EnableWindow(gSaveBtn,FALSE);
    AddControl(L"BUTTON",L"⚙ 设置",28,660,82,34,114,WS_CHILD|WS_VISIBLE|WS_TABSTOP); gStatus=CreateWindowW(L"STATIC",L"就绪  ·  请选择单个视频或文件夹",WS_CHILD|WS_VISIBLE,124,665,720,30,h,(HMENU)109,nullptr,nullptr); ctl(gStatus); gCopyBtn=CreateWindowW(L"BUTTON",L"复制错误",WS_CHILD|WS_VISIBLE|WS_TABSTOP,865,660,100,34,h,(HMENU)110,nullptr,nullptr); ctl(gCopyBtn); HideCopyError(); EnableWindow(gPreviewBtn,FALSE); return 0; }
 if(m==WM_CTLCOLORSTATIC){ HWND child=(HWND)l; RECT cr{}; GetWindowRect(child,&cr); MapWindowPoints(nullptr,h,(POINT*)&cr,2); if(cr.top<58){ SetTextColor((HDC)w,RGB(255,255,255)); SetBkMode((HDC)w,TRANSPARENT); return (LRESULT)GetStockObject(NULL_BRUSH); } }
 if(m==WM_PAINT){ PAINTSTRUCT ps; HDC dc=BeginPaint(h,&ps); RECT r; GetClientRect(h,&r); HBRUSH bg=CreateSolidBrush(RGB(243,246,250)); FillRect(dc,&r,bg); DeleteObject(bg); Graphics gr(dc); gr.SetSmoothingMode(SmoothingModeAntiAlias); SolidBrush white(Color(255,255,255,255)),navy(Color(255,28,43,65)); gr.FillRectangle(&navy,0,0,r.right,58); gr.FillRectangle(&white,16,62,466,555); gr.FillRectangle(&white,488,62,598,555); EndPaint(h,&ps); return 0; }
 if(m==WM_COMMAND){ if(gScanRunning.load()) return 0; switch(LOWORD(w)){case 101:ChooseVideo();break;case 102:ChooseFolder();break;case 105:RefreshPreview();break;case 110:CopyErrorToClipboard();break;case 112:BatchGenerate();break;case 114:OpenSettingsWindow();break;case 106: if(gFolderMode||gVideo.empty()){SetStatus(L"请先选择单个视频");break;} if(gPreviewFile.empty()||!fs::exists(gPreviewFile)){RefreshPreview();} if(!gPreviewFile.empty()&&fs::exists(gPreviewFile)){ try { fs::path dest=vc_cache::CoverPathForVideo(fs::path(gVideo)); if(dest.empty()) { SetStatus(L"保存失败：无法确定本机封面缓存目录"); break; } std::error_code ec; fs::create_directories(dest.parent_path(),ec); if(ec) { SetStatus(L"保存失败：无法创建封面缓存目录"); break; } fs::path temp=dest.parent_path()/(dest.stem().wstring()+L"_new_"+std::to_wstring(GetCurrentProcessId())+L".jpg"); fs::remove(temp,ec); if(!SaveCompressedJpeg(gPreviewFile,temp.wstring())) { fs::remove(temp,ec); SetStatus(L"保存失败：封面图片压缩失败"); break; } if(!vc_cache::RecordSourceVideo(temp, fs::path(gVideo))) { fs::remove(temp,ec); SetStatus(L"保存失败：无法将来源信息写入 JPG 元数据，原封面未更改"); break; } if(!MoveFileExW(temp.c_str(),dest.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) { DWORD e=GetLastError(); fs::remove(temp,ec); SetStatus(L"保存失败，Windows 错误码："+std::to_wstring(e)); break; } NotifyVideoThumbnailChanged(gVideo); SetStatus(L"自定义封面已保存到本机缓存（最长边 320 像素，JPEG 质量 60），原视频未修改"); } catch(...) { SetStatus(L"保存失败：缓存写入出现异常"); } } break;} return 0; }
 if(m==WM_DESTROY){gBitmap.reset();PostQuitMessage(0);return 0;} return DefWindowProcW(h,m,w,l);
}
int WINAPI wWinMain(HINSTANCE inst,HINSTANCE, PWSTR,int show){ GdiplusStartupInput gi; GdiplusStartup(&gGdiToken,&gi,nullptr); if (!EnsureFirstRunCacheLocation()) { GdiplusShutdown(gGdiToken); return 0; } EnsureShellExtensionRegistered(); if(!fs::exists(FindTool(L"ffmpeg.exe")) || !fs::exists(FindTool(L"ffprobe.exe"))) MessageBoxW(nullptr,L"没有找到 FFmpeg 或 FFprobe。\n请确认软件目录下 tools 文件夹中包含 ffmpeg.exe 和 ffprobe.exe。",L"VideoCover - 缺少视频工具",MB_OK|MB_ICONWARNING); INITCOMMONCONTROLSEX ic{sizeof(ic),ICC_STANDARD_CLASSES|ICC_PROGRESS_CLASS}; InitCommonControlsEx(&ic); WNDCLASSW wc{}; wc.lpfnWndProc=WndProc; wc.hInstance=inst; wc.lpszClassName=L"VideoCoverWindow"; wc.hCursor=LoadCursor(nullptr,IDC_ARROW); wc.hbrBackground=(HBRUSH)(COLOR_BTNFACE+1); RegisterClassW(&wc); HWND h=CreateWindowW(wc.lpszClassName,L"VideoCover - 视频封面工具",WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX,100,100,1110,780,nullptr,nullptr,inst,nullptr); ShowWindow(h,show); MSG msg; while(GetMessageW(&msg,nullptr,0,0)>0){TranslateMessage(&msg);DispatchMessageW(&msg);} GdiplusShutdown(gGdiToken); return 0; }
