#pragma once
#include <windows.h>
#include <shlwapi.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include "disc_input.h"
#include "utf_conversion.h"

namespace media {
inline std::filesystem::path dvdFolderPath(std::filesystem::path folder) {
    if (folder.empty() || folder.native().find(L'\0') != std::wstring::npos) return {};
    std::error_code error;
    folder = std::filesystem::absolute(folder, error).lexically_normal();
    if (error) return {};
    if (!folder.has_filename() && folder.has_relative_path()) folder = folder.parent_path();
    if (std::filesystem::is_regular_file(folder / L"VIDEO_TS" / L"VIDEO_TS.IFO", error))
        return folder / L"VIDEO_TS";
    if (_wcsicmp(folder.filename().c_str(), L"VIDEO_TS") == 0 &&
        std::filesystem::is_regular_file(folder / L"VIDEO_TS.IFO", error))
        return folder;
    return {};
}

namespace disc {
inline bool opticalDrive(wchar_t drive) noexcept {
    const wchar_t root[]{drive, L':', L'\\', L'\0'};
    return driveLetter(drive) && GetDriveTypeW(root) == DRIVE_CDROM;
}

// libbluray opens the parent of BDMV. Accept the authored root, BDMV itself,
// or its index. An individual transport stream remains an ordinary file.
inline std::filesystem::path blurayRoot(std::filesystem::path selected) {
    if (selected.empty() || selected.native().size() > 32767 ||
        selected.native().find(L'\0') != std::wstring::npos) return {};
    std::error_code ec;
    selected = std::filesystem::absolute(selected, ec).lexically_normal();
    if (ec) return {};
    if (!selected.has_filename() && selected.has_relative_path()) selected = selected.parent_path();
    if (!_wcsicmp(selected.filename().c_str(), L"index.bdmv")) {
        selected = selected.parent_path();
        if (_wcsicmp(selected.filename().c_str(), L"BDMV")) return {};
    }
    if (!_wcsicmp(selected.filename().c_str(), L"BDMV")) selected = selected.parent_path();
    if (selected.native().starts_with(LR"(\\?\)")) selected = selected.native().substr(4);
    const auto& name = selected.native();
    if (name.size() < 3 || !driveLetter(name[0]) || name[1] != L':' || name[2] != L'\\' ||
        name.find(L':', 2) != name.npos) return {};
    const wchar_t root[]{name[0], L':', L'\\', L'\0'};
    const auto drive = GetDriveTypeW(root);
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_CDROM && drive != DRIVE_RAMDISK)
        return {};
    const auto index = selected / L"BDMV" / L"index.bdmv";
    if (!std::filesystem::is_regular_file(index, ec)) return {};
    // Only a bounded signature read. The disc engine validates the structure,
    // authored programs and supported features when it actually opens the disc.
    char header[8];
    std::ifstream file(index, std::ios::binary);
    if (!file.read(header, sizeof(header)) || std::string_view(header, 4) != "INDX") return {};
    for (size_t i = 4; i < sizeof(header); ++i)
        if (header[i] < '0' || header[i] > '9') return {};
    return selected;
}

inline std::wstring blurayUrl(const std::filesystem::path& selected) {
    const auto root = blurayRoot(selected);
    if (root.empty()) return {};
    // VLC parses the path as a UTF-8 file URI. Escape literal #, % and other
    // reserved bytes before the demuxer can interpret a fragment or selector.
    auto bytes = utf8(root.native());
    if (bytes.empty()) return {};
    std::wstring url = L"bluray:///";
    constexpr wchar_t digits[] = L"0123456789ABCDEF";
    for (unsigned char c : bytes) {
        if (c == '\\') url += L'/';
        else if (driveLetter(c) || (c >= '0' && c <= '9') || c == ':' || c == '-' ||
                 c == '_' || c == '.' || c == '~') url += static_cast<wchar_t>(c);
        else {
            url += L'%';
            url += digits[c >> 4];
            url += digits[c & 15];
        }
    }
    return url;
}
} // namespace disc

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
