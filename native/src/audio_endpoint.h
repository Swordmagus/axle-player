#pragma once
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <memory>
#include <initializer_list>

namespace media::audio_endpoint {
namespace detail {
struct Release {
    template <typename T> void operator()(T *p) const noexcept { p->Release(); }
};
template <typename T> using DevicePtr = std::unique_ptr<T, Release>;

inline bool headset(IMMDevice *device) noexcept {
    IPropertyStore *raw = nullptr;
    if (FAILED(device->OpenPropertyStore(STGM_READ, &raw)) || !raw) return false;
    DevicePtr<IPropertyStore> props(raw);
    PROPVARIANT kind{};
    // PKEY_AudioEndpoint_FormFactor from mmdeviceapi.h. The MinGW uuid
    // import library does not supply storage for this property key.
    constexpr PROPERTYKEY formFactor{{0x1da5d803, 0xd492, 0x4edd,
        {0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e}}, 0};
    const HRESULT status = props->GetValue(formFactor, &kind);
    const bool found = SUCCEEDED(status) && kind.vt == VT_UI4 &&
        (kind.ulVal == Headphones || kind.ulVal == Headset);
    PropVariantClear(&kind);
    return found;
}
}

// Query the shared format only. A missing device or a role with more than two
// channels must retain the renderer's native negotiation. Caller owns COM.
inline bool stereoDefaults(bool headphonesOnly = false) noexcept {
    IMMDeviceEnumerator *raw = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&raw))) || !raw) return false;
    detail::DevicePtr<IMMDeviceEnumerator> devices(raw);
    for (auto role : {eConsole, eMultimedia}) {
        IMMDevice *dev = nullptr;
        if (FAILED(devices->GetDefaultAudioEndpoint(eRender, role, &dev)) || !dev) return false;
        detail::DevicePtr<IMMDevice> device(dev);
        if (headphonesOnly && !detail::headset(dev)) return false;
        IAudioClient *client = nullptr;
        if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr,
                                    reinterpret_cast<void **>(&client))) || !client) return false;
        detail::DevicePtr<IAudioClient> owner(client);
        WAVEFORMATEX *format = nullptr;
        if (FAILED(client->GetMixFormat(&format)) || !format) return false;
        const auto channels = format->nChannels;
        CoTaskMemFree(format);
        if (channels != 2) return false;
    }
    return true;
}

// LibVLC starts on its own opening thread. Balance even an S_FALSE result.
inline bool stereoHeadphones() noexcept {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE) return false;
    const bool matched = stereoDefaults(true);
    if (SUCCEEDED(init)) CoUninitialize();
    return matched;
}
}
