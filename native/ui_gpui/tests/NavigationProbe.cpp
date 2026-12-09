// Windows Graphics Capture of a two-DIP stripe in the verified player client.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace capture = winrt::Windows::Graphics::Capture;
namespace graphics = winrt::Windows::Graphics::DirectX;
namespace fs = std::filesystem;

// Public Windows SDK interop interfaces. These definitions avoid conflicting C ABI headers.
struct CaptureItemInterop : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateForWindow(HWND, REFIID, void **) = 0;
};
struct DxgiAccess : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetInterface(REFIID, void **) = 0;
};
extern "C" HRESULT CreateDirect3D11DeviceFromDXGIDevice(IDXGIDevice *, void **);

struct Window {
    RECT client;
    RECT outer;
    RECT visible;
    UINT dpi;
    HMONITOR monitor;
};

long long parseNumber(const wchar_t *text) {
    wchar_t *remainder = nullptr;
    const auto value = std::wcstoll(text, &remainder, 10);
    if (!*text || *remainder)
        throw std::runtime_error("Expected a decimal number");
    return value;
}

void verify(HWND hwnd, DWORD pid, const wchar_t *exe, const wchar_t *title) {
    DWORD actual = 0;
    wchar_t type[128]{};
    wchar_t caption[256]{};
    if (!GetWindowThreadProcessId(hwnd, &actual) || actual != pid || GetAncestor(hwnd, GA_ROOT) != hwnd ||
        !IsWindowVisible(hwnd) || IsIconic(hwnd) || !GetClassNameW(hwnd, type, 128) ||
        std::wstring_view(type) != L"Zed::Window" || !GetWindowTextW(hwnd, caption, 256) ||
        std::wstring_view(caption) != title) {
        throw std::runtime_error("The exact visible player window could not be verified");
    }
    winrt::handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    std::wstring path(32768, L'\0');
    DWORD count = static_cast<DWORD>(path.size());
    if (!process || !QueryFullProcessImageNameW(process.get(), 0, path.data(), &count)) {
        throw std::runtime_error("The player process path could not be verified");
    }
    path.resize(count);
    if (_wcsicmp(path.c_str(), exe) != 0)
        throw std::runtime_error("Player executable path changed");
}

Window geometry(HWND hwnd) {
    Window result{};
    RECT rect{};
    POINT origin{};
    if (!GetClientRect(hwnd, &rect) || !ClientToScreen(hwnd, &origin) ||
        !GetWindowRect(hwnd, &result.outer)) {
        throw std::runtime_error("Window geometry is unavailable");
    }
    result.client = {origin.x, origin.y, origin.x + rect.right, origin.y + rect.bottom};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &result.visible, sizeof(RECT)))) {
        throw std::runtime_error("Visible window bounds are unavailable");
    }
    result.monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL);
    result.dpi = GetDpiForWindow(hwnd);
    return result;
}

struct Display {
    int mode = -1;
    int dxgiBits = -1;
    int dxgiColorSpace = -1;
    long long whiteLevel = -1;
};

Display displayFor(HMONITOR monitor) {
    Display result;
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor, &info))
        return result;

    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) == ERROR_SUCCESS) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(),
                               nullptr) == ERROR_SUCCESS) {
            paths.resize(pathCount);
            for (const auto &path : paths) {
                const auto &source = path.sourceInfo;
                DISPLAYCONFIG_SOURCE_DEVICE_NAME sourceName{};
                sourceName.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(sourceName),
                                     source.adapterId, source.id};
                if (DisplayConfigGetDeviceInfo(&sourceName.header) != ERROR_SUCCESS ||
                    _wcsicmp(sourceName.viewGdiDeviceName, info.szDevice) != 0)
                    continue;
                const auto &target = path.targetInfo;
                DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 color{};
                color.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2, sizeof(color),
                                target.adapterId, target.id};
                if (DisplayConfigGetDeviceInfo(&color.header) == ERROR_SUCCESS) {
                    result.mode = static_cast<int>(color.activeColorMode);
                } else {
                    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO legacy{};
                    legacy.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, sizeof(legacy),
                                     target.adapterId, target.id};
                    if (DisplayConfigGetDeviceInfo(&legacy.header) == ERROR_SUCCESS) {
                        if (!legacy.advancedColorEnabled)
                            result.mode = 0;
                    }
                }
                DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
                white.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(white),
                                target.adapterId, target.id};
                if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS && white.SDRWhiteLevel > 0) {
                    result.whiteLevel = white.SDRWhiteLevel;
                }
                break;
            }
        }
    }
    winrt::com_ptr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), factory.put_void())))
        return result;
    for (UINT index = 0;; ++index) {
        winrt::com_ptr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(index, adapter.put())))
            break;
        for (UINT number = 0;; ++number) {
            winrt::com_ptr<IDXGIOutput> output;
            if (FAILED(adapter->EnumOutputs(number, output.put())))
                break;
            auto output6 = output.try_as<IDXGIOutput6>();
            DXGI_OUTPUT_DESC1 desc{};
            if (output6 && SUCCEEDED(output6->GetDesc1(&desc)) && desc.Monitor == monitor) {
                result.dxgiBits = static_cast<int>(desc.BitsPerColor);
                result.dxgiColorSpace = static_cast<int>(desc.ColorSpace);
                if (result.mode == -1 && desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
                    result.mode = 2;
                }
                return result;
            }
        }
    }
    return result;
}

float half(std::uint16_t raw) {
    const int power = (raw >> 10) & 31;
    const int mantissa = raw & 1023;
    if (power == 31)
        return std::numeric_limits<float>::quiet_NaN();
    const float value = power ? std::ldexp(static_cast<float>(1024 + mantissa), power - 25)
                              : std::ldexp(static_cast<float>(mantissa), -24);
    return raw & 0x8000 ? -value : value;
}

using Clock = std::chrono::steady_clock;
using Tick = std::int64_t;
Tick qpc() {
    LARGE_INTEGER v{};
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}
int wmain(int argc, wchar_t **argv) try {
    if (!SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        return 2;
    if (argc == 8 && std::wcscmp(argv[1], L"resize") == 0) {
        const auto pid = static_cast<DWORD>(parseNumber(argv[2]));
        const auto hwnd = reinterpret_cast<HWND>(parseNumber(argv[3]));
        verify(hwnd, pid, argv[4], argv[5]);
        const auto w = parseNumber(argv[6]), h = parseNumber(argv[7]);
        if (w < 390 || w > 8192 || h < 116 || h > 4320)
            return 2;
        const auto g = geometry(hwnd);
        const auto cx = (g.outer.right - g.outer.left) - (g.client.right - g.client.left);
        const auto cy = (g.outer.bottom - g.outer.top) - (g.client.bottom - g.client.top);
        if (!SetWindowPos(hwnd, nullptr, 0, 0, int(w) + cx, int(h) + cy,
                          SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER))
            throw std::runtime_error("Cannot resize the isolated player");
        for (int i = 0; i < 100; ++i) {
            verify(hwnd, pid, argv[4], argv[5]);
            const auto changed = geometry(hwnd);
            if (changed.client.right - changed.client.left == w &&
                changed.client.bottom - changed.client.top == h)
                return 0;
            Sleep(10);
        }
        throw std::runtime_error("Requested client dimensions were not observed");
    }
    if (argc != 9)
        return 2;
    DWORD pid = static_cast<DWORD>(parseNumber(argv[1]));
    HWND hwnd = reinterpret_cast<HWND>(parseNumber(argv[2]));
    verify(hwnd, pid, argv[3], argv[4]);
    const auto window = geometry(hwnd);
    fs::path dir = argv[5];
    const int x = int(parseNumber(argv[6])), y = int(parseNumber(argv[7])),
              length = int(parseNumber(argv[8]));
    const int width = window.client.right - window.client.left,
              height = window.client.bottom - window.client.top;
    const int stripWidth = std::max(1, int(std::lround(2 * window.dpi / 96.0)));
    if (x < 0 || y < 0 || x + stripWidth > width || length < 32 || length > 2160 || y + length > height ||
        !fs::is_directory(dir) || fs::exists(dir / L"segments.csv"))
        return 2;
    std::ofstream metrics(dir / L"segments.csv");
    metrics << "frame,stamp100ns,readQpc,y0,y1,groups,pixels\n";
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    const auto output = displayFor(window.monitor);
    constexpr GUID ci{0x3628e81b, 0x3cac, 0x4c60, {0xb7, 0xf4, 0x23, 0xce, 0x0e, 0x0c, 0x33, 0x56}};
    // Published capture and surface interop IIDs from the Windows SDK.
    constexpr GUID surfaceId{0xa9b3d012, 0x3df2, 0x4ee3, {0xb8, 0xd1, 0x86, 0x95, 0xf4, 0x57, 0xd3, 0xc1}};
    auto factory = winrt::get_activation_factory<capture::GraphicsCaptureItem>();
    winrt::com_ptr<CaptureItemInterop> binder;
    winrt::check_hresult(factory.as<IUnknown>()->QueryInterface(ci, binder.put_void()));
    capture::GraphicsCaptureItem item{nullptr};
    winrt::check_hresult(
        binder->CreateForWindow(hwnd, winrt::guid_of<capture::IGraphicsCaptureItem>(), winrt::put_abi(item)));
    winrt::com_ptr<ID3D11Device> device;
    winrt::com_ptr<ID3D11DeviceContext> ctx;
    winrt::check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                           D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                           device.put(), nullptr, ctx.put()));
    winrt::Windows::Foundation::IInspectable wrapped{nullptr};
    winrt::check_hresult(
        CreateDirect3D11DeviceFromDXGIDevice(device.as<IDXGIDevice>().get(), winrt::put_abi(wrapped)));
    auto pool = capture::Direct3D11CaptureFramePool::CreateFreeThreaded(
        wrapped.as<graphics::Direct3D11::IDirect3DDevice>(), graphics::DirectXPixelFormat::R16G16B16A16Float,
        4, item.Size());
    auto session = pool.CreateCaptureSession(item);
    session.IsCursorCaptureEnabled(false);
    session.IsBorderRequired(false);
    Tick minUpdate = -1;
    if (auto timing = session.try_as<capture::IGraphicsCaptureSession5>()) {
        try {
            timing.MinUpdateInterval(std::chrono::milliseconds(1));
            minUpdate = timing.MinUpdateInterval().count();
        } catch (const winrt::hresult_error &) {
        }
    }
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = stripWidth;
    sd.Height = length;
    sd.MipLevels = sd.ArraySize = sd.SampleDesc.Count = 1;
    sd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    winrt::com_ptr<ID3D11Texture2D> staging;
    winrt::check_hresult(device->CreateTexture2D(&sd, nullptr, staging.put()));
    LARGE_INTEGER hz{};
    QueryPerformanceFrequency(&hz);
    std::ofstream info(dir / L"capture.csv");
    info << "pid,hwnd,frequency,clientX,clientY,width,height,dpi,dxgiFormat,outputColorSpace,outputBits,"
            "hdrMode,sdrWhiteLevel,minUpdate100ns\n"
         << pid << ',' << reinterpret_cast<uintptr_t>(hwnd) << ',' << hz.QuadPart << ',' << window.client.left
         << ',' << window.client.top << ',' << width << ',' << height << ',' << window.dpi << ',' << sd.Format
         << ',' << output.dxgiColorSpace << ',' << output.dxgiBits << ',' << output.mode << ','
         << output.whiteLevel << ',' << minUpdate << std::endl;
    if (!info)
        throw std::runtime_error("Cannot write capture identity");
    session.StartCapture();
    const auto limit = Clock::now() + std::chrono::seconds(17);
    unsigned n = 0;
    while (Clock::now() < limit && !fs::exists(dir / L"stop")) {
        auto frame = pool.TryGetNextFrame();
        if (!frame) {
            Sleep(1);
            continue;
        }
        auto read = qpc();
        verify(hwnd, pid, argv[3], argv[4]);
        const auto g = geometry(hwnd);
        if (!EqualRect(&g.client, &window.client) || g.dpi != window.dpi || g.monitor != window.monitor)
            throw std::runtime_error("Client moved during transition");
        const auto size = frame.ContentSize();
        int ox = 0, oy = 0;
        if (size.Width != width || size.Height != height) {
            RECT basis = g.visible;
            if (size.Width != basis.right - basis.left || size.Height != basis.bottom - basis.top)
                basis = g.outer;
            if (size.Width != basis.right - basis.left || size.Height != basis.bottom - basis.top)
                throw std::runtime_error("Unresolved WGC bounds");
            ox = g.client.left - basis.left;
            oy = g.client.top - basis.top;
        }
        if (ox < 0 || oy < 0 || ox + width > size.Width || oy + height > size.Height)
            throw std::runtime_error("Client clipped by WGC");
        winrt::com_ptr<DxgiAccess> access;
        winrt::check_hresult(frame.Surface().as<IUnknown>()->QueryInterface(surfaceId, access.put_void()));
        winrt::com_ptr<ID3D11Texture2D> src;
        winrt::check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D), src.put_void()));
        D3D11_TEXTURE2D_DESC actual{};
        src->GetDesc(&actual);
        if (actual.Format != sd.Format || actual.Width < UINT(ox + width) ||
            actual.Height < UINT(oy + height))
            throw std::runtime_error("Capture texture is not the expected FP16 extent");
        D3D11_BOX box{UINT(ox + x), UINT(oy + y), 0, UINT(ox + x + stripWidth), UINT(oy + y + length), 1};
        ctx->CopySubresourceRegion(staging.get(), 0, 0, 0, 0, src.get(), 0, &box);
        auto stamp = frame.SystemRelativeTime().count();
        D3D11_MAPPED_SUBRESOURCE map{};
        winrt::check_hresult(ctx->Map(staging.get(), 0, D3D11_MAP_READ, 0, &map));
        int top = -1, bottom = -1, groups = 0, pixels = 0;
        bool previous = false;
        for (int row = 0; row < length; ++row) {
            auto data = reinterpret_cast<const std::uint16_t *>(static_cast<const BYTE *>(map.pData) +
                                                                row * map.RowPitch);
            bool found = false;
            for (int col = 0; col < stripWidth; ++col) {
                const auto *p = data + col * 4;
                float r = half(p[0]), g = half(p[1]), b = half(p[2]);
                if (r > 0.12f && r > 1.7f * g && g > 1.25f * b) {
                    found = true;
                    ++pixels;
                }
            }
            if (found) {
                if (!previous)
                    ++groups;
                if (top < 0)
                    top = row + y;
                bottom = row + y;
            }
            previous = found;
        }
        ctx->Unmap(staging.get(), 0);
        metrics << n << ',' << stamp << ',' << read << ',' << top << ',' << bottom << ',' << groups << ','
                << pixels << '\n';
        if (!n) {
            std::ofstream armed(dir / L"armed");
            armed << stamp;
            armed.close();
        }
        if (++n > 3000)
            throw std::runtime_error("Capture frame bound exceeded");
    }
    session.Close();
    pool.Close();
    return n && fs::exists(dir / L"stop") ? 0 : 6;
} catch (const winrt::hresult_error &e) {
    std::cerr << std::hex << e.code().value << ' ' << winrt::to_string(e.message()) << '\n';
    return 4;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 5;
}
