#pragma once
#include "win32_handle.h"
#include <dxgi.h>
#include <cstdint>
#include <iterator>
#include <memory>
#include <string>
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
// Strictly read-only: the player NEVER modifies NVIDIA driver settings.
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
inline win32::ComPtr<IDXGIFactory1> createDxgiFactory(win32::UniqueModule& module) noexcept {
    if (!module) {
        module.reset(LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
    }
    if (!module) return {};
    using CreateFactoryFn = HRESULT(WINAPI*)(REFIID, void**);
    const auto create = module.proc<CreateFactoryFn>("CreateDXGIFactory1");
    if (!create) return {};
    void* raw = nullptr;
    if (FAILED(create(__uuidof(IDXGIFactory1), &raw)) || !raw) return {};
    return win32::ComPtr<IDXGIFactory1>::attach(static_cast<IDXGIFactory1*>(raw));
}
} // namespace detail

// Only the native D3D11 connection shares LAV's device with MPCVR. Check
// the renderer's adapter index, active decoder name and actual player output
// as one observation. Ambiguous duplicate GPU models fail closed.
inline bool outputMatches(IDXGIFactory1& factory, UINT index, HMONITOR monitor,
                          std::wstring_view device) noexcept {
    if (!monitor || !supportedModel(device)) return false;
    bool matched = false;
    for (UINT i = 0; i < 32; ++i) {
        win32::ComPtr<IDXGIAdapter1> adapter;
        const auto hr = factory.EnumAdapters1(i, adapter.put());
        if (hr == DXGI_ERROR_NOT_FOUND) return matched && factory.IsCurrent();
        if (FAILED(hr) || !adapter) return false;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc))) return false;
        if (device != desc.Description) continue;
        if (i != index || desc.VendorId != 0x10de ||
            (desc.Flags & (DXGI_ADAPTER_FLAG_SOFTWARE | DXGI_ADAPTER_FLAG_REMOTE))) return false;
        for (UINT j = 0; j < 32; ++j) {
            win32::ComPtr<IDXGIOutput> out;
            const auto status = adapter->EnumOutputs(j, out.put());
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

// Unified read-only RTX VSR capability snapshot shared by MpcNative, Vlc, and Mpv.
struct MonitorEligibility {
    bool supportedGpu{};
    bool driverVsrEnabled{};
    UINT adapterIndex{};
    std::wstring adapterName;
};

// Queries the physical adapter backing `monitor` using DXGI + EnumDisplayDevicesW.
// Fails closed on remote sessions, software adapters, non-RTX GPUs, or disabled driver VSR.
inline MonitorEligibility queryMonitor(HMONITOR monitor) noexcept {
    MonitorEligibility result{};
    if (!monitor || GetSystemMetrics(SM_REMOTESESSION)) return result;
    win32::UniqueModule dxgiModule;
    auto factory = detail::createDxgiFactory(dxgiModule);
    if (!factory) return result;
    for (UINT i = 0; i < 32; ++i) {
        win32::ComPtr<IDXGIAdapter1> adapter;
        const auto hr = factory->EnumAdapters1(i, adapter.put());
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        if (FAILED(hr) || !adapter) return {};
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc))) continue;
        if (desc.VendorId != 0x10de ||
            (desc.Flags & (DXGI_ADAPTER_FLAG_SOFTWARE | DXGI_ADAPTER_FLAG_REMOTE))) continue;
        const std::wstring_view model(desc.Description);
        if (!supportedModel(model)) continue;
        for (UINT j = 0; j < 32; ++j) {
            win32::ComPtr<IDXGIOutput> out;
            const auto status = adapter->EnumOutputs(j, out.put());
            if (status == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC view{};
            if (FAILED(status) || !out || FAILED(out->GetDesc(&view))) continue;
            if (!view.AttachedToDesktop || view.Monitor != monitor) continue;
            DISPLAY_DEVICEW display{};
            display.cb = sizeof(display);
            for (DWORD n = 0; n < 128 && EnumDisplayDevicesW(nullptr, n, &display, 0); ++n) {
                if (_wcsicmp(display.DeviceName, view.DeviceName)) continue;
                if (!(display.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ||
                    (display.StateFlags & (DISPLAY_DEVICE_MIRRORING_DRIVER | DISPLAY_DEVICE_REMOTE)) ||
                    model != display.DeviceString) return {};
                result.supportedGpu = true;
                result.driverVsrEnabled = driverConsent(display);
                result.adapterIndex = i;
                try { result.adapterName.assign(model); } catch (...) {}
                return result;
            }
        }
    }
    return result;
}

inline MonitorEligibility queryWindow(HWND window) noexcept {
    if (!window || GetSystemMetrics(SM_REMOTESESSION)) return {};
    const auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    if (!monitor) return {};
    return queryMonitor(monitor);
}

// Single truthful read-only check shared by MpcNative, Vlc, and Mpv.
// If `window` is supplied, validates the exact monitor/GPU hosting `window`.
// Otherwise checks whether any attached local RTX display has driver VSR enabled.
inline bool driverEnabled(HWND window = nullptr) noexcept {
    if (GetSystemMetrics(SM_REMOTESESSION)) return false;
    if (window) {
        const auto info = queryWindow(window);
        return info.supportedGpu && info.driverVsrEnabled;
    }
    DISPLAY_DEVICEW display{};
    display.cb = sizeof(display);
    for (DWORD n = 0; n < 128 && EnumDisplayDevicesW(nullptr, n, &display, 0); ++n) {
        if (!(display.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ||
            (display.StateFlags & (DISPLAY_DEVICE_MIRRORING_DRIVER | DISPLAY_DEVICE_REMOTE))) continue;
        if (supportedModel(display.DeviceString) && driverConsent(display)) return true;
    }
    return false;
}

// Full window + dimension eligibility check for toggle-only RTX VSR.
inline bool eligibleForWindow(HWND window, long width, long height) noexcept {
    return supportsSize(width, height) && driverEnabled(window);
}

// Own at most one factory per graph. Recreate on display topology changes,
// and release the factory before dropping the system module reference.
class Output {
    win32::UniqueModule module_;
    win32::ComPtr<IDXGIFactory1> factory_;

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
            factory_ = detail::createDxgiFactory(module_);
            if (!factory_) return false;
        }
        return outputMatches(*factory_, adapter, monitor, device);
    }

    // Convenience check for backends (such as libmpv) that query the active
    // window's monitor adapter directly without a COM renderer adapter index.
    MonitorEligibility inspectWindow(HWND player) noexcept {
        DWORD pid{};
        if (!player || GetSystemMetrics(SM_REMOTESESSION) ||
            !GetWindowThreadProcessId(player, &pid) || pid != GetCurrentProcessId()) return {};
        const auto monitor = MonitorFromWindow(player, MONITOR_DEFAULTTONULL);
        if (!monitor) return {};
        return queryMonitor(monitor);
    }
};
} // namespace media::rtx
