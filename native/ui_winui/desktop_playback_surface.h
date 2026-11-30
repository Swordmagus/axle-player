#pragma once
#include <windows.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Composition.Desktop.h>
#include <winrt/Windows.UI.Composition.Core.h>

namespace media::presentation {
// First methods of the public Windows.UI.Composition desktop interop
// interfaces. Use the minimal ABI declarations with LLVM-MinGW.
struct CompositionSurfaceHandle : ::IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateCompositionSurfaceForHandle(HANDLE, void**) = 0;
};
struct CompositionDesktopTarget : ::IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateDesktopWindowTarget(HWND, BOOL, void**) = 0;
};

class DesktopPlaybackSurface {
    winrt::Windows::UI::Composition::Desktop::DesktopWindowTarget target_{nullptr};
    winrt::Windows::UI::Composition::Core::CompositorController controller_{nullptr};
    HANDLE mounted_{};

public:
    DesktopPlaybackSurface() = default;
    DesktopPlaybackSurface(DesktopPlaybackSurface const&) = delete;
    DesktopPlaybackSurface& operator=(DesktopPlaybackSurface const&) = delete;
    ~DesktopPlaybackSurface() { close(); }

    HANDLE handle() const noexcept { return mounted_; }

    void mount(HWND owner, HANDLE swapChain) {
        namespace composition = winrt::Windows::UI::Composition;
        constexpr GUID surfaceInterface{0x25297d5c,0x3ad4,0x4c9c,{0xb5,0xcf,0xe3,0x6a,0x38,0x51,0x23,0x30}};
        constexpr GUID targetInterface{0x29e691fa,0x4567,0x4dca,{0xb3,0x19,0xd0,0xf2,0x07,0xeb,0x68,0x07}};
        composition::Core::CompositorController controller;
        auto compositor=controller.Compositor();
        controller.CommitNeeded([](auto const& sender, auto const&) noexcept {
            try { sender.Commit(); } catch (winrt::hresult_error const&) {}
        });
        auto inspectable = compositor.as<::IUnknown>();
        winrt::com_ptr<CompositionSurfaceHandle> surfaceInterop;
        winrt::check_hresult(inspectable->QueryInterface(surfaceInterface, surfaceInterop.put_void()));
        composition::ICompositionSurface surface{nullptr};
        winrt::check_hresult(surfaceInterop->CreateCompositionSurfaceForHandle(swapChain, winrt::put_abi(surface)));
        winrt::com_ptr<CompositionDesktopTarget> targetInterop;
        winrt::check_hresult(inspectable->QueryInterface(targetInterface, targetInterop.put_void()));
        composition::Desktop::DesktopWindowTarget target{nullptr};
        winrt::check_hresult(targetInterop->CreateDesktopWindowTarget(owner, FALSE, winrt::put_abi(target)));

        auto root = compositor.CreateContainerVisual();
        root.RelativeSizeAdjustment({1,1});
        auto matte = compositor.CreateSpriteVisual();
        matte.RelativeSizeAdjustment({1,1});
        matte.Brush(compositor.CreateColorBrush({255,0,0,0}));
        auto image = compositor.CreateSpriteVisual();
        image.RelativeSizeAdjustment({1,1});
        auto brush = compositor.CreateSurfaceBrush(surface);
        brush.Stretch(composition::CompositionStretch::Uniform);
        brush.HorizontalAlignmentRatio(.5f);
        brush.VerticalAlignmentRatio(.5f);
        image.Brush(brush);
        root.Children().InsertAtBottom(matte);
        root.Children().InsertAtTop(image);
        target.Root(root);
        target_ = target;
        controller_=controller;
        mounted_ = swapChain;
        controller.Commit();
    }

    void close() noexcept {
        if (target_) {
            try { target_.Root(nullptr); target_.Close(); } catch (winrt::hresult_error const&) {}
            target_ = nullptr;
        }
        if (controller_) {
            try { controller_.Close(); } catch (winrt::hresult_error const&) {}
            controller_=nullptr;
        }
        mounted_ = nullptr;
    }
};
}
