#pragma once
#include "backend.h"
#include <string_view>

namespace media::backend_runtime {
// The install root may be inside Downloads or reached through an explicit
// runtime junction. Never infer a module location from the caller's CWD,
// PATH or profile. Only a fully qualified local drive path is accepted.
inline bool localPath(const std::filesystem::path& file) noexcept {
    std::wstring_view path(file.native());
    if (path.starts_with(LR"(\\?\)")) path.remove_prefix(4);
    if (path.size() < 3 || !((path[0] >= L'A' && path[0] <= L'Z') ||
        (path[0] >= L'a' && path[0] <= L'z')) || path[1] != L':' ||
        (path[2] != L'\\' && path[2] != L'/') || path.find(L'\0') != path.npos ||
        path.find(L':', 2) != path.npos) return false;
    const wchar_t root[]{path[0], L':', L'\\', L'\0'};
    const auto type = GetDriveTypeW(root);
    return type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_CDROM || type == DRIVE_RAMDISK;
}

inline constexpr DWORD moduleSearch = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;
inline HMODULE loadModule(const std::filesystem::path& file) noexcept {
    if (!localPath(file)) {
        SetLastError(ERROR_BAD_PATHNAME);
        return nullptr;
    }
    return LoadLibraryExW(file.c_str(), nullptr, moduleSearch);
}

// Input is the read-only, double-NUL-terminated Windows environment block.
// Preserve drive entries and ordering. Only the child's private copy changes.
inline std::vector<wchar_t> vlcChildEnvironment(const wchar_t* block) {
    std::vector<wchar_t> result;
    for (const wchar_t* current = block; *current;) {
        const std::wstring_view entry(current);
        const auto name = entry.substr(0, entry.find(L'='));
        const auto matches = [name](std::wstring_view key) {
            return name.size() == key.size() &&
                CompareStringOrdinal(name.data(), int(name.size()), key.data(), int(key.size()), TRUE) == CSTR_EQUAL;
        };
        const auto next = current + entry.size() + 1;
        // BD-J may load a JVM. Do not inherit classpath, helper JAR, cache
        // overrides or JVM switches from the launching shell. Leave the host's
        // environment intact. A configured Java home must be a local path.
        const bool javaOverride = matches(L"LIBBLURAY_CP") || matches(L"CLASSPATH") ||
            matches(L"LIBBLURAY_CACHE_ROOT") || matches(L"LIBBLURAY_PERSISTENT_ROOT") ||
            matches(L"_JAVA_OPTIONS") || matches(L"JAVA_TOOL_OPTIONS") || matches(L"JDK_JAVA_OPTIONS") ||
            (matches(L"JAVA_HOME") && (entry.size() <= name.size() + 1 ||
                !localPath(std::filesystem::path(entry.substr(name.size() + 1)))));
        if (!matches(L"VLC_PLUGIN_PATH") && !matches(L"VLC_DATA_PATH") && !javaOverride)
            result.insert(result.end(), current, next);
        current = next;
    }
    if (result.empty()) result.push_back(L'\0');
    result.push_back(L'\0');
    return result;
}
} // namespace media::backend_runtime
