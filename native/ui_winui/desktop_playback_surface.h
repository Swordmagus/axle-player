#pragma once
#include "desktop_timeline.h"
#include "fullscreen_commands_transition.h"
#include "fullscreen_title_transition.h"
#include <windows.h>
#include <memory>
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
    std::unique_ptr<DesktopTimeline> timeline_;
    std::shared_ptr<FullscreenTitleTransition> title_;
    std::shared_ptr<FullscreenCommandsTransition> commands_;

public:
    DesktopPlaybackSurface() = default;
    DesktopPlaybackSurface(DesktopPlaybackSurface const&) = delete;
    DesktopPlaybackSurface& operator=(DesktopPlaybackSurface const&) = delete;
    ~DesktopPlaybackSurface() { close(); }

    HANDLE handle() const noexcept { return mounted_; }
    std::shared_ptr<FullscreenTitleTransition> fullscreenTitle(winrt::Microsoft::UI::WindowId owner,
        winrt::Microsoft::UI::Xaml::FrameworkElement const& host,winrt::Microsoft::UI::Xaml::FrameworkElement const& title) {
        if (target_ && !title_) {
            auto transition=std::make_shared<FullscreenTitleTransition>();
            transition->open(owner,target_.Root().as<winrt::Windows::UI::Composition::ContainerVisual>(),host,title);
            title_=std::move(transition);
        }
        return title_;
    }
    std::shared_ptr<FullscreenCommandsTransition> fullscreenCommands(winrt::Microsoft::UI::WindowId owner,
        winrt::Microsoft::UI::Xaml::FrameworkElement const& bar,
        std::array<winrt::Microsoft::UI::Xaml::FrameworkElement,3> const& elements) {
        if (target_ && !commands_) {
            auto transition=std::make_shared<FullscreenCommandsTransition>();
            transition->open(owner,target_.Root().as<winrt::Windows::UI::Composition::ContainerVisual>(),bar,elements);
            commands_=std::move(transition);
        }
        return commands_;
    }
    void cancelFullscreenTransitions() noexcept {
        if (title_) title_->cancel();
        if (commands_) commands_->cancel();
    }
    DesktopTimeline* timeline() const noexcept { return timeline_.get(); }
    // Submit the two endpoint layouts before AppWindow changes its presenter.
    // Ordinary clock and pointer changes are committed by CommitNeeded.
    void commitGeometry() noexcept {
        try { if (controller_) controller_.Commit(); } catch (winrt::hresult_error const&) {}
    }
    void dropTimeline() noexcept {
        if (timeline_) {
            timeline_->detach();
            timeline_.reset();
        }
    }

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
        try {
            auto timeline=std::make_unique<DesktopTimeline>();
            timeline->open(compositor,root);
            timeline_=std::move(timeline);
        } catch (winrt::hresult_error const&) {
            // Font or composition support is optional. The ordinary WinUI
            // slider remains available if its desktop presentation cannot open.
        }
        controller.Commit();
    }

    void close() noexcept {
        commands_.reset();
        title_.reset();
        timeline_.reset();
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
