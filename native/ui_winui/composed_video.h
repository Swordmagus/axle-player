#pragma once
#include "../src/vlc_composition_contract.h"
#include <dxgi.h>
#include <memory>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>

namespace media::presentation {
// ABI of ISwapChainPanelNative2 from the pinned Windows App SDK's
// microsoft.ui.xaml.media.dxinterop.idl. The first slot is inherited.
struct SwapChainPanelInterop : ::IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetSwapChain(IDXGISwapChain*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetSwapChainHandle(HANDLE) = 0;
};

class ComposedVideo final {
    using Panel = winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel;
    using Grid = winrt::Microsoft::UI::Xaml::Controls::Grid;
    using Viewbox = winrt::Microsoft::UI::Xaml::Controls::Viewbox;
    HWND host_{};
    winrt::handle surface_, ready_, mapping_;
    LONG const* extent_{};
    Panel panel_{nullptr};
    Viewbox view_{nullptr};
    winrt::com_ptr<SwapChainPanelInterop> interop_;
    uint32_t dimensions_{};
    static HANDLE createSurface() noexcept {
        using Create = HRESULT (WINAPI*)(DWORD, SECURITY_ATTRIBUTES*, HANDLE*);
        static const auto create = []() -> Create {
            auto lib = LoadLibraryExW(L"dcomp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            return lib ? reinterpret_cast<Create>(GetProcAddress(lib, "DCompositionCreateSurfaceHandle")) : nullptr;
        }();
        HANDLE result{};
        return create && SUCCEEDED(create(GENERIC_ALL, nullptr, &result)) ? result : nullptr;
    }
    void removeProperty(wchar_t const* key, HANDLE value) const noexcept {
        if (value && GetPropW(host_, key) == value) RemovePropW(host_, key);
    }
    ComposedVideo() = default;
public:
    ComposedVideo(ComposedVideo const&) = delete;
    ComposedVideo& operator=(ComposedVideo const&) = delete;
    ~ComposedVideo() {
        withdraw();
        try { place(nullptr); } catch (...) {}
        if (interop_ && FAILED(interop_->SetSwapChainHandle(nullptr))) interop_->SetSwapChain(nullptr);
        if (extent_) UnmapViewOfFile(extent_);
    }
    static std::unique_ptr<ComposedVideo> create(HWND host) noexcept {
        using namespace vlc_composition;
        constexpr GUID native2{0x88fd8248,0x10da,0x4810,{0xbb,0x4c,0x01,0x0d,0xd2,0x7f,0xae,0xa9}};
        try {
            auto s = std::unique_ptr<ComposedVideo>(new ComposedVideo);
            s->host_ = host;
            s->surface_.attach(createSurface());
            s->ready_.attach(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            s->mapping_.attach(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(LONG), nullptr));
            if (!s->surface_ || !s->ready_ || !s->mapping_) return {};
            s->extent_ = static_cast<LONG const*>(MapViewOfFile(s->mapping_.get(), FILE_MAP_READ, 0, 0, sizeof(LONG)));
            if (!s->extent_) return {};
            s->panel_ = Panel();
            auto unknown = reinterpret_cast<::IUnknown*>(winrt::get_abi(s->panel_));
            if (FAILED(unknown->QueryInterface(native2, s->interop_.put_void())) ||
                FAILED(s->interop_->SetSwapChainHandle(s->surface_.get()))) return {};
            s->view_ = Viewbox();
            s->view_.IsHitTestVisible(false);
            s->view_.Stretch(winrt::Microsoft::UI::Xaml::Media::Stretch::Uniform);
            s->view_.Child(s->panel_);
            if (!s->publish()) return {};
            return s;
        } catch (...) { return {}; }
    }
    bool publish() const noexcept {
        using namespace vlc_composition;
        return SetPropW(host_, surfaceProperty, surface_.get()) &&
               SetPropW(host_, readyProperty, ready_.get()) &&
               SetPropW(host_, extentProperty, mapping_.get());
    }
    void withdraw() const noexcept {
        using namespace vlc_composition;
        removeProperty(surfaceProperty, surface_.get());
        removeProperty(readyProperty, ready_.get());
        removeProperty(extentProperty, mapping_.get());
    }
    // A release/acquire pair across the mapping covers aspect changes while
    // the event stays signaled. Read-only loads never dirty the shared page.
    bool update() {
        if (WaitForSingleObject(ready_.get(), 0) != WAIT_OBJECT_0) return false;
#if defined(_MSC_VER) && !defined(__clang__)
        const auto size=static_cast<uint32_t>(ReadAcquire(extent_));
#else
        static_assert(__atomic_always_lock_free(sizeof(LONG),nullptr));
        const auto size=static_cast<uint32_t>(__atomic_load_n(extent_,__ATOMIC_ACQUIRE));
#endif
        if (!(size >> 16) || !(size & 0xffff)) return false;
        if (dimensions_ != size) {
            // The uniform Viewbox needs the source aspect. Its single transform accounts
            // for the viewport and raster scale, including fractional DPI.
            panel_.Width(size >> 16);
            panel_.Height(size & 0xffff);
            dimensions_ = size;
        }
        return true;
    }
    void place(Grid const& target) {
        if (!view_) return;
        auto parent = view_.Parent().try_as<Grid>();
        if (parent == target) return;
        uint32_t index{};
        if (parent && parent.Children().IndexOf(view_, index)) parent.Children().RemoveAt(index);
        if (target) target.Children().InsertAt(0, view_);
    }
    Panel const& panel() const noexcept { return panel_; }
    HANDLE surfaceHandle() const noexcept { return surface_.get(); }
};
}
