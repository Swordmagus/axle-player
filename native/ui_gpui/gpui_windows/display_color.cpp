// SPDX-License-Identifier: Apache-2.0
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define NTDDI_VERSION NTDDI_WIN11_GA
#include <windows.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

// Pass only plain numeric fields over the Rust ABI. Unknown values are -1.
struct OutputColor {
    int dxgi_space, bits, hdr_supported, hdr_active, sdr_white, max_nits, high_contrast;
};

template<class T>
struct Buffer {
    T* data;
    Buffer(const Buffer&)=delete;
    Buffer& operator=(const Buffer&)=delete;
    explicit Buffer(UINT32 count) : data(static_cast<T*>(
        HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, static_cast<SIZE_T>(count)*sizeof(T)))) {}
    ~Buffer() { if (data) HeapFree(GetProcessHeap(), 0, data); }
};

static void read_display_config(const WCHAR* gdi_name, OutputColor& out) {
    for (int attempt=0; attempt<3; ++attempt) {
        UINT32 paths{}, modes{};
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes)!=ERROR_SUCCESS ||
            !paths || !modes) return;
        Buffer<DISPLAYCONFIG_PATH_INFO> path(paths);
        Buffer<DISPLAYCONFIG_MODE_INFO> mode(modes);
        if (!path.data || !mode.data) return;
        const LONG status=QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path.data,
                                             &modes, mode.data, nullptr);
        if (status==ERROR_INSUFFICIENT_BUFFER) continue;
        if (status!=ERROR_SUCCESS) return;
        const DISPLAYCONFIG_PATH_TARGET_INFO* match{};
        for (UINT32 i=0; i<paths; ++i) {
            auto& source=path.data[i].sourceInfo;
            DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
            name.header={DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,sizeof(name),source.adapterId,source.id};
            if (DisplayConfigGetDeviceInfo(&name.header)!=ERROR_SUCCESS ||
                lstrcmpiW(name.viewGdiDeviceName,gdi_name)!=0) continue;
            // A cloned GDI source can describe different physical white levels.
            if (match) return;
            match=&path.data[i].targetInfo;
        }
        if (!match) return;
        DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
        white.header={DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL,sizeof(white),match->adapterId,match->id};
        if (DisplayConfigGetDeviceInfo(&white.header)==ERROR_SUCCESS && white.SDRWhiteLevel>=1000 &&
            white.SDRWhiteLevel<=125000)
            out.sdr_white=static_cast<int>(white.SDRWhiteLevel); // 1000 means 80 cd/m².
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 hdr{};
        hdr.header={DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2,sizeof(hdr),match->adapterId,match->id};
        if (DisplayConfigGetDeviceInfo(&hdr.header)==ERROR_SUCCESS) {
            out.hdr_supported=hdr.highDynamicRangeSupported;
            out.hdr_active=(hdr.activeColorMode==DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR);
        } else {
            // Older Windows reports advanced color, which can also mean WCG.
            // Only an active PQ output establishes HDR here.
            DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO legacy{};
            legacy.header={DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO,sizeof(legacy),match->adapterId,match->id};
            if (DisplayConfigGetDeviceInfo(&legacy.header)==ERROR_SUCCESS && out.dxgi_space>=0) {
                out.hdr_active=legacy.advancedColorEnabled &&
                    out.dxgi_space==DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                if (out.hdr_active) out.hdr_supported=1;
                if (!legacy.advancedColorSupported) out.hdr_supported=0;
            }
        }
        return;
    }
}

extern "C" void gpui_query_output_color(HMONITOR monitor, OutputColor* result) {
    if (!result) return;
    *result={-1,-1,-1,-1,-1,-1,-1};
    HIGHCONTRASTW contrast{sizeof(HIGHCONTRASTW),0,nullptr};
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(contrast),&contrast,0))
        result->high_contrast=(contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
    MONITORINFOEXW info{}; info.cbSize=sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor,&info)) return;
    ComPtr<IDXGIFactory1> factory;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        for (UINT i=0;;++i) {
            ComPtr<IDXGIAdapter1> adapter;
            if (FAILED(factory->EnumAdapters1(i,&adapter))) break;
            for (UINT j=0;;++j) {
                ComPtr<IDXGIOutput> output;
                if (FAILED(adapter->EnumOutputs(j,&output))) break;
                ComPtr<IDXGIOutput6> advanced;
                DXGI_OUTPUT_DESC1 desc{};
                if (FAILED(output.As(&advanced)) || FAILED(advanced->GetDesc1(&desc)) ||
                    desc.Monitor!=monitor) continue;
                result->dxgi_space=desc.ColorSpace;
                result->bits=static_cast<int>(desc.BitsPerColor);
                if (desc.MaxLuminance>0) result->max_nits=static_cast<int>(desc.MaxLuminance+0.5f);
                read_display_config(info.szDevice,*result);
                return;
            }
        }
    }
    read_display_config(info.szDevice,*result);
}
