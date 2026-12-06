#include <windows.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

// GPUI asks FXC for Shader Model 4.1 C headers. Use the same Windows
// compiler entry point on machines with LLVM-MinGW and no SDK FXC tool.
int wmain(int argc, wchar_t** argv) {
    if (argc != 11 || std::wstring_view(argv[1]) != L"/T" || std::wstring_view(argv[3]) != L"/E" ||
        std::wstring_view(argv[5]) != L"/Fh" || std::wstring_view(argv[7]) != L"/Vn" ||
        std::wstring_view(argv[9]) != L"/O3")
        return 2;

    const auto narrowAscii = [](std::wstring_view text) {
        return std::string(text.begin(), text.end()); // Entry points and target profiles are ASCII.
    };
    const auto target = narrowAscii(argv[2]);
    const auto entry = narrowAscii(argv[4]);
    const auto symbol = narrowAscii(argv[8]);
    Microsoft::WRL::ComPtr<ID3DBlob> shader, diagnostics;
    if (FAILED(D3DCompileFromFile(argv[10], nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        entry.c_str(), target.c_str(), D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader, &diagnostics))) {
        if (diagnostics)
            std::cerr.write(static_cast<const char*>(diagnostics->GetBufferPointer()), diagnostics->GetBufferSize());
        return 3;
    }
    std::ofstream header(std::filesystem::path(argv[6]), std::ios::trunc);
    if (!header) return 4;
    header << "const BYTE " << symbol << "[] = {";
    const auto* bytes = static_cast<const unsigned char*>(shader->GetBufferPointer());
    for (std::size_t i = 0; i < shader->GetBufferSize(); ++i)
        header << static_cast<unsigned>(bytes[i]) << ',';
    header << "};\n";
    return header ? 0 : 5;
}
