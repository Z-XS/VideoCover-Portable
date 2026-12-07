#include <windows.h>
#include <shlobj.h>
#include <thumbcache.h>
#include <propsys.h>
#include <shlwapi.h>
#include <gdiplus.h>
#include <string>
#include <algorithm>
#include <new>
#include <cwchar>
#include <filesystem>
#include "../cover_cache.h"

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "ole32.lib")

using namespace Gdiplus;
namespace fs = std::filesystem;

// Per-user thumbnail provider. Reads a compressed JPEG from %LOCALAPPDATA%\VideoCover\Cache.
static const CLSID CLSID_VideoCoverThumbnail =
{ 0x7d9f7e21, 0x6d4a, 0x4e89, { 0x9a, 0x5b, 0x31, 0x7c, 0x82, 0x4e, 0x11, 0xa6 } };
static const wchar_t* kClsidText = L"{7D9F7E21-6D4A-4E89-9A5B-317C824E11A6}";
static const wchar_t* kThumbnailHandler = L"{E357FCCD-A995-4576-B01F-234630154E96}";
static const wchar_t* kBackupRoot = L"Software\\VideoCover\\OriginalHandlers";
static const wchar_t* kOriginalMapRoot = L"Software\\VideoCover\\OriginalHandlerMap";
static const wchar_t* kSkippedRoot = L"Software\\VideoCover\\SkippedExtensions";

// Original thumbnail-handler CLSIDs are captured per extension at registration,
// so the fallback uses the handler already configured on the current computer.
static HRESULT SetRegDword(HKEY, const std::wstring&, const wchar_t*, DWORD);
static HRESULT SetRegString(HKEY, const std::wstring&, const wchar_t*, const std::wstring&);
static void DeleteTree(HKEY, const std::wstring&);
static void LogMessage(const wchar_t* message) noexcept;

static HRESULT GetOriginalHandlerClsid(const std::wstring& path, CLSID& original) {
    const std::wstring ext = fs::path(path).extension().wstring();
    if (ext.empty()) return E_INVALIDARG;
    const std::wstring key = std::wstring(kOriginalMapRoot) + L"\\" + ext;
    wchar_t value[128]{};
    DWORD bytes = sizeof(value), type = 0;
    LONG q = RegGetValueW(HKEY_CURRENT_USER, key.c_str(), nullptr, RRF_RT_REG_SZ,
                          &type, value, &bytes);
    if (q != ERROR_SUCCESS || !value[0]) return REGDB_E_CLASSNOTREG;
    HRESULT hr = CLSIDFromString(value, &original);
    if (FAILED(hr)) return hr;
    if (IsEqualCLSID(original, CLSID_VideoCoverThumbnail)) return REGDB_E_CLASSNOTREG;
    return S_OK;
}

static HRESULT GetOriginalThumbnail(const std::wstring& path, UINT cx, HBITMAP* bitmap, WTS_ALPHATYPE* alpha) {
    CLSID original{};
    HRESULT hr = GetOriginalHandlerClsid(path, original);
    if (FAILED(hr)) { LogMessage(L"No saved original thumbnail handler for this extension"); return hr; }
    wchar_t originalText[64]{};
    StringFromGUID2(original, originalText, static_cast<int>(_countof(originalText)));
    LogMessage((std::wstring(L"Delegating to original thumbnail handler: ") + originalText).c_str());

    IThumbnailProvider* provider = nullptr;
    hr = CoCreateInstance(original, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&provider));
    if (FAILED(hr) || !provider) return FAILED(hr) ? hr : E_NOINTERFACE;

    bool initialized = false;
    HRESULT initResult = E_NOINTERFACE;
    IInitializeWithFile* initFile = nullptr;
    if (SUCCEEDED(provider->QueryInterface(IID_PPV_ARGS(&initFile))) && initFile) {
        initResult = initFile->Initialize(path.c_str(), STGM_READ);
        initialized = SUCCEEDED(initResult);
        initFile->Release();
    }
    if (!initialized) {
        IInitializeWithItem* initItem = nullptr;
        if (SUCCEEDED(provider->QueryInterface(IID_PPV_ARGS(&initItem))) && initItem) {
            IShellItem* item = nullptr;
            HRESULT itemHr = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
            if (SUCCEEDED(itemHr) && item) {
                initResult = initItem->Initialize(item, STGM_READ);
                initialized = SUCCEEDED(initResult);
                item->Release();
            } else {
                initResult = itemHr;
            }
            initItem->Release();
        }
    }
    if (!initialized) {
        IInitializeWithStream* initStream = nullptr;
        if (SUCCEEDED(provider->QueryInterface(IID_PPV_ARGS(&initStream))) && initStream) {
            IStream* stream = nullptr;
            HRESULT streamHr = SHCreateStreamOnFileEx(path.c_str(), STGM_READ | STGM_SHARE_DENY_NONE,
                                                       FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &stream);
            if (SUCCEEDED(streamHr) && stream) {
                initResult = initStream->Initialize(stream, STGM_READ);
                initialized = SUCCEEDED(initResult);
                stream->Release();
            } else {
                initResult = streamHr;
            }
            initStream->Release();
        }
    }
    hr = initialized ? provider->GetThumbnail(cx, bitmap, alpha) : initResult;
    provider->Release();
    if (FAILED(hr)) LogMessage((std::wstring(L"Original thumbnail handler failed: HRESULT ") +
                                std::to_wstring(static_cast<unsigned long>(hr))).c_str());
    return hr;
}

static std::wstring ExtRegistryKey(const wchar_t* ext) {
    return L"Software\\Classes\\" + std::wstring(ext) + L"\\ShellEx\\" + kThumbnailHandler;
}

static bool ReadRegistryString(HKEY root, const std::wstring& key, std::wstring& value,
                               const wchar_t* valueName = nullptr) {
    wchar_t buffer[256]{}; DWORD bytes = sizeof(buffer), type = 0;
    LONG q = RegGetValueW(root, key.c_str(), valueName, RRF_RT_REG_SZ, &type, buffer, &bytes);
    if (q != ERROR_SUCCESS || !buffer[0]) return false;
    value.assign(buffer);
    return true;
}

static bool IsUsableOriginalClsid(const std::wstring& text) {
    CLSID parsed{};
    return !text.empty() && _wcsicmp(text.c_str(), kClsidText) != 0 &&
           SUCCEEDED(CLSIDFromString(text.c_str(), &parsed)) &&
           !IsEqualCLSID(parsed, CLSID_VideoCoverThumbnail);
}

static bool BackupExistingUserMapping(const wchar_t* ext) {
    const std::wstring key = ExtRegistryKey(ext);
    wchar_t value[256]{}; DWORD bytes = sizeof(value), type = 0;
    LONG q = RegGetValueW(HKEY_CURRENT_USER, key.c_str(), nullptr, RRF_RT_REG_SZ, &type, value, &bytes);
    const std::wstring backup = std::wstring(kBackupRoot) + L"\\" + ext;
    DWORD marker = 0, markerBytes = sizeof(marker), markerType = 0;
    LONG markerQuery = RegGetValueW(HKEY_CURRENT_USER, backup.c_str(), L"HadValue", RRF_RT_REG_DWORD,
                                    &markerType, &marker, &markerBytes);
    if (markerQuery == ERROR_SUCCESS) {
        if (marker == 0) return true;
        if (marker == 1) {
            std::wstring previous;
            return ReadRegistryString(HKEY_CURRENT_USER, backup, previous, L"PreviousValue") &&
                   IsUsableOriginalClsid(previous);
        }
        return false;
    }
    if (markerQuery != ERROR_FILE_NOT_FOUND && markerQuery != ERROR_PATH_NOT_FOUND) return false;

    if (q == ERROR_SUCCESS && _wcsicmp(value, kClsidText) != 0) {
        std::wstring previous(value);
        if (!IsUsableOriginalClsid(previous)) return false;
        if (FAILED(SetRegString(HKEY_CURRENT_USER, backup, L"PreviousValue", previous))) return false;
        return SUCCEEDED(SetRegDword(HKEY_CURRENT_USER, backup, L"HadValue", 1));
    }
    if (q != ERROR_SUCCESS && q != ERROR_FILE_NOT_FOUND && q != ERROR_PATH_NOT_FOUND) return false;
    // A missing HKCU mapping means the original handler is inherited from HKLM/HKCR.
    return SUCCEEDED(SetRegDword(HKEY_CURRENT_USER, backup, L"HadValue", 0));
}

// Capture the handler that was active before VideoCover overrides this extension.
// A backed-up explicit per-user mapping has priority and must be read by its
// actual value name (PreviousValue), never by the registry default value.
static bool CaptureOriginalHandler(const wchar_t* ext) {
    const std::wstring mapKey = std::wstring(kOriginalMapRoot) + L"\\" + ext;
    std::wstring existing;
    if (ReadRegistryString(HKEY_CURRENT_USER, mapKey, existing) && IsUsableOriginalClsid(existing)) {
        DeleteTree(HKEY_CURRENT_USER, std::wstring(kSkippedRoot) + L"\\" + ext);
        return true;
    }
    DeleteTree(HKEY_CURRENT_USER, mapKey);

    std::wstring original;
    const std::wstring backupKey = std::wstring(kBackupRoot) + L"\\" + ext;
    DWORD had = 0, bytes = sizeof(had), type = 0;
    LONG marker = RegGetValueW(HKEY_CURRENT_USER, backupKey.c_str(), L"HadValue",
                               RRF_RT_REG_DWORD, &type, &had, &bytes);
    if (marker == ERROR_SUCCESS) {
        if (had == 1) {
            if (!ReadRegistryString(HKEY_CURRENT_USER, backupKey, original, L"PreviousValue") ||
                !IsUsableOriginalClsid(original)) {
                LogMessage((std::wstring(L"Invalid PreviousValue backup for ") + ext + L"; extension left untouched").c_str());
                SetRegDword(HKEY_CURRENT_USER, std::wstring(kSkippedRoot) + L"\\" + ext, nullptr, 1);
                return false;
            }
        } else if (had == 0) {
            const std::wstring machineKey = L"Software\\Classes\\" + std::wstring(ext) + L"\\ShellEx\\" + kThumbnailHandler;
            ReadRegistryString(HKEY_LOCAL_MACHINE, machineKey, original);
            if (original.empty() || _wcsicmp(original.c_str(), kClsidText) == 0) {
                const std::wstring mergedKey = std::wstring(ext) + L"\\ShellEx\\" + kThumbnailHandler;
                original.clear();
                ReadRegistryString(HKEY_CLASSES_ROOT, mergedKey, original);
            }
        } else {
            return false;
        }
    } else if (marker == ERROR_FILE_NOT_FOUND || marker == ERROR_PATH_NOT_FOUND) {
        const std::wstring mergedKey = std::wstring(ext) + L"\\ShellEx\\" + kThumbnailHandler;
        ReadRegistryString(HKEY_CLASSES_ROOT, mergedKey, original);
        if (_wcsicmp(original.c_str(), kClsidText) == 0) {
            const std::wstring machineKey = L"Software\\Classes\\" + std::wstring(ext) + L"\\ShellEx\\" + kThumbnailHandler;
            original.clear();
            ReadRegistryString(HKEY_LOCAL_MACHINE, machineKey, original);
        }
    } else {
        return false;
    }

    if (IsUsableOriginalClsid(original)) {
        HRESULT saveHr = SetRegString(HKEY_CURRENT_USER, mapKey, nullptr, original);
        if (SUCCEEDED(saveHr)) {
            DeleteTree(HKEY_CURRENT_USER, std::wstring(kSkippedRoot) + L"\\" + ext);
            LogMessage((std::wstring(L"Saved original handler for ") + ext + L": " + original).c_str());
            return true;
        }
    }
    LogMessage((std::wstring(L"No usable original thumbnail handler for ") + ext + L"; leaving Windows mapping untouched").c_str());
    SetRegDword(HKEY_CURRENT_USER, std::wstring(kSkippedRoot) + L"\\" + ext, nullptr, 1);
    return false;
}

static bool RestoreUserMapping(const wchar_t* ext) {
    const std::wstring backup = std::wstring(kBackupRoot) + L"\\" + ext;
    DWORD had = 0, bytes = sizeof(had), type = 0;
    LONG q = RegGetValueW(HKEY_CURRENT_USER, backup.c_str(), L"HadValue", RRF_RT_REG_DWORD, &type, &had, &bytes);
    const std::wstring key = ExtRegistryKey(ext);
    std::wstring current;
    const bool hasCurrent = ReadRegistryString(HKEY_CURRENT_USER, key, current);

    // If another program or the user changed this mapping after VideoCover,
    // leave that newer value alone. Only remove/restore our own CLSID.
    if (hasCurrent && _wcsicmp(current.c_str(), kClsidText) != 0) {
        DeleteTree(HKEY_CURRENT_USER, backup);
        return true;
    }
    if (q != ERROR_SUCCESS && q != ERROR_FILE_NOT_FOUND && q != ERROR_PATH_NOT_FOUND) return false;

    if (q == ERROR_SUCCESS && had == 1) {
        std::wstring previous;
        if (!ReadRegistryString(HKEY_CURRENT_USER, backup, previous, L"PreviousValue") ||
            !IsUsableOriginalClsid(previous)) {
            LogMessage((std::wstring(L"Cannot restore missing/invalid PreviousValue for ") + ext + L"; keeping current registration for safety").c_str());
            return false;
        }
        if (FAILED(SetRegString(HKEY_CURRENT_USER, key, nullptr, previous))) return false;
    } else if ((q == ERROR_SUCCESS && had == 0) || q == ERROR_FILE_NOT_FOUND || q == ERROR_PATH_NOT_FOUND) {
        if (hasCurrent) DeleteTree(HKEY_CURRENT_USER, key);
    } else {
        return false;
    }
    DeleteTree(HKEY_CURRENT_USER, backup);
    return true;
}

static HMODULE gModule = nullptr;
static volatile LONG gObjects = 0;
static volatile LONG gServerLocks = 0;

static void LogMessage(const wchar_t* message) noexcept {
    wchar_t temp[MAX_PATH] = {};
    DWORD n = GetTempPathW(MAX_PATH, temp);
    if (!n || n >= MAX_PATH) return;
    std::wstring path = temp;
    path += L"VideoCoverShell.log";
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME st{}; GetLocalTime(&st);
    wchar_t line[1200] = {};
    int len = swprintf_s(line, L"%04u-%02u-%02u %02u:%02u:%02u  %s\r\n",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, message ? message : L"(null)");
    if (len > 0) { DWORD written = 0; WriteFile(file, line, static_cast<DWORD>(len * sizeof(wchar_t)), &written, nullptr); }
    CloseHandle(file);
}

static std::wstring ModulePath() {
    std::wstring p(32768, L'\0');
    DWORD n = GetModuleFileNameW(gModule, p.data(), static_cast<DWORD>(p.size()));
    if (!n || n >= p.size()) return L"";
    p.resize(n);
    return p;
}

static HRESULT SetRegDword(HKEY root, const std::wstring& subkey, const wchar_t* name, DWORD value) {
    HKEY key = nullptr;
    LONG e = RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr);
    if (e != ERROR_SUCCESS) return HRESULT_FROM_WIN32(e);
    e = RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
    return e == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(e);
}

static HRESULT SetRegString(HKEY root, const std::wstring& subkey, const wchar_t* name, const std::wstring& value) {
    HKEY key = nullptr;
    LONG e = RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr);
    if (e != ERROR_SUCCESS) return HRESULT_FROM_WIN32(e);
    e = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return e == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(e);
}

static void DeleteTree(HKEY root, const std::wstring& subkey) { RegDeleteTreeW(root, subkey.c_str()); }

static std::wstring GuidText(REFIID iid) {
    wchar_t value[64] = {};
    if (!StringFromGUID2(iid, value, static_cast<int>(_countof(value)))) return L"(GUID unavailable)";
    return value;
}

class ThumbnailProvider final : public IThumbnailProvider, public IInitializeWithFile, public IInitializeWithItem {
public:
    ThumbnailProvider() : refs_(1) { InterlockedIncrement(&gObjects); LogMessage(L"ThumbnailProvider created"); }
    ~ThumbnailProvider() { InterlockedDecrement(&gObjects); LogMessage(L"ThumbnailProvider destroyed"); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        LogMessage((std::wstring(L"ThumbnailProvider QueryInterface: ") + GuidText(riid)).c_str());
        if (riid == IID_IUnknown || riid == IID_IThumbnailProvider)
            *ppv = static_cast<IThumbnailProvider*>(this);
        else if (riid == IID_IInitializeWithFile)
            *ppv = static_cast<IInitializeWithFile*>(this);
        else if (riid == IID_IInitializeWithItem)
            *ppv = static_cast<IInitializeWithItem*>(this);
        else {
            LogMessage(L"ThumbnailProvider QueryInterface: E_NOINTERFACE");
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs_)); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = static_cast<ULONG>(InterlockedDecrement(&refs_));
        if (!n) delete this;
        return n;
    }

    HRESULT STDMETHODCALLTYPE Initialize(LPCWSTR path, DWORD) override {
        if (!path || !*path) return E_INVALIDARG;
        try { videoPath_ = path; }
        catch (...) { return E_OUTOFMEMORY; }
        LogMessage((std::wstring(L"InitializeWithFile: ") + videoPath_).c_str());
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Initialize(IShellItem* item, DWORD) override {
        if (!item) return E_INVALIDARG;
        PWSTR path = nullptr;
        HRESULT hr = item->GetDisplayName(SIGDN_FILESYSPATH, &path);
        if (FAILED(hr) || !path) { LogMessage(L"InitializeWithItem: no filesystem path"); return FAILED(hr) ? hr : E_FAIL; }
        try { videoPath_ = path; }
        catch (...) { CoTaskMemFree(path); return E_OUTOFMEMORY; }
        CoTaskMemFree(path);
        LogMessage((std::wstring(L"InitializeWithItem: ") + videoPath_).c_str());
        return S_OK;
    }

    // Intentionally do not implement IInitializeWithStream.
    // The cache image is stored outside the video folder, so we need the full
    // filesystem path supplied by IInitializeWithItem / IInitializeWithFile.

    HRESULT STDMETHODCALLTYPE GetThumbnail(UINT cx, HBITMAP* phbmp, WTS_ALPHATYPE* alpha) override {
        LogMessage(L"GetThumbnail called");
        if (!phbmp || !alpha) return E_POINTER;
        *phbmp = nullptr;
        *alpha = WTSAT_RGB;
        if (videoPath_.empty()) { LogMessage(L"GetThumbnail: not initialized"); return E_FAIL; }
        try {
            fs::path video(videoPath_);
            fs::path cover = vc_cache::CoverPathForVideo(video);
            if (cover.empty() || !fs::exists(cover)) { LogMessage(L"Cached cover missing; delegating to original thumbnail handler"); return GetOriginalThumbnail(videoPath_, cx, phbmp, alpha); }
            // Only accept cache files carrying this revision's embedded identity.
            // Earlier sidecar-based test caches are intentionally not migrated.
            if (!vc_cache::IsManagedCoverFile(cover)) {
                LogMessage(L"Cached JPEG has no valid embedded source identity; delegating to original thumbnail handler");
                return GetOriginalThumbnail(videoPath_, cx, phbmp, alpha);
            }

            ULONG_PTR token = 0;
            GdiplusStartupInput startupInput;
            if (GdiplusStartup(&token, &startupInput, nullptr) != Ok) { LogMessage(L"GDI+ startup failed; delegating to original handler"); return GetOriginalThumbnail(videoPath_, cx, phbmp, alpha); }
            struct GdiPlusScope { ULONG_PTR token; ~GdiPlusScope() { if (token) GdiplusShutdown(token); } } gdiScope{ token };
            Bitmap source(cover.c_str(), FALSE);
            if (source.GetLastStatus() != Ok) { LogMessage(L"Cover image could not be decoded; delegating to original handler"); return GetOriginalThumbnail(videoPath_, cx, phbmp, alpha); }
            UINT w = source.GetWidth(), h = source.GetHeight();
            if (!w || !h) { LogMessage(L"Cover dimensions invalid; delegating to original handler"); return GetOriginalThumbnail(videoPath_, cx, phbmp, alpha); }
            double scale = (std::min)(1.0, static_cast<double>(cx) / (std::max)(w, h));
            UINT nw = (std::max)(1u, static_cast<UINT>(w * scale));
            UINT nh = (std::max)(1u, static_cast<UINT>(h * scale));
            Bitmap resized(nw, nh, PixelFormat32bppARGB);
            Graphics graphics(&resized);
            graphics.SetInterpolationMode(InterpolationModeHighQualityBicubic);
            graphics.DrawImage(&source, 0, 0, nw, nh);
            if (resized.GetLastStatus() != Ok) { LogMessage(L"Thumbnail resize failed; delegating to original handler"); return GetOriginalThumbnail(videoPath_, cx, phbmp, alpha); }
            HBITMAP hbmp = nullptr;
            if (resized.GetHBITMAP(Color(255, 255, 255), &hbmp) != Ok || !hbmp) { LogMessage(L"HBITMAP creation failed; delegating to original handler"); return GetOriginalThumbnail(videoPath_, cx, phbmp, alpha); }
            *phbmp = hbmp;
            *alpha = WTSAT_RGB;
            LogMessage((std::wstring(L"Cached thumbnail returned: ") + cover.wstring()).c_str());
            return S_OK;
        } catch (const std::exception&) {
            LogMessage(L"GetThumbnail: filesystem or standard exception; delegating to original handler");
            return GetOriginalThumbnail(videoPath_, cx, phbmp, alpha);
        } catch (...) {
            LogMessage(L"GetThumbnail: unknown exception; delegating to original handler");
            return GetOriginalThumbnail(videoPath_, cx, phbmp, alpha);
        }
    }
private:
    volatile LONG refs_;
    std::wstring videoPath_;
};

class ClassFactory final : public IClassFactory {
public:
    ClassFactory() : refs_(1) { InterlockedIncrement(&gObjects); }
    ~ClassFactory() { InterlockedDecrement(&gObjects); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) *ppv = static_cast<IClassFactory*>(this);
        else return E_NOINTERFACE;
        AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs_)); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = static_cast<ULONG>(InterlockedDecrement(&refs_)); if (!n) delete this; return n;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        LogMessage((std::wstring(L"ClassFactory CreateInstance requested IID: ") + GuidText(riid)).c_str());
        auto* obj = new (std::nothrow) ThumbnailProvider();
        if (!obj) return E_OUTOFMEMORY;
        HRESULT hr = obj->QueryInterface(riid, ppv);
        LogMessage((std::wstring(L"ClassFactory CreateInstance QueryInterface HRESULT: ") + std::to_wstring(static_cast<unsigned long>(hr))).c_str());
        obj->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock) InterlockedIncrement(&gServerLocks); else InterlockedDecrement(&gServerLocks);
        return S_OK;
    }
private: volatile LONG refs_;
};

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID* ppv) {
    if (clsid != CLSID_VideoCoverThumbnail) return CLASS_E_CLASSNOTAVAILABLE;
    LogMessage(L"DllGetClassObject called");
    auto* factory = new (std::nothrow) ClassFactory();
    if (!factory) return E_OUTOFMEMORY;
    HRESULT hr = factory->QueryInterface(riid, ppv); factory->Release(); return hr;
}
STDAPI DllCanUnloadNow(void) { return (gObjects == 0 && gServerLocks == 0) ? S_OK : S_FALSE; }

STDAPI DllRegisterServer(void) {
    const wchar_t* exts[] = { L".mp4", L".m4v", L".mov", L".mkv", L".avi", L".wmv", L".flv", L".webm", L".ts", L".m2ts", L".mpg", L".mpeg", L".3gp", L".mts", L".vob", L".ogv", L".asf" };
    auto rollback = [&]() {
        bool restored = true;
        for (const wchar_t* ext : exts) if (!RestoreUserMapping(ext)) restored = false;
        if (restored) {
            DeleteTree(HKEY_CURRENT_USER, L"Software\\Classes\\CLSID\\" + std::wstring(kClsidText));
            DeleteTree(HKEY_CURRENT_USER, kOriginalMapRoot);
            DeleteTree(HKEY_CURRENT_USER, kBackupRoot);
            DeleteTree(HKEY_CURRENT_USER, kSkippedRoot);
        } else {
            LogMessage(L"Registration rollback incomplete; preserving CLSID and backup keys for safe retry");
        }
    };

    std::wstring dll = ModulePath();
    if (dll.empty()) return HRESULT_FROM_WIN32(GetLastError());
    std::wstring clsidKey = L"Software\\Classes\\CLSID\\" + std::wstring(kClsidText);
    HRESULT hr = SetRegString(HKEY_CURRENT_USER, clsidKey, nullptr, L"VideoCover Thumbnail Provider");
    if (FAILED(hr)) { rollback(); return hr; }
    hr = SetRegString(HKEY_CURRENT_USER, clsidKey + L"\\InprocServer32", nullptr, dll);
    if (FAILED(hr)) { rollback(); return hr; }
    hr = SetRegString(HKEY_CURRENT_USER, clsidKey + L"\\InprocServer32", L"ThreadingModel", L"Apartment");
    if (FAILED(hr)) { rollback(); return hr; }
    hr = SetRegDword(HKEY_CURRENT_USER, clsidKey, L"DisableProcessIsolation", 1);
    if (FAILED(hr)) { rollback(); return hr; }

    for (const wchar_t* ext : exts) {
        if (!BackupExistingUserMapping(ext)) { rollback(); return E_ACCESSDENIED; }
        if (!CaptureOriginalHandler(ext)) {
            // No original handler means no takeover for this extension.
            continue;
        }
        hr = SetRegString(HKEY_CURRENT_USER, ExtRegistryKey(ext), nullptr, kClsidText);
        if (FAILED(hr)) { rollback(); return hr; }
    }
    LogMessage(L"DllRegisterServer completed");
    return S_OK;
}

STDAPI DllUnregisterServer(void) {
    const wchar_t* exts[] = { L".mp4", L".m4v", L".mov", L".mkv", L".avi", L".wmv", L".flv", L".webm", L".ts", L".m2ts", L".mpg", L".mpeg", L".3gp", L".mts", L".vob", L".ogv", L".asf" };
    for (const wchar_t* ext : exts) {
        if (!RestoreUserMapping(ext)) {
            LogMessage((std::wstring(L"Failed to restore original mapping for ") + ext).c_str());
            return E_ACCESSDENIED;
        }
    }
    DeleteTree(HKEY_CURRENT_USER, L"Software\\Classes\\CLSID\\" + std::wstring(kClsidText));
    DeleteTree(HKEY_CURRENT_USER, kOriginalMapRoot);
    DeleteTree(HKEY_CURRENT_USER, kBackupRoot);
    DeleteTree(HKEY_CURRENT_USER, kSkippedRoot);
    LogMessage(L"DllUnregisterServer completed");
    return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) { gModule = instance; DisableThreadLibraryCalls(instance); }
    return TRUE;
}
