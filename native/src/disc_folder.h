#pragma once
#include <windows.h>
#include <shlwapi.h>
#include <filesystem>
#include <string>

namespace media {
// Accept either an authored disc root or its VIDEO_TS child. The shell API
// escapes the actual filesystem path before VLC's DVD access module opens it.
inline std::wstring dvdFolderUrl(std::filesystem::path folder) {
    std::error_code error;
    folder=std::filesystem::absolute(folder,error);
    if (error) return {};
    if (!std::filesystem::is_regular_file(folder/L"VIDEO_TS"/L"VIDEO_TS.IFO",error)) {
        if (!std::filesystem::is_regular_file(folder/L"VIDEO_TS.IFO",error) ||
            _wcsicmp(folder.filename().c_str(),L"VIDEO_TS")!=0) return {};
        folder=folder.parent_path();
    }
    if (folder.native().size() > 32767) return {};
    std::wstring uri(folder.native().size()*12+32,L'\0');
    DWORD length=static_cast<DWORD>(uri.size());
    if (FAILED(UrlCreateFromPathW(folder.c_str(),uri.data(),&length,0))) return {};
    uri.resize(length);
    if (!uri.starts_with(L"file:")) return {};
    return L"dvd"+uri.substr(4);
}
}
