#include "../src/backend_runtime.h"
#include <cstdio>
#include <cstdlib>

namespace {
using namespace media::backend_runtime;
void check(bool ok, const char* label) {
    if (!ok) { std::fprintf(stderr, "FAIL %s\n", label); std::exit(1); }
}
void pathPolicy() {
    static_assert(moduleSearch == (LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32));
    static_assert((moduleSearch & (LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_USER_DIRS |
                                  LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)) == 0);
    wchar_t system[MAX_PATH]{};
    const auto count = GetSystemDirectoryW(system, MAX_PATH);
    check(count && count < MAX_PATH && localPath(system), "explicit system directory");
    const std::filesystem::path root(system);
    check(localPath(std::wstring(L"\\\\?\\") + system) && localPath(root.generic_wstring()),
          "extended path and Windows drive syntax");
    std::wstring embedded(system);
    embedded.push_back(0);
    embedded += L"hidden";
    check(!localPath(embedded) && !localPath(root / L"x.dll:other"), "NUL and alternate streams refused");
    for (const auto* value : {L"", L"MediaInfo.dll", L".\\libvlc.dll", L"C:relative.dll",
              L"\\rooted.dll", L"\\\\host\\share\\file.dll", L"\\\\?\\UNC\\host\\share\\file.dll",
              L"\\\\.\\pipe\\file", L"\\\\?\\GLOBALROOT\\Device\\file"}) {
        check(!localPath(value), "implicit or nonlocal path refused");
        check(!loadModule(value) && GetLastError() == ERROR_BAD_PATHNAME, "refusal before DLL lookup");
    }
    auto module = loadModule(root / L"kernel32.dll");
    check(module && module == GetModuleHandleW(L"kernel32.dll"), "explicit loaded module identity");
    FreeLibrary(module);
    std::puts("PASS explicit drive path, restricted flags, no ambient, remote, device or stream names");
}

void workerEnvironment() {
    constexpr wchar_t inherited[] = L"=C:=C:\\work\0A=a=b\0VLC_DATA_PATH=X\0"
                                    L"Vlc_Plugin_Path=Y\0VLC_PLUGIN_PATH_EXTRA=Y\0Z=ok\0";
    constexpr wchar_t expected[] = L"=C:=C:\\work\0A=a=b\0VLC_PLUGIN_PATH_EXTRA=Y\0Z=ok\0";
    auto filtered = vlcChildEnvironment(inherited);
    check(filtered == std::vector<wchar_t>(std::begin(expected), std::end(expected)),
          "private environment preserves drive pseudovariables, values, unrelated names and terminators");
    check(vlcChildEnvironment(L"vlc_plugin_path=value\0VLC_DATA_PATH=more\0") == std::vector<wchar_t>(2, 0) &&
          vlcChildEnvironment(L"\0") == std::vector<wchar_t>(2, 0), "empty output double terminator");
    check(vlcChildEnvironment(L"LIBBLURAY_CP=helper.jar\0ClassPath=classes\0_JAVA_OPTIONS=value\0"
            L"java_tool_options=options\0JDK_JAVA_OPTIONS=x\0JAVA_HOME=\\\\server\\java\0"
            L"LIBBLURAY_CACHE_ROOT=x\0LIBBLURAY_PERSISTENT_ROOT=y\0") == std::vector<wchar_t>(2, 0),
          "BD-J Java redirects and non-local Java home are excluded from the child");
    std::puts("PASS child-only case-insensitive plugin and data override filtering");
}
}
int main() {
    pathPolicy();
    workerEnvironment();
}
