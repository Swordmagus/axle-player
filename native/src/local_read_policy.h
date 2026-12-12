#pragma once
#include <windows.h>
#include <string>
#include <string_view>

namespace media::local_read {
// LAV's own packet control starts at 100. Its per-stream multipliers, dry-pin
// allowance and independent byte ceiling still apply.
inline constexpr DWORD queuePackets = 100;
inline constexpr const char* bufferOption = ":prefetch-buffer-size=4096"; // KiB
inline constexpr const char* readOption = ":prefetch-read-size=1048576"; // bytes

inline wchar_t driveLetter(std::wstring_view path) noexcept {
    if (path.starts_with(L"\\\\?\\")) path.remove_prefix(4);
    if (path.size() < 4 || path[1] != L':' || (path[2] != L'\\' && path[2] != L'/') ||
        path.find(L':', 2) != path.npos || path.find(L'\0') != path.npos || path[2] == path[3]) return 0;
    auto c = path[0];
    return ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z')) ? c : 0;
}
inline bool fixedDrive(wchar_t drive) noexcept {
    const wchar_t root[] = {drive, L':', L'\\', 0};
    return drive && GetDriveTypeW(root) == DRIVE_FIXED;
}

inline bool boundedPrefetch(const std::wstring& path) noexcept {
    if (!fixedDrive(driveLetter(path))) return false;
    const auto attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_OFFLINE |
            FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))) return false;
    // Check the resolved volume too: a directory junction can point to a
    // removable drive or a network share. Fail back to defaults on ambiguity.
    auto file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE |
                            FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    wchar_t resolved[1024];
    const DWORD length = GetFinalPathNameByHandleW(file, resolved, 1024, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    const bool regular = GetFileType(file) == FILE_TYPE_DISK;
    CloseHandle(file);
    return regular && length > 0 && length < 1024 && fixedDrive(driveLetter({resolved, length}));
}
}
