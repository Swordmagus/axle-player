#pragma once
#include <dxgi1_3.h>
#include "mpc_backend_composition.h"
#include "composition-color.h"

// The existing MPC processing sequence draws directly into one selected target.
// The native swap chain remains available for unsupported formats and settings.
class MpcCompositionOutput {
    HWND window_{};
    HANDLE surface_{}, ready_{};
    volatile LONG* extent_{};
    CComPtr<IDXGISwapChain1> chain_;
    CComPtr<IDXGISwapChain4> colorChain_;
    MpcCompositionColor color_;
    DXGI_FORMAT format_{DXGI_FORMAT_UNKNOWN};
    UINT width_{}, height_{};
    DWORD published_{}, preferred_{};
    ULONGLONG retryAt_{};
    HWND noticeHost_{};
    DWORD noticePid_{};

    void notifyShell() const {
        static const UINT message = RegisterWindowMessageW(L"MediaPlayer.CompositionChanged.v1");
        if (!message || !media::mpc_composition::ownedBy(noticeHost_, noticePid_)) return;
        const HWND shell = GetAncestor(noticeHost_, GA_ROOT);
        if (media::mpc_composition::ownedBy(shell, noticePid_)) PostMessageW(shell, message, 0, 0);
    }

    void setPreferred(DWORD size) {
        if (size == preferred_) return;
        if (!size) RemovePropW(window_, media::mpc_composition::preferredSizeProperty);
        else if (!SetPropW(window_, media::mpc_composition::preferredSizeProperty,
                           reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(size)))) return;
        preferred_ = size;
    }
    bool attach(HWND renderer) {
        if (window_ != renderer) {
            detach();
            const HWND frame = GetAncestor(renderer, GA_ROOT);
            if (!media::mpc_composition::ownedBy(frame, GetCurrentProcessId())) return false;
            const HANDLE section = GetPropW(frame, media::mpc_composition::extentProperty);
            const HANDLE surface = GetPropW(frame, media::mpc_composition::surfaceProperty);
            const HANDLE ready = GetPropW(frame, media::mpc_composition::readyProperty);
            if (!surface || !ready || !section) return false;
            extent_ = static_cast<volatile LONG*>(MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, sizeof(LONG)));
            if (!extent_) return false;
            surface_ = surface;
            ready_ = ready;
            GetWindowThreadProcessId(GetWindow(frame, GW_OWNER), &noticePid_);
            noticeHost_ = reinterpret_cast<HWND>(GetPropW(frame, media::mpc_composition::noticeHostProperty));
            window_ = renderer;
        }
        return extent_ != nullptr;
    }

public:
    ~MpcCompositionOutput() { detach(); }
    void withdraw() {
        if (published_) {
            ResetEvent(ready_);
            InterlockedExchange(extent_, 0);
            published_ = 0;
            notifyShell();
        }
    }
    void detach() {
        withdraw();
        setPreferred(0);
        colorChain_.Release();
        chain_.Release();
        color_ = {};
        if (extent_) UnmapViewOfFile(const_cast<LONG*>(extent_));
        extent_ = nullptr;
        surface_ = ready_ = nullptr;
        window_ = nullptr;
        noticeHost_ = nullptr;
        noticePid_ = 0;
        width_ = height_ = 0;
        retryAt_ = 0;
    }
    void block() {
        withdraw();
        colorChain_.Release();
        chain_.Release();
        color_ = {};
        width_ = height_ = 0;
        retryAt_ = GetTickCount64() + 1000;
    }

    IDXGISwapChain1* target(HWND renderer, bool supported, UINT displayW, UINT displayH,
                            const RECT& viewport, const RECT& picture, IDXGIFactory2* factory, ID3D11Device* device,
                            DXGI_FORMAT format) {
        if (!supported || !displayW || displayW > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
            !displayH || displayH > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) {
            withdraw();
            setPreferred(0);
            return nullptr;
        }
        if (!attach(renderer)) return nullptr;
        setPreferred((displayW << 16) | displayH);
        const LONG w = viewport.right - viewport.left, h = viewport.bottom - viewport.top;
        const LONGLONG aspectError = LONGLONG(w) * displayH - LONGLONG(h) * displayW;
        if (w < 8 || h < 8 || llabs(aspectError) > (std::max)(displayW, displayH) ||
            abs(picture.left) > 1 || abs(picture.top) > 1 ||
            abs(picture.right - w) > 1 || abs(picture.bottom - h) > 1) {
            withdraw();
            return nullptr;
        }
        if (GetTickCount64() < retryAt_) return nullptr;
        if (chain_ && (width_ != UINT(w) || height_ != UINT(h) || format_ != format)) {
            CComPtr<ID3D11DeviceContext> context;
            device->GetImmediateContext(&context);
            context->OMSetRenderTargets(0, nullptr, nullptr);
            context->Flush();
            if (FAILED(chain_->ResizeBuffers(0, w, h, format, 0))) {
                block();
                return nullptr;
            }
            color_.afterResize();
        }
        if (!chain_) {
            CComQIPtr<IDXGIFactoryMedia> mediaFactory(factory);
            DXGI_SWAP_CHAIN_DESC1 desc{};
            desc.Width = w;
            desc.Height = h;
            desc.Format = format;
            desc.SampleDesc.Count = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.BufferCount = 2;
            desc.Scaling = DXGI_SCALING_STRETCH;
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
            if (!mediaFactory || FAILED(mediaFactory->CreateSwapChainForCompositionSurfaceHandle(
                    device, surface_, &desc, nullptr, &chain_))) {
                block();
                return nullptr;
            }
            chain_->QueryInterface(IID_PPV_ARGS(&colorChain_));
        }
        width_ = w;
        height_ = h;
        format_ = format;
        return chain_;
    }
    bool setColor(DXGI_COLOR_SPACE_TYPE space, bool expectsPq, const MpcNativeHdr10& source) {
        // BGRA8 legacy output uses the DXGI default SDR space. Preserve the
        // ordinary path on systems without the newer color/metadata interface.
        if (!colorChain_) return format_ == DXGI_FORMAT_B8G8R8A8_UNORM && !expectsPq &&
            space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        return color_.apply(colorChain_.p, format_, space, expectsPq, source);
    }
    void publish() {
        if (published_ != preferred_ && preferred_) {
            InterlockedExchange(extent_, static_cast<LONG>(preferred_));
            if (SetEvent(ready_)) {
                published_ = preferred_;
                notifyShell();
            } else {
                InterlockedExchange(extent_, 0);
            }
        }
    }
};
