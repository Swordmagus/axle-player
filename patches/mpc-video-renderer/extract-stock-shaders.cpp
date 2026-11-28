#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

// Read stock compiled shader resources without executing the filter or its DLL dependencies.
int wmain(int argc, wchar_t** argv) {
    if (argc != 4) return 2;
    const std::filesystem::path output(argv[2]);
    std::ifstream manifest{std::filesystem::path(argv[3])};
    if (!manifest) return 3;
    HMODULE stock = LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!stock) return 4;
    std::size_t count = 0;
    unsigned id;
    std::string filename;
    while (manifest >> id >> filename) {
        const std::filesystem::path name(filename);
        if (!id || id > 65535 || name != name.filename() || name.extension() != L".cso") break;
        const HRSRC resource = FindResourceW(stock, MAKEINTRESOURCEW(id), L"FILE");
        const DWORD bytes = resource ? SizeofResource(stock, resource) : 0;
        const HGLOBAL loaded = resource ? LoadResource(stock, resource) : nullptr;
        const void* data = loaded ? LockResource(loaded) : nullptr;
        if (!bytes || !data) break;
        std::ofstream file(output / name, std::ios::binary);
        file.write(static_cast<const char*>(data), bytes);
        file.close();
        if (!file) break;
        ++count;
    }
    FreeLibrary(stock);
    if (!manifest.eof() || count != 88) {
        std::cerr << "Expected 88 pinned shader resources; extracted " << count << '\n';
        return 5;
    }
    return 0;
}
