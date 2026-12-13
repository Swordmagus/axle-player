#pragma once
#include <windows.h>
#include <dxgi.h>
#include <cstdint>
#include <iterator>
#include <memory>
#include <string_view>

namespace media::rtx {
inline constexpr std::uint32_t available = 1;
inline constexpr std::uint32_t requested = 2;
inline constexpr std::uint32_t rendererEnabled = 4;

inline constexpr bool supportsSize(long width, long height) noexcept {
    return width > 0 && height > 0 &&
           ((width <= 2560 && height <= 1440) || (width <= 1440 && height <= 2560));
}

// Undocumented driver preference, not a vendor capability API. In particular
// missing, unknown or differently typed values never imply permission.
inline constexpr bool enabled(DWORD type, DWORD bytes, DWORD value) noexcept {
    return type == REG_DWORD && bytes == sizeof(DWORD) && value >= 1 && value <= 5;
}

inline constexpr bool supportedModel(std::wstring_view name) noexcept {
    constexpr std::wstring_view prefix = L"NVIDIA GeForce RTX ";
    if (!name.starts_with(prefix)) return false;
    name.remove_prefix(prefix.size());
    return name.size() >= 4 && name[0] >= L'2' && name[0] <= L'5' && name[1] == L'0' &&
           name[2] >= L'0' && name[2] <= L'9' && name[3] >= L'0' && name[3] <= L'9' &&
           (name.size() == 4 || name[4] == L' ');
}

inline bool driverConsent(const DISPLAY_DEVICEW& display) noexcept {
    // This mapping is conventional, not guaranteed by DISPLAY_DEVICE.
    // Restrict it to an adapter under Control\Video and an exact GUID/slot.
    constexpr std::wstring_view root = LR"(\Registry\Machine\)";
    constexpr std::wstring_view prefix = LR"(\Registry\Machine\System\CurrentControlSet\Control\Video\)";
    const auto key = display.DeviceKey;
    const auto length = wcsnlen(key, std::size(display.DeviceKey));
    if (length != prefix.size() + 43 || _wcsnicmp(key, prefix.data(), prefix.size())) return false;
    const std::wstring_view tail(key + prefix.size(), 43);
    if (tail[0] != L'{' || tail[37] != L'}' || tail[38] != L'\\') return false;
    for (std::size_t i = 1; i < 37; ++i) {
        if (i == 9 || i == 14 || i == 19 || i == 24) {
            if (tail[i] != L'-') return false;
        } else if (std::wstring_view(L"0123456789abcdefABCDEF").find(tail[i]) == std::wstring_view::npos) {
            return false;
        }
    }
    if (tail.substr(39).find_first_not_of(L"0123456789") != std::wstring_view::npos) return false;
    DWORD type{}, bytes = sizeof(DWORD), value{};
    return RegGetValueW(HKEY_LOCAL_MACHINE, key + root.size(), L"_User_Global_VAL_SuperResolution",
                        RRF_RT_REG_DWORD | RRF_NOEXPAND, &type, &value, &bytes) == ERROR_SUCCESS &&
           enabled(type, bytes, value);
}

namespace detail {
struct Release {
    void operator()(IUnknown* p) const noexcept { p->Release(); }
};
template<class T> using Owned = std::unique_ptr<T, Release>;
}

// Only the native D3D11 connection shares LAV's device with MPCVR. Check
// the renderer's adapter index, active decoder name and actual player output
// as one observation. Ambiguous duplicate GPU models fail closed.
inline bool outputMatches(IDXGIFactory1& factory, UINT index, HMONITOR monitor,
                          std::wstring_view device) noexcept {
    if (!monitor || !supportedModel(device)) return false;
    bool matched = false;
    for (UINT i = 0; i < 32; ++i) {
        IDXGIAdapter1* raw = nullptr;
        const auto hr = factory.EnumAdapters1(i, &raw);
        detail::Owned<IDXGIAdapter1> adapter(raw);
        if (hr == DXGI_ERROR_NOT_FOUND) return matched && factory.IsCurrent();
        if (FAILED(hr) || !adapter) return false;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc))) return false;
        if (device != desc.Description) continue;
        if (i != index || desc.VendorId != 0x10de ||
            (desc.Flags & (DXGI_ADAPTER_FLAG_SOFTWARE | DXGI_ADAPTER_FLAG_REMOTE))) return false;
        for (UINT j = 0; j < 32; ++j) {
            IDXGIOutput* output = nullptr;
            const auto status = adapter->EnumOutputs(j, &output);
            detail::Owned<IDXGIOutput> out(output);
            if (status == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC view{};
            if (FAILED(status) || !out || FAILED(out->GetDesc(&view))) return false;
            if (!view.AttachedToDesktop || view.Monitor != monitor) continue;
            DISPLAY_DEVICEW display{};
            display.cb = sizeof(display);
            for (DWORD n = 0; n < 128 && EnumDisplayDevicesW(nullptr, n, &display, 0); ++n) {
                if (_wcsicmp(display.DeviceName, view.DeviceName)) continue;
                if (matched || !(display.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ||
                    (display.StateFlags & (DISPLAY_DEVICE_MIRRORING_DRIVER | DISPLAY_DEVICE_REMOTE)) ||
                    device != display.DeviceString || !driverConsent(display)) return false;
                matched = true;
            }
        }
    }
    return false;
}

// Own at most one factory per graph. Recreate on display topology changes,
// and release the factory before dropping the system module reference.
class Output {
    struct Unload {
        void operator()(HMODULE module) const noexcept { FreeLibrary(module); }
    };
    std::unique_ptr<std::remove_pointer_t<HMODULE>, Unload> module_;
    detail::Owned<IDXGIFactory1> factory_;

public:
    bool permitted(HWND player, UINT adapter, std::wstring_view device) noexcept {
        DWORD pid{};
        if (!player || GetSystemMetrics(SM_REMOTESESSION) ||
            !GetWindowThreadProcessId(player, &pid) || pid != GetCurrentProcessId() ||
            !supportedModel(device)) return false;
        const auto monitor = MonitorFromWindow(player, MONITOR_DEFAULTTONULL);
        if (!monitor) return false;
        if (!factory_ || !factory_->IsCurrent()) {
            factory_.reset();
            if (!module_) module_.reset(LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
            if (!module_) return false;
            const auto create = reinterpret_cast<decltype(&CreateDXGIFactory1)>(
                GetProcAddress(module_.get(), "CreateDXGIFactory1"));
            IDXGIFactory1* raw = nullptr;
            if (!create || FAILED(create(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&raw))) || !raw)
                return false;
            factory_.reset(raw);
        }
        return outputMatches(*factory_, adapter, monitor, device);
    }
};
} // namespace media::rtx
