#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <filesystem>
#include <string>
#include <cwctype>
#include <cstdint>
#include <algorithm>
#include <initializer_list>
#include <sstream>
#include <iomanip>
#include <vector>
#include <utility>
#include <cstring>
#include <cwchar>

namespace vc_cache {
namespace fs = std::filesystem;

inline constexpr wchar_t kSettingsKey[] = L"Software\\VideoCover\\Settings";

inline fs::path DefaultCacheDirectory() {
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (!n) return {};
    std::wstring value(n, L'\0');
    DWORD written = GetEnvironmentVariableW(L"LOCALAPPDATA", value.data(), n);
    if (!written || written >= n) return {};
    value.resize(written);
    return fs::path(value) / L"VideoCover" / L"Cache";
}

inline bool HasSavedCacheDirectory() {
    DWORD type = 0, bytes = 0;
    return RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, L"CacheDirectory",
                        RRF_RT_REG_SZ, &type, nullptr, &bytes) == ERROR_SUCCESS && bytes >= sizeof(wchar_t);
}

inline fs::path PickerMarkerFile() {
    wchar_t module[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, module, MAX_PATH);
    if (!length || length >= MAX_PATH) return {};
    return fs::path(module).parent_path() / L".videocover_cache_picker_done";
}

inline bool IsCacheLocationConfirmed() {
    // The registry remembers the selected directory, while a small marker
    // beside the portable EXE records that this extracted app folder has
    // completed first-run setup. Removing/re-extracting the app folder thus
    // triggers the picker again without losing the previous cache path.
    DWORD value = 0, bytes = sizeof(value), type = 0;
    const bool registryConfirmed =
        RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, L"CacheFolderPickerV2",
                    RRF_RT_REG_DWORD, &type, &value, &bytes) == ERROR_SUCCESS && value == 1;
    const fs::path marker = PickerMarkerFile();
    std::error_code ec;
    return registryConfirmed && !marker.empty() && fs::is_regular_file(marker, ec) && !ec;
}

inline bool SetCacheLocationConfirmed() {
    HKEY key = nullptr;
    LONG e = RegCreateKeyExW(HKEY_CURRENT_USER, kSettingsKey, 0, nullptr, 0,
                             KEY_SET_VALUE, nullptr, &key, nullptr);
    if (e != ERROR_SUCCESS) return false;
    DWORD value = 1;
    e = RegSetValueExW(key, L"CacheLocationConfirmed", 0, REG_DWORD,
                       reinterpret_cast<const BYTE*>(&value), sizeof(value));
    if (e == ERROR_SUCCESS) {
        e = RegSetValueExW(key, L"CacheFolderPickerV2", 0, REG_DWORD,
                           reinterpret_cast<const BYTE*>(&value), sizeof(value));
    }
    RegCloseKey(key);
    if (e != ERROR_SUCCESS) return false;
    const fs::path marker = PickerMarkerFile();
    if (marker.empty()) return false;
    HANDLE file = CreateFileW(marker.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    CloseHandle(file);
    return true;
}

inline fs::path CacheDirectory() {
    DWORD type = 0, bytes = 0;
    LONG e = RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, L"CacheDirectory",
                          RRF_RT_REG_SZ, &type, nullptr, &bytes);
    if (e == ERROR_SUCCESS && bytes >= sizeof(wchar_t)) {
        std::wstring value(bytes / sizeof(wchar_t), L'\0');
        e = RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, L"CacheDirectory",
                         RRF_RT_REG_SZ, &type, value.data(), &bytes);
        if (e == ERROR_SUCCESS) {
            while (!value.empty() && value.back() == L'\0') value.pop_back();
            if (!value.empty()) return fs::path(value);
        }
    }
    return DefaultCacheDirectory();
}

inline bool SetCacheDirectory(const fs::path& directory) {
    if (directory.empty()) return false;
    std::error_code ec;
    fs::path absolute = fs::absolute(directory, ec).lexically_normal();
    if (ec) return false;
    HKEY key = nullptr;
    LONG e = RegCreateKeyExW(HKEY_CURRENT_USER, kSettingsKey, 0, nullptr, 0,
                             KEY_SET_VALUE, nullptr, &key, nullptr);
    if (e != ERROR_SUCCESS) return false;
    std::wstring value = absolute.wstring();
    e = RegSetValueExW(key, L"CacheDirectory", 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(value.c_str()),
                       static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return e == ERROR_SUCCESS;
}


// Video source metadata is embedded in JPEG APP15 marker segments. The JPEG
// remains a normal image; standard JPEG decoders ignore this private marker.
// No sidecar files are created.
inline bool ReadSourceVideo(const fs::path& cover, fs::path& video) {
    HANDLE file = CreateFileW(cover.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart >= 4 && size.QuadPart <= 128ll * 1024 * 1024;
    std::vector<BYTE> bytes;
    if (ok) {
        bytes.resize(static_cast<size_t>(size.QuadPart));
        DWORD read = 0;
        ok = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) && read == bytes.size();
    }
    CloseHandle(file);
    if (!ok || bytes[0] != 0xff || bytes[1] != 0xd8) return false;

    std::vector<std::pair<uint16_t, std::vector<BYTE>>> chunks;
    size_t pos = 2;
    uint16_t expectedCount = 0;
    while (pos + 4 <= bytes.size()) {
        if (bytes[pos] != 0xff) break;
        while (pos < bytes.size() && bytes[pos] == 0xff) ++pos;
        if (pos >= bytes.size()) break;
        BYTE marker = bytes[pos++];
        if (marker == 0xda || marker == 0xd9) break; // SOS / EOI
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        if (pos + 2 > bytes.size()) break;
        uint16_t length = static_cast<uint16_t>((bytes[pos] << 8) | bytes[pos + 1]);
        if (length < 2 || pos + length > bytes.size()) break;
        const BYTE* payload = bytes.data() + pos + 2;
        size_t payloadSize = length - 2;
        if (marker == 0xef && payloadSize >= 8 && memcmp(payload, "VCM1", 4) == 0) {
            uint16_t index = static_cast<uint16_t>(payload[4] | (payload[5] << 8));
            uint16_t count = static_cast<uint16_t>(payload[6] | (payload[7] << 8));
            if (!count || index >= count || (expectedCount && expectedCount != count)) return false;
            expectedCount = count;
            if (chunks.size() < count) chunks.resize(count);
            chunks[index].second.assign(payload + 8, payload + payloadSize);
            chunks[index].first = index;
        }
        pos += length;
    }
    if (!expectedCount || chunks.size() != expectedCount) return false;
    std::vector<BYTE> pathBytes;
    for (const auto& chunk : chunks) {
        if (chunk.second.empty()) return false;
        pathBytes.insert(pathBytes.end(), chunk.second.begin(), chunk.second.end());
    }
    if (pathBytes.empty() || pathBytes.size() % sizeof(wchar_t) != 0 || pathBytes.size() > 65534) return false;
    std::wstring value(pathBytes.size() / sizeof(wchar_t), L'\0');
    memcpy(value.data(), pathBytes.data(), pathBytes.size());
    while (!value.empty() && value.back() == L'\0') value.pop_back();
    if (value.empty()) return false;
    video = fs::path(value);
    return true;
}

inline bool RecordSourceVideo(const fs::path& cover, const fs::path& video) {
    if (cover.empty() || video.empty()) return false;
    std::error_code ec;
    fs::create_directories(cover.parent_path(), ec);
    if (ec) return false;
    fs::path absoluteVideo;
    try { absoluteVideo = fs::absolute(video, ec).lexically_normal(); }
    catch (...) { return false; }
    if (ec) return false;
    const std::wstring value = absoluteVideo.wstring();
    if (value.empty() || value.size() > 32767) return false;
    const BYTE* raw = reinterpret_cast<const BYTE*>(value.data());
    const size_t totalBytes = value.size() * sizeof(wchar_t);
    constexpr size_t kChunkBytes = 65520; // APP15 payload has an 8-byte header.
    const size_t chunkCount = (totalBytes + kChunkBytes - 1) / kChunkBytes;
    if (!chunkCount || chunkCount > 65535) return false;

    HANDLE in = CreateFileW(cover.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (in == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER fileSize{};
    bool ok = GetFileSizeEx(in, &fileSize) && fileSize.QuadPart >= 2 && fileSize.QuadPart <= 128ll * 1024 * 1024;
    std::vector<BYTE> original;
    if (ok) {
        original.resize(static_cast<size_t>(fileSize.QuadPart));
        DWORD read = 0;
        ok = ReadFile(in, original.data(), static_cast<DWORD>(original.size()), &read, nullptr) && read == original.size();
    }
    CloseHandle(in);
    if (!ok || original[0] != 0xff || original[1] != 0xd8) return false;

    // Insert metadata immediately before the first Start Of Scan marker.
    // This preserves the conventional JFIF APP0-at-offset-2 ordering.
    size_t insertPos = 2;
    size_t scanPos = 2;
    bool foundScan = false;
    while (scanPos + 4 <= original.size()) {
        if (original[scanPos] != 0xff) break;
        const size_t markerStart = scanPos;
        while (scanPos < original.size() && original[scanPos] == 0xff) ++scanPos;
        if (scanPos >= original.size()) break;
        BYTE marker = original[scanPos++];
        if (marker == 0xda) { insertPos = markerStart; foundScan = true; break; }
        if (marker == 0xd9) break;
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) { insertPos = scanPos; continue; }
        if (scanPos + 2 > original.size()) break;
        uint16_t length = static_cast<uint16_t>((original[scanPos] << 8) | original[scanPos + 1]);
        if (length < 2 || scanPos + length > original.size()) break;
        scanPos += length;
        insertPos = scanPos;
    }
    if (!foundScan) return false;

    std::vector<BYTE> output;
    output.reserve(original.size() + totalBytes + chunkCount * 12);
    output.insert(output.end(), original.begin(), original.begin() + insertPos);
    size_t offset = 0;
    for (size_t i = 0; i < chunkCount; ++i) {
        const size_t amount = (std::min)(kChunkBytes, totalBytes - offset);
        const uint16_t segmentLength = static_cast<uint16_t>(2 + 8 + amount);
        output.push_back(0xff); output.push_back(0xef);
        output.push_back(static_cast<BYTE>((segmentLength >> 8) & 0xff));
        output.push_back(static_cast<BYTE>(segmentLength & 0xff));
        output.insert(output.end(), {'V','C','M','1'});
        output.push_back(static_cast<BYTE>(i & 0xff)); output.push_back(static_cast<BYTE>((i >> 8) & 0xff));
        output.push_back(static_cast<BYTE>(chunkCount & 0xff)); output.push_back(static_cast<BYTE>((chunkCount >> 8) & 0xff));
        output.insert(output.end(), raw + offset, raw + offset + amount);
        offset += amount;
    }
    output.insert(output.end(), original.begin() + insertPos, original.end());

    fs::path temporary = cover; temporary += L".vcmeta_tmp";
    HANDLE out = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (out == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    ok = WriteFile(out, output.data(), static_cast<DWORD>(output.size()), &written, nullptr) && written == output.size();
    if (ok) ok = FlushFileBuffers(out) != FALSE;
    CloseHandle(out);
    if (!ok || !MoveFileExW(temporary.c_str(), cover.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str()); return false;
    }
    DWORD attributes = GetFileAttributesW(cover.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) SetFileAttributesW(cover.c_str(), attributes | FILE_ATTRIBUTE_HIDDEN);
    return true;
}

// Stable, case-insensitive 128-bit path fingerprint shared by the EXE and DLL.
// Keep this filename function independent of the active cache directory so
// cleanup/migration can validate that a JPEG really belongs to its embedded source path.
inline std::wstring CoverFileNameForVideo(const fs::path& video) {
    std::wstring key;
    std::error_code ec;
    try {
        fs::path absolute = fs::absolute(video, ec);
        key = (ec ? video : absolute).lexically_normal().wstring();
    } catch (...) { key = video.wstring(); }
    std::replace(key.begin(), key.end(), L'/', L'\\');
    for (auto& ch : key) ch = static_cast<wchar_t>(towlower(ch));

    uint64_t h1 = 14695981039346656037ull;
    uint64_t h2 = 1099511628211ull ^ 0x9e3779b97f4a7c15ull;
    for (wchar_t ch : key) {
        uint16_t v = static_cast<uint16_t>(ch);
        for (unsigned shift : {0u, 8u}) {
            uint8_t b = static_cast<uint8_t>((v >> shift) & 0xff);
            h1 = (h1 ^ b) * 1099511628211ull;
            h2 ^= static_cast<uint64_t>(b) + 0x9e3779b97f4a7c15ull + (h2 << 6) + (h2 >> 2);
            h2 *= 0x100000001b3ull;
        }
    }
    std::wostringstream name;
    name << std::hex << std::setfill(L'0') << std::setw(16) << h1 << std::setw(16) << h2 << L".jpg";
    return name.str();
}

inline fs::path CoverPathForVideo(const fs::path& video) {
    if (!IsCacheLocationConfirmed()) return {};
    fs::path root = CacheDirectory();
    if (root.empty()) return {};
    return root / CoverFileNameForVideo(video);
}

// A cache entry is owned only when embedded JPEG metadata points back to
// the exact deterministic filename. No sidecar or filename-only deletion.
inline bool IsManagedCoverFile(const fs::path& cover) {
    if (_wcsicmp(cover.extension().c_str(), L".jpg") != 0) return false;
    fs::path sourceVideo;
    return ReadSourceVideo(cover, sourceVideo) &&
           _wcsicmp(CoverFileNameForVideo(sourceVideo).c_str(), cover.filename().c_str()) == 0;
}
}
