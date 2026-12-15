#pragma once
#include "rtx_adapter.h"
#include <atomic>
#include <string_view>

namespace media::vlc_video {
// This is the display attached to the playback window, not the default GPU.
// The worker owns neither HWND nor HMONITOR and never destroys either.
struct Display {
    bool hardwareCandidate = false;
    bool superResolution = false;
    bool d3d11Display = false;
};

inline Display display(HWND video) noexcept {
    if (!video || GetSystemMetrics(SM_REMOTESESSION)) return {};
    const auto monitor = MonitorFromWindow(video, MONITOR_DEFAULTTONULL);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor, &info)) return {};
    for (DWORD i = 0; i < 128; ++i) {
        DISPLAY_DEVICEW device{};
        device.cb = sizeof(device);
        if (!EnumDisplayDevicesW(nullptr, i, &device, 0)) break;
        if (_wcsicmp(device.DeviceName, info.szDevice)) continue;
        if (!(device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ||
            (device.StateFlags & (DISPLAY_DEVICE_MIRRORING_DRIVER | DISPLAY_DEVICE_REMOTE))) return {};
        const bool rtxModel = rtx::supportedModel(device.DeviceString);
        return {rtxModel, rtxModel && rtx::driverConsent(device), true};
    }
    return {};
}

// Limit frame parallelism on local Blu-ray transport files. In VLC 3,
// automatic HEVC parallelism reserves two extra pictures per decoder thread.
// Leave other containers, remote and optical paths, and unknown GPUs alone.
// A subsequent software fallback in that same input also inherits this count.
inline bool compactTransport(std::wstring_view path, bool local, Display output) noexcept {
    return local && output.hardwareCandidate && path.size() > 5 &&
           CompareStringOrdinal(path.data()+path.size()-5, 5, L".m2ts", 5, TRUE) == CSTR_EQUAL;
}

// Broadened bounded-memory playback policy across all local hardware-decoded
// media (BUG-001). Preserves full HDR/Dolby Audio accuracy and RTX VSR toggle
// without altering installed VLC preferences or NVIDIA driver settings.
struct MemoryPolicy {
    const char* hwAccel = "--avcodec-hw=any";
    const char* avcodecThreads = nullptr;
    const char* fileCaching = "--file-caching=150";
    const char* networkCaching = "--network-caching=500";
    bool dropLateFrames = true;
    bool skipFrames = true;
};

inline MemoryPolicy memoryPolicy(std::wstring_view path, bool local, bool isDiscOrCapture, Display output) noexcept {
    MemoryPolicy policy{};
    const bool localFile = local && !isDiscOrCapture;
    if (localFile && (output.d3d11Display || output.hardwareCandidate)) {
        policy.hwAccel = "--avcodec-hw=d3d11va";
        policy.avcodecThreads = "--avcodec-threads=1";
        policy.fileCaching = "--file-caching=100";
    } else if (localFile || compactTransport(path, local, output)) {
        policy.avcodecThreads = "--avcodec-threads=2";
    }
    if (isDiscOrCapture) {
        policy.dropLateFrames = false;
        policy.skipFrames = false;
    }
    return policy;
}

// The bundled VLC 3 D3D11 output has no public upscaler getter. A request
// alone never establishes activation. Accept only the pinned module's
// decoder / output reports. A changed or missing report fails closed.
class Evidence {
    enum : unsigned { hardware = 1, nv12 = 2, scaler = 4, failed = 8 };
    std::atomic<unsigned> flags_{};
public:
    void reset() noexcept { flags_.store(0); }
    void observe(std::string_view message) noexcept {
        if (message.starts_with("Using D3D11VA (NVIDIA GeForce RTX ") &&
            message.find("vendor 10de(") != message.npos && message.ends_with(" for hardware decoding"))
            flags_.fetch_or(hardware);
        else if (message.starts_with("Using pixel format VA_NV12 for chroma DX11"))
            flags_.fetch_or(nv12);
        else if (message.starts_with("Using pixel format "))
            flags_.fetch_and(~nv12);
        else if (message.starts_with("Using Super Resolution scaler with "))
            flags_.fetch_or(scaler);
        else if (message.starts_with("Failed to set the NVIDIA video process stream extension") ||
                 message.starts_with("Super Resolution filter not supported") ||
                 message.starts_with("unknown upscale mode"))
            flags_.fetch_or(failed);
    }
    unsigned status(bool requested, bool permitted, unsigned width, unsigned height) const noexcept {
        const auto flags = flags_.load();
        if (!permitted || width > 2560 || height > 2560 || !rtx::supportsSize(width,height) ||
            (flags & (hardware|nv12)) != (hardware|nv12) || (flags & failed)) return 0;
        if (!requested) return rtx::available;
        return rtx::available | rtx::requested | ((flags & scaler) ? rtx::rendererEnabled : 0u);
    }
};
} // namespace media::vlc_video
