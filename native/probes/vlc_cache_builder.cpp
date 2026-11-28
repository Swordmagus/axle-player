// Generate the matching app-local plugin cache without opening media.
#include <windows.h>
#include <vlc/vlc.h>
#include <filesystem>
#include <iostream>

int wmain(int argc, wchar_t** argv) {
    if (argc != 2 || !*argv[1]) return 2;
    std::error_code error;
    const auto root = std::filesystem::absolute(argv[1], error);
    if (error || !std::filesystem::is_directory(root, error)) return 3;
    const auto corePath = root / L"libvlccore.dll";
    const auto libraryPath = root / L"libvlc.dll";
    const auto cachePath = root / L"plugins" / L"plugins.dat";
    auto cookie = AddDllDirectory(root.c_str());
    if (!cookie) return 3;
    constexpr DWORD flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
    auto core = LoadLibraryExW(corePath.c_str(), nullptr, flags);
    auto library = core ? LoadLibraryExW(libraryPath.c_str(), nullptr, flags) : nullptr;
    int code = 4;
    if (library) {
        auto create = reinterpret_cast<decltype(&libvlc_new)>(GetProcAddress(library, "libvlc_new"));
        auto release = reinterpret_cast<decltype(&libvlc_release)>(GetProcAddress(library, "libvlc_release"));
        if (create && release) {
            const char* args[] = {"--ignore-config", "--no-media-library", "--no-video-title-show", "--quiet", "--reset-plugins-cache", "--"};
            if (auto instance = create(static_cast<int>(std::size(args)), args)) {
                release(instance);
                code = std::filesystem::is_regular_file(cachePath, error) ? 0 : 5;
            }
        }
        FreeLibrary(library);
    }
    if (core) FreeLibrary(core);
    RemoveDllDirectory(cookie);
    std::cout << "CACHE_BUILD_EXIT=" << code << '\n';
    return code;
}
