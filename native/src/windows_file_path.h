#pragma once
#include <windows.h>
#include <filesystem>
#include <string>

namespace media {
inline std::wstring extendedFilePath(std::filesystem::path path) {
    const auto& original=path.native();
    if (original.starts_with(L"\\\\?\\") || original.starts_with(L"\\\\.\\")) return original;
    path.make_preferred();
    const auto& name=path.native();
    if (name.starts_with(L"\\\\?\\") || name.starts_with(L"\\\\.\\") || !path.is_absolute()) return name;
    // Win32 treats a UNC share as the root. std::filesystem's lexical
    // normalization permits ".." to remove the share and change its target.
    const DWORD required=GetFullPathNameW(name.c_str(),0,nullptr,nullptr);
    if (!required) return name;
    std::wstring normalized(required,L'\0');
    const DWORD written=GetFullPathNameW(name.c_str(),required,normalized.data(),nullptr);
    if (!written || written>=required) return name;
    normalized.resize(written);
    if (normalized.starts_with(L"\\\\")) return L"\\\\?\\UNC\\"+normalized.substr(2);
    return L"\\\\?\\"+normalized;
}
}
