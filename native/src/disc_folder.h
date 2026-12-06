#pragma once
#include <windows.h>
#include <shlwapi.h>
#include <filesystem>
#include <string>
#include <string_view>

namespace media {
inline std::filesystem::path dvdFolderPath(std::filesystem::path folder) {
    std::error_code error;
    folder = std::filesystem::absolute(folder, error).lexically_normal();
    if (error) return {};
    if (std::filesystem::is_regular_file(folder / L"VIDEO_TS" / L"VIDEO_TS.IFO", error))
        return folder / L"VIDEO_TS";
    if (_wcsicmp(folder.filename().c_str(), L"VIDEO_TS") == 0 &&
        std::filesystem::is_regular_file(folder / L"VIDEO_TS.IFO", error))
        return folder;
    return {};
}

// Both the authored disc root and VIDEO_TS are valid picker selections.
inline std::wstring dvdFolderUrl(std::filesystem::path folder) {
    folder = dvdFolderPath(std::move(folder));
    if (folder.empty()) return {};
    folder = folder.parent_path();
    if (folder.native().size() > 32767) return {};
    std::wstring uri(folder.native().size() * 12 + 32, L'\0');
    DWORD length = static_cast<DWORD>(uri.size());
    if (FAILED(UrlCreateFromPathW(folder.c_str(), uri.data(), &length, 0))) return {};
    uri.resize(length);
    if (!uri.starts_with(L"file:")) return {};
    return L"dvd" + uri.substr(4);
}

inline std::filesystem::path dvdFolderFromUrl(std::wstring_view url) {
    if (!url.starts_with(L"dvd:///") || url.size() > 32767 || url.find(L'\0') != url.npos) return {};
    const std::wstring fileUrl = L"file" + std::wstring(url.substr(3));
    std::wstring path(fileUrl.size() + 1, L'\0');
    DWORD length = static_cast<DWORD>(path.size());
    if (FAILED(PathCreateFromUrlW(fileUrl.c_str(), path.data(), &length, 0))) return {};
    path.resize(length);
    return dvdFolderPath(std::move(path));
}
}
