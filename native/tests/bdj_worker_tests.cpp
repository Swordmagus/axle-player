// Build with -Isrc -municode -ladvapi32 and pass the release/bdj directory.
// Standalone process. Never creates a JVM or loads content from a disc.
#define MEDIA_BDJ_HELPER_TEST
#include "../src/vlc_worker.cpp"
#include <cstdio>
int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    const std::filesystem::path root(argv[1]);
    const auto worker = root.parent_path()/L"runtime"/L"artifacts"/L"native-gpui"/L"MediaPlayer.VlcWorker.exe";
    if (BdjSupport::directory(worker) != root ||
        !BdjSupport::directory(LR"(\\host\share\runtime\artifacts\native-gpui\worker.exe)").empty() ||
        !BdjSupport::directory(LR"(C:\Temp\worker.exe)").empty()) return 3;
    std::puts("PASS worker-relative private helper directory");
    BdjSupport helpers;
    if (helpers.verify(root/L"jre") || helpers.verify(root/L"bad;path") || !helpers.verify(root)) return 4;
    std::puts("PASS helper JAR, JVM, module image and dependency hashes");
    std::wstring message;
    BdjSupport loader;
    if (!loader.load(root, message)) {
        std::fwprintf(stderr, L"FAIL %ls\n", message.c_str());
        return 5;
    }
    using Get = const char* (__cdecl*)(const char*);
    const auto get = reinterpret_cast<Get>(GetProcAddress(GetModuleHandleW(L"msvcrt.dll"), "getenv"));
    if (!get) return 6;
    const auto jar = (root / L"libbluray-j2se-1.4.1.jar").string();
    const auto home = (root / L"jre").string();
    if (!get("LIBBLURAY_CP") || get("LIBBLURAY_CP") != jar || !get("JAVA_HOME") || get("JAVA_HOME") != home ||
        get("BDJ_JVM_DEBUG") || get("JAVA_TOOL_OPTIONS")) return 7;
    std::puts("PASS plugin CRT resolves the staged classpath and Java home with no debug options");
    const auto jvm = GetModuleHandleW(L"jvm.dll");
    wchar_t path[MAX_PATH]{};
    if (!jvm || !GetProcAddress(jvm, "JNI_CreateJavaVM") || !GetModuleFileNameW(jvm, path, MAX_PATH) ||
        std::filesystem::path(path) != root/L"jre"/L"bin"/L"server"/L"jvm.dll") return 8;
    std::puts("PASS restricted loader found private JVM and its dependencies, without starting Java");
    return 0;
}
